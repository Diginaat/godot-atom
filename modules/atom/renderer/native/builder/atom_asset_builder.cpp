#include "atom_asset_builder.h"

#include "../atom_application.h"

#include <AssetBuilderSDK/AssetBuilderBusses.h>
#include <AssetBuilderSDK/AssetBuilderSDK.h>
#include <Atom/Feature/DisplayMapper/DisplayMapperConfigurationDescriptor.h>
#include <Atom/RHI.Reflect/DX12/ReflectSystemComponent.h>
#include <Atom/RHI.Reflect/ReflectSystemComponent.h>
#include <Atom/RPI.Edit/Common/AssetAliasesSourceData.h>
#include <Atom/RPI.Edit/Common/ConvertibleSource.h>
#include <Atom/RPI.Edit/Material/LuaMaterialFunctorSourceData.h>
#include <Atom/RPI.Edit/Material/MaterialFunctorSourceDataHolder.h>
#include <Atom/RPI.Edit/Material/MaterialFunctorSourceDataRegistration.h>
#include <Atom/RPI.Edit/Material/MaterialPipelineSourceData.h>
#include <Atom/RPI.Edit/Material/MaterialPropertyValueSourceData.h>
#include <Atom/RPI.Edit/Material/MaterialSourceData.h>
#include <Atom/RPI.Edit/Material/MaterialTypeSourceData.h>
#include <Atom/RPI.Edit/ResourcePool/ResourcePoolSourceData.h>
#include <Atom/RPI.Edit/Shader/ShaderSourceData.h>
#include <Atom/RPI.Edit/Shader/ShaderVariantListSourceData.h>
#include <Atom/RPI.Public/RPISystem.h>
#include <Atom/RPI.Reflect/Buffer/BufferAsset.h>
#include <Atom/RPI.Reflect/Image/AttachmentImageAsset.h>
#include <Atom/RPI.Reflect/Image/ImageMipChainAsset.h>
#include <Atom/RPI.Reflect/Image/StreamingImageAssetHandler.h>
#include <Atom/RPI.Reflect/Image/StreamingImagePoolAsset.h>
#include <Atom/RPI.Reflect/Material/MaterialAsset.h>
#include <Atom/RPI.Reflect/Material/MaterialTypeAsset.h>
#include <Atom/RPI.Reflect/Pass/PassAsset.h>
#include <Atom/RPI.Reflect/ResourcePoolAsset.h>
#include <Atom/RPI.Reflect/Shader/ShaderAsset.h>
#include <Atom/RPI.Reflect/Shader/ShaderVariantAsset.h>
#include <Atom/RPI.Reflect/Shader/ShaderVariantTreeAsset.h>
#include <Atom/RPI.Reflect/System/AnyAsset.h>
#include <AzCore/Asset/AssetManager.h>
#include <AzCore/Asset/AssetManagerComponent.h>
#include <AzCore/IO/FileIO.h>
#include <AzCore/IO/Streamer/StreamerComponent.h>
#include <AzCore/Jobs/JobManagerComponent.h>
#include <AzCore/Module/Module.h>
#include <AzCore/Script/ScriptAsset.h>
#include <AzCore/Script/ScriptContext.h>
#include <AzCore/Script/ScriptSystemComponent.h>
#include <AzCore/Script/lua/lua.h>
#include <AzCore/Settings/SettingsRegistry.h>
#include <AzCore/Settings/SettingsRegistryMergeUtils.h>
#include <AzCore/Task/TaskGraphSystemComponent.h>
#include <AzCore/Utils/TypeHash.h>
#include <AzCore/Utils/Utils.h>
#include <AzFramework/Asset/AssetCatalogComponent.h>
#include <AzFramework/Asset/AssetRegistry.h>
#include <AzToolsFramework/API/EditorAssetSystemAPI.h>
#include <AzslShaderBuilderSystemComponent.h>
#include <Common/AnyAssetBuilder.h>
#include <CommonSystemComponent.h>
#include <CoreLights/CoreLightsSystemComponent.h>
#include <Material/ConvertEmissiveUnitFunctorSourceData.h>
#include <Material/MaterialBuilder.h>
#include <Material/MaterialPipelineScriptRunner.h>
#include <Material/MaterialTypeBuilder.h>
#include <Material/SubsurfaceTransmissionParameterFunctorSourceData.h>
#include <Material/Transform2DFunctorSourceData.h>
#include <Material/UseTextureFunctorSourceData.h>
#include <Pass/PassBuilder.h>
#include <RHI.Builders/ShaderPlatformInterfaceSystemComponent.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// Normally in O3DE's AzToolsFramework.
AZ_INSTANTIATE_EBUS_SINGLE_ADDRESS(AZTF_API, AzToolsFramework::AssetSystem::AssetSystemRequest);

namespace fs = std::filesystem;

namespace
{
    constexpr const char* kPlatform = "pc";
    constexpr const char* kIntermediateFolder = "Cache/Intermediate Assets";
    // Included in every shader. The builders look for them and for the compilers next to O3DE's programs.
    constexpr const char* kHeaderFolder = "Gems/Atom/Asset/Shader/Code/AZSL/Platform/Windows/DX12";
    constexpr const char* kHeaderTarget = "Builders/ShaderHeaders/Platform/Windows/DX12";
    constexpr const char* kCompilerFolder = "compiler";
    constexpr const char* kCompilerTarget = "Builders/DirectXShaderCompiler";

    // Below the folder with the `Gems` folder. The first one with a file wins, as in O3DE. Also in modules/atom/tools/import_o3de.py.
    constexpr const char* kSourceFolders[] = {
        "Gems/Atom/Feature/Common/Assets",
        "Gems/Atom/RPI/Assets",
        "Gems/Atom/RHI/Assets",
        "Gems/AtomLyIntegration/EditorModeFeedback/Assets",
        "Gems/AtomLyIntegration/AtomViewportDisplayIcons/Assets",
        "Gems/AtomLyIntegration/AtomBridge/Assets",
        "Gems/AtomLyIntegration/ImguiAtom/Assets",
        "Gems/Terrain/Assets",
    };

    // Example content and files of O3DE's editors.
    const std::set<std::string> kSkippedFolders = { "assets", "colorgrading", "editor", "envhdri", "icons", "levelassets",
        "lightingpresets", "materialcanvas", "materialeditor", "models", "objects", "passcanvas", "prefabs", "test", "ui" };

    // What is made here. Without a source file anymore, these files are removed from the result.
    const std::set<std::string> kMadeExtensions = { ".attimage", ".azasset", ".azmaterial", ".azmaterialtype", ".azshader",
        ".azshadervariant", ".luac", ".pass" };

    fs::path ToPath(const std::string& text)
    {
        return fs::path(std::u8string(text.begin(), text.end()));
    }

    std::string ToText(const fs::path& path)
    {
        const std::u8string text = path.generic_u8string();
        return std::string(text.begin(), text.end());
    }

    std::string ToText(const AZStd::string& text)
    {
        return std::string(text.c_str(), text.size());
    }

    AZStd::string ToAz(const std::string& text)
    {
        return AZStd::string(text.c_str(), text.size());
    }

    std::string Lower(std::string text)
    {
        for (char& c : text)
        {
            c = c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c;
        }
        return text;
    }

    std::string Extension(const std::string& path)
    {
        const size_t dot = path.find_last_of("./");
        return dot == std::string::npos || path[dot] == '/' ? std::string() : Lower(path.substr(dot));
    }

    std::string FullPath(const char* path)
    {
        return ToText(fs::absolute(ToPath(path)).lexically_normal());
    }

    struct Source
    {
        std::string folder;
        std::string file; // Relative to the folder.

        std::string GetFullPath() const
        {
            return folder + "/" + file;
        }
        AZ::Uuid GetId() const
        {
            return AZ::Uuid::CreateName(Lower(file).c_str()); // The same as in O3DE, so that other files can refer to it.
        }
    };

    struct Product
    {
        std::string file; // Relative to the folder with the results or the intermediate files.
        bool intermediate = false;
        AZ::u32 subId = 0;
        AZ::Uuid type;
        AZStd::vector<AZ::Data::ProductDependency> dependencies;
    };

    struct Job
    {
        const AssetBuilderSDK::AssetBuilderDesc* builder = nullptr;
        Source source;
        AZStd::vector<AssetBuilderSDK::SourceFileDependency> sourceDependencies;
        AssetBuilderSDK::JobDescriptor description;
        std::vector<Job*> dependencies; // That have to be done before.
        std::vector<Job*> followers;
        size_t waitCount = 0;
        bool failed = false;
        AZ::u64 fingerprint = 0;
        std::vector<Product> products;

        std::string GetKey() const
        {
            return Lower(source.file) + "|" + ToText(description.m_jobKey);
        }
    };

    struct FinishedJob // Of an earlier run.
    {
        AZ::u64 fingerprint = 0;
        std::vector<Product> products;
    };

    // Messages of the job that runs on this thread.
    thread_local std::string* tMessages = nullptr;

    // Receives O3DE's messages. O3DE keeps a pointer to it, so it stays until the program ends.
    class MessageReceiver final : public AZ::Debug::ITrace
    {
    public:
        std::function<void(bool error, const std::string& text)> m_target;

        void Assert(const char*, int, const char*, const char* format, ...) override
        {
            va_list arguments;
            va_start(arguments, format);
            Send(true, "Atom", format, arguments);
            va_end(arguments);
        }
        void Error(const char*, int, const char*, const char* window, const char* format, ...) override
        {
            va_list arguments;
            va_start(arguments, format);
            Send(true, window, format, arguments);
            va_end(arguments);
        }
        void Warning(const char*, int, const char*, const char* window, const char* format, ...) override
        {
            va_list arguments;
            va_start(arguments, format);
            Send(false, window, format, arguments);
            va_end(arguments);
        }
        // What a job is doing is not interesting.
        void Printf(const char*, const char*, ...) override
        {
        }
        void Output(const char*, const char*) override
        {
        }
        void RawOutput(const char*, const char*) override
        {
        }

    private:
        // Messages of a job are only shown when something is wrong with it.
        void Send(bool error, const char* window, const char* format, va_list arguments)
        {
            va_list copy;
            va_copy(copy, arguments);
            const int size = std::vsnprintf(nullptr, 0, format, copy);
            va_end(copy);
            std::string text(size > 0 ? size + 1 : 1, 0);
            std::vsnprintf(text.data(), text.size(), format, arguments);
            text.pop_back();
            text = std::string(error ? "Error: " : "Warning: ") + window + ": " + text;
            if (tMessages)
            {
                *tMessages += text + "\n";
            }
            else if (m_target)
            {
                m_target(error, text);
            }
        }
    };

    MessageReceiver& GetMessageReceiver()
    {
        static MessageReceiver* receiver = new MessageReceiver;
        return *receiver;
    }

    int WriteLua(lua_State*, const void* data, size_t size, void* stream)
    {
        return static_cast<AZ::IO::GenericStream*>(stream)->Write(size, data) == size ? 0 : 1;
    }

    // Compiles the scripts that switch the shaders of a material on and off. In O3DE this is a part of the LmbrCentral gem. The scripts
    // of Atom do not use other scripts.
    AssetBuilderSDK::AssetBuilderDesc GetScriptBuilder()
    {
        AssetBuilderSDK::AssetBuilderDesc builder;
        builder.m_name = "Lua";
        builder.m_version = 1;
        builder.m_busId = AZ::Uuid::CreateName("Atom Lua Builder");
        builder.m_patterns.push_back({ "*.lua", AssetBuilderSDK::AssetBuilderPattern::PatternType::Wildcard });
        builder.m_createJobFunction = [](const AssetBuilderSDK::CreateJobsRequest&, AssetBuilderSDK::CreateJobsResponse& response)
        {
            AssetBuilderSDK::JobDescriptor job;
            job.m_jobKey = "Lua Compile";
            job.SetPlatformIdentifier(kPlatform);
            response.m_createJobOutputs.push_back(job);
            response.m_result = AssetBuilderSDK::CreateJobsResultCode::Success;
        };
        builder.m_processJobFunction = [](const AssetBuilderSDK::ProcessJobRequest& request, AssetBuilderSDK::ProcessJobResponse& response)
        {
            response.m_resultCode = AssetBuilderSDK::ProcessJobResult_Failed;
            AZ::LuaScriptData data;
            data.m_debugName = ToAz("@" + Lower(ToText(request.m_sourceFile)));
            AZ::ScriptContext context(AZ::DefaultScriptContextId);
            AZ::IO::FileIOStream input(request.m_fullPath.c_str(), AZ::IO::OpenMode::ModeRead | AZ::IO::OpenMode::ModeBinary);
            if (!input.IsOpen() || !context.LoadFromStream(&input, data.m_debugName.c_str(), "t"))
            {
                AZ_Error("Lua", false, "%s", input.IsOpen() ? lua_tostring(context.NativeContext(), -1) : "The script cannot be read.");
                return;
            }
            AZ::IO::ByteContainerStream<AZStd::vector<char>> script = data.CreateScriptWriteStream();
            const fs::path name = ToPath(ToText(request.m_sourceFile)).filename().replace_extension(".luac");
            const AZStd::string path = request.m_tempDirPath + "/" + ToAz(ToText(name));
            if (lua_dump(context.NativeContext(), WriteLua, &script, 0) != 0 ||
                !AZ::Utils::SaveObjectToFile(path, AZ::DataStream::ST_BINARY, &data))
            {
                AZ_Error("Lua", false, "The compiled script cannot be written.");
                return;
            }
            response.m_outputProducts.push_back({ path, azrtti_typeid<AZ::ScriptAsset>(), AZ::ScriptAsset::CompiledAssetSubId });
            response.m_resultCode = AssetBuilderSDK::ProcessJobResult_Success;
        };
        return builder;
    }

    class BuilderApplication final : public AtomApplication
    {
    public:
        AZ_CLASS_ALLOCATOR(BuilderApplication, AZ::SystemAllocator)
        using AtomApplication::AtomApplication;

    private:
        void CreateStaticModules(AZStd::vector<AZ::Module*>& outModules) override
        {
            ComponentApplication::CreateStaticModules(outModules);
        }

        void RegisterCoreComponents() override
        {
            AtomApplication::RegisterCoreComponents();
            RegisterComponentDescriptor(AZ::ShaderBuilder::AzslShaderBuilderSystemComponent::CreateDescriptor());
            RegisterComponentDescriptor(AZ::DX12::ShaderPlatformInterfaceSystemComponent::CreateDescriptor());
        }

        AZ::ComponentTypeList GetRequiredSystemComponents() const override
        {
            return {
                azrtti_typeid<AZ::StreamerComponent>(),
                azrtti_typeid<AZ::JobManagerComponent>(),
                azrtti_typeid<AZ::AssetManagerComponent>(),
                azrtti_typeid<AZ::TaskGraphSystemComponent>(),
                azrtti_typeid<AZ::ScriptSystemComponent>(),
                azrtti_typeid<AzFramework::AssetCatalogComponent>(),
                azrtti_typeid<AZ::ShaderBuilder::AzslShaderBuilderSystemComponent>(),
                azrtti_typeid<AZ::DX12::ShaderPlatformInterfaceSystemComponent>(),
            };
        }

        void Reflect(AZ::ReflectContext* context) override
        {
            AtomApplication::Reflect(context);
            AZ::RHI::ReflectSystemComponent::Reflect(context);
            AZ::DX12::ReflectSystemComponent::Reflect(context);
            AZ::RPI::RPISystem::Reflect(context);
            AZ::Render::CommonSystemComponent::Reflect(context);
            AZ::Render::CoreLightsSystemComponent::Reflect(context);
            AZ::Render::AcesParameterOverrides::Reflect(context); // Otherwise done by a part of O3DE that is not used here.
            // As in O3DE's BuilderComponent and EditorCommonSystemComponent.
            AZ::RPI::MaterialPropertySourceData::Reflect(context);
            AZ::RPI::MaterialTypeSourceData::Reflect(context);
            AZ::RPI::MaterialSourceData::Reflect(context);
            AZ::RPI::MaterialPipelineSourceData::Reflect(context);
            AZ::RPI::MaterialPropertyValueSourceData::Reflect(context);
            AZ::RPI::MaterialFunctorSourceData::Reflect(context);
            AZ::RPI::MaterialFunctorSourceDataHolder::Reflect(context);
            AZ::RPI::LuaMaterialFunctorSourceData::Reflect(context);
            AZ::RPI::ResourcePoolSourceData::Reflect(context);
            AZ::RPI::ConvertibleSource::Reflect(context);
            AZ::RPI::AssetAliasesSourceData::Reflect(context);
            AZ::RPI::ShaderSourceData::Reflect(context);
            AZ::RPI::ShaderVariantListSourceData::Reflect(context);
            AZ::RPI::MaterialPipelineScriptRunner::Reflect(context);
            AZ::Render::UseTextureFunctorSourceData::Reflect(context);
            AZ::Render::Transform2DFunctorSourceData::Reflect(context);
            AZ::Render::ConvertEmissiveUnitFunctorSourceData::Reflect(context);
            AZ::Render::SubsurfaceTransmissionParameterFunctorSourceData::Reflect(context);
        }
    };

    // Takes the place of O3DE's Asset Processor: finds the source files, runs the jobs of the builders in the right order, answers
    // their questions about files, and keeps the list with the results.
    class AssetBuilder final
        : private AssetBuilderSDK::AssetBuilderBus::Handler
        , private AzToolsFramework::AssetSystemRequestBus::Handler
    {
    public:
        AssetBuilder(const SpeedAtomBuildRequest& request, const std::string& workPath)
            : m_request(request)
            , m_sourcePath(FullPath(request.sourcePath))
            , m_basePath(FullPath(request.basePath))
            , m_azslcPath(FullPath(request.azslcPath))
            , m_workPath(workPath)
            , m_resultPath(m_workPath + "/Cache/" + kPlatform)
            , m_intermediatePath(m_workPath + "/" + kIntermediateFolder)
            , m_temporaryPath(m_workPath + "/Temp")
        {
        }

        bool Run(AtomApplication& application, SpeedAtomBuildResult& result)
        {
            const bool done = PrepareFolders() && Start(application) && Build();
            Stop();
            std::error_code error;
            fs::remove_all(ToPath(m_temporaryPath), error);
            result.madeJobs = m_madeJobs;
            result.unchangedJobs = m_unchangedJobs;
            result.failedJobs = m_failedJobs;
            return done;
        }

    private:
        void Print(bool error, const std::string& text)
        {
            std::lock_guard<std::mutex> lock(m_messageMutex);
            m_request.message(m_request.user, error, text.c_str());
        }

        bool PrepareFolders()
        {
            std::error_code error;
            if (!fs::exists(ToPath(m_sourcePath + "/" + kSourceFolders[0]), error))
            {
                Print(true, "No source files of Atom in " + m_sourcePath);
                return false;
            }
            if (!fs::exists(ToPath(m_basePath + "/assetcatalog.xml"), error))
            {
                Print(true, "No prepared data of Atom in " + m_basePath);
                return false;
            }
            if (!fs::exists(ToPath(m_azslcPath), error))
            {
                Print(true, "The compiler " + m_azslcPath + " is missing.");
                return false;
            }
            fs::remove_all(ToPath(m_temporaryPath), error);
            for (const std::string& path : { m_resultPath, m_intermediatePath, m_temporaryPath, m_workPath + "/User" })
            {
                fs::create_directories(ToPath(path), error);
            }
            for (const auto& [from, to] : { std::pair(m_sourcePath + "/" + kHeaderFolder, m_workPath + "/" + kHeaderTarget),
                                            std::pair(m_basePath + "/" + kCompilerFolder, m_workPath + "/" + kCompilerTarget) })
            {
                fs::create_directories(ToPath(to), error);
                fs::copy(ToPath(from), ToPath(to), fs::copy_options::overwrite_existing, error);
                if (error)
                {
                    Print(true, "Cannot copy " + from + " to " + to + ": " + error.message());
                    return false;
                }
            }
            // An O3DE project can add its own values for all shaders here. Without them, the files still have to exist.
            fs::create_directories(ToPath(m_intermediatePath + "/ShaderLib"), error);
            for (const auto& [name, group] : { std::pair("scenesrg.srgi", "SceneSrg : SRG_PerScene"), std::pair("viewsrg.srgi", "ViewSrg : SRG_PerView") })
            {
                std::ofstream file(ToPath(m_intermediatePath + "/ShaderLib/" + name), std::ios::binary);
                file << "#pragma once\n#include <Atom/Features/SrgSemantics.azsli>\npartial ShaderResourceGroup " << group << "\n{\n};\n";
            }
            // Images and such, which materials refer to.
            for (fs::recursive_directory_iterator it(ToPath(m_basePath), error), end; !error && it != end; it.increment(error))
            {
                const std::string file = ToText(it->path()).substr(m_basePath.size() + 1);
                const fs::path target = ToPath(m_resultPath + "/" + file);
                if (it->is_directory())
                {
                    fs::create_directories(target, error);
                }
                else if (!kMadeExtensions.count(Extension(file)) || !fs::exists(target))
                {
                    fs::copy_file(it->path(), target, fs::copy_options::overwrite_existing, error);
                }
            }
            if (error)
            {
                Print(true, "Cannot copy the prepared data to " + m_resultPath + ": " + error.message());
                return false;
            }
            return true;
        }

        bool Start(AtomApplication& application)
        {
            AssetBuilderSDK::AssetBuilderBus::Handler::BusConnect();
            AzToolsFramework::AssetSystemRequestBus::Handler::BusConnect();
            GetMessageReceiver().m_target = [this](bool error, const std::string& text)
            {
                Print(error, text);
            };

            AZ::SettingsRegistryInterface* settings = AZ::SettingsRegistry::Get();
            settings->Set(AZ::SettingsRegistryMergeUtils::FilePathKey_ProjectPath, m_workPath.c_str());
            settings->Set(AZ::SettingsRegistryMergeUtils::FilePathKey_EngineRootFolder, m_sourcePath.c_str());
            settings->Set(AZ::SettingsRegistryMergeUtils::FilePathKey_BinaryFolder, m_workPath.c_str());
            settings->Set("/O3DE/Atom/AzslCompilerOverridePath", m_azslcPath.c_str());
            settings->Set("/O3DE/Atom/Shaders/BuildVariants", false);
            settings->MergeSettings(
                R"({"O3DE":{"Atom":{"RPI":{"MaterialPipelineFiles":[
"@gemroot:Atom_Feature_Common@/Assets/Materials/Pipelines/MainPipeline/MainPipeline.materialpipeline"]}}}})",
                AZ::SettingsRegistryInterface::Format::JsonMergePatch);
            AZ::IO::FileIOBase* files = AZ::IO::FileIOBase::GetInstance();
            files->SetAlias("@engroot@", m_sourcePath.c_str());
            files->SetAlias("@projectroot@", m_workPath.c_str());
            files->SetAlias("@gemroot:Atom_Feature_Common@", (m_sourcePath + "/Gems/Atom/Feature/Common").c_str());
            files->SetAlias("@gemroot:AtomShader@", (m_sourcePath + "/Gems/Atom/Asset/Shader").c_str());

            m_functors.Init();
            m_functors.RegisterMaterialFunctor("UseTexture", azrtti_typeid<AZ::Render::UseTextureFunctorSourceData>());
            m_functors.RegisterMaterialFunctor("Transform2D", azrtti_typeid<AZ::Render::Transform2DFunctorSourceData>());
            m_functors.RegisterMaterialFunctor("ConvertEmissiveUnit", azrtti_typeid<AZ::Render::ConvertEmissiveUnitFunctorSourceData>());
            m_functors.RegisterMaterialFunctor(
                "HandleSubsurfaceScatteringParameters", azrtti_typeid<AZ::Render::SubsurfaceTransmissionParameterFunctorSourceData>());
            m_functors.RegisterMaterialFunctor("Lua", azrtti_typeid<AZ::RPI::LuaMaterialFunctorSourceData>());
            if (!application.Start())
            {
                Print(true, "O3DE did not start.");
                return false;
            }

            using namespace AZ::RPI;
            RegisterBuilderInformation(GetScriptBuilder());
            m_materialBuilder.RegisterBuilder();
            m_materialTypeBuilder.RegisterBuilder();
            m_anyAssetBuilder.RegisterBuilder();
            m_passBuilder.RegisterBuilder();
            m_assetHandlers.push_back(MakeAssetHandler<ShaderAssetHandler>());
            m_assetHandlers.push_back(MakeAssetHandler<ShaderVariantAssetHandler>());
            m_assetHandlers.push_back(MakeAssetHandler<ShaderVariantTreeAssetHandler>());
            m_assetHandlers.push_back(MakeAssetHandler<MaterialTypeAssetHandler>());
            m_assetHandlers.push_back(MakeAssetHandler<MaterialAssetHandler>());
            m_assetHandlers.push_back(MakeAssetHandler<PassAssetHandler>());
            m_assetHandlers.push_back(MakeAssetHandler<AnyAssetHandler>());
            m_assetHandlers.push_back(MakeAssetHandler<BufferAssetHandler>());
            m_assetHandlers.push_back(MakeAssetHandler<ResourcePoolAssetHandler>());
            m_assetHandlers.push_back(MakeAssetHandler<StreamingImagePoolAssetHandler>());
            m_assetHandlers.push_back(MakeAssetHandler<StreamingImageAssetHandler>());
            m_assetHandlers.push_back(MakeAssetHandler<ImageMipChainAssetHandler>());
            m_assetHandlers.push_back(MakeAssetHandler<AttachmentImageAssetHandler>());

            if (!AZ::Utils::LoadObjectFromFileInPlace((m_basePath + "/assetcatalog.xml").c_str(), m_catalog))
            {
                Print(true, "Cannot read the list of the prepared data in " + m_basePath);
                return false;
            }
            for (const auto& [id, info] : m_catalog.m_assetIdToInfo)
            {
                m_baseIds.insert(id.m_guid);
            }
            return true;
        }

        void Stop()
        {
            m_assetHandlers.clear();
            m_functors.Shutdown();
            GetMessageReceiver().m_target = nullptr;
            AzToolsFramework::AssetSystemRequestBus::Handler::BusDisconnect();
            AssetBuilderSDK::AssetBuilderBus::Handler::BusDisconnect();
        }

        bool Build()
        {
            for (const char* name : { "dxc.exe", "dxcompiler.dll", "dxsc.exe" })
            {
                m_toolHash = HashFile(m_basePath + "/" + kCompilerFolder + "/" + name, m_toolHash);
            }
            m_toolHash = HashFile(m_azslcPath, m_toolHash);
            for (const char* name : { "AzslcHeader.azsli", "PlatformHeader.hlsli" })
            {
                m_toolHash = HashFile(m_sourcePath + "/" + kHeaderFolder + "/" + name, m_toolHash);
            }
            ReadFinishedJobs();
            m_folders.push_back(m_intermediatePath);
            for (const char* folder : kSourceFolders)
            {
                std::error_code error;
                const std::string path = m_sourcePath + "/" + folder;
                if (fs::is_directory(ToPath(path), error))
                {
                    m_folders.push_back(path);
                }
            }
            std::vector<Source> sources;
            for (size_t i = 1; i < m_folders.size(); i++)
            {
                FindSources(m_folders[i], sources);
            }

            // Material types read the compiled scripts, and a part of what is in them becomes a part of the material type.
            std::vector<Job*> scriptJobs;
            // Material types first give source files: shaders for every pass, and a material type that uses them.
            std::vector<Job*> firstJobs;
            std::vector<Job*> otherJobs;
            for (Job* job : CreateJobs(sources))
            {
                const bool first = job->description.GetPlatformIdentifier() == AssetBuilderSDK::CommonPlatformName;
                const bool script = Extension(job->source.file) == ".lua";
                (script ? scriptJobs : (first ? firstJobs : otherJobs)).push_back(job);
            }
            RunJobs(scriptJobs, 1);
            for (const Job* job : scriptJobs)
            {
                m_scriptHash = Combine(job->fingerprint, m_scriptHash);
            }
            RunJobs(firstJobs, 1); // They share O3DE's script context.
            sources.clear();
            for (const Job* job : firstJobs)
            {
                for (const Product& product : job->products)
                {
                    if (product.intermediate)
                    {
                        sources.push_back({ m_intermediatePath, product.file });
                    }
                }
            }
            for (Job* job : CreateJobs(sources))
            {
                otherJobs.push_back(job);
            }
            RunJobs(otherJobs, m_request.threadCount ? m_request.threadCount : std::max(1u, std::thread::hardware_concurrency()));
            // They were made in the order in which the threads were ready.
            std::sort(m_jobs.begin(), m_jobs.end(), [](const auto& a, const auto& b) { return a->GetKey() < b->GetKey(); });
            WriteFinishedJobs();
            return m_failedJobs == 0 && WriteCatalog();
        }

        void FindSources(const std::string& folder, std::vector<Source>& sources)
        {
            std::error_code error;
            for (fs::recursive_directory_iterator it(ToPath(folder), error), end; it != end; it.increment(error))
            {
                const std::string file = ToText(it->path()).substr(folder.size() + 1);
                if (it->is_directory(error))
                {
                    if (it.depth() == 0 && kSkippedFolders.count(Lower(file)))
                    {
                        it.disable_recursion_pending();
                    }
                    continue;
                }
                const Source source{ folder, file };
                if (AddSource(source))
                {
                    sources.push_back(source);
                }
            }
        }

        bool AddSource(const Source& source)
        {
            std::unique_lock<std::shared_mutex> lock(m_sourceMutex);
            if (!m_sources.emplace(Lower(source.file), source).second)
            {
                return false;
            }
            m_sourcesById[source.GetId()] = source;
            return true;
        }

        std::vector<Job*> CreateJobs(const std::vector<Source>& sources)
        {
            std::vector<std::function<void()>> tasks;
            std::vector<Job*> result;
            std::mutex mutex;
            for (const Source& source : sources)
            {
                for (const auto& builder : m_builders)
                {
                    bool matches = false;
                    for (const AssetBuilderSDK::AssetBuilderPattern& pattern : builder->m_patterns)
                    {
                        // All of them have the form `*.extension`.
                        matches = matches || Extension(source.file) == ToText(pattern.m_pattern).substr(1);
                    }
                    if (matches)
                    {
                        tasks.push_back(
                            [this, &source, &result, &mutex, builder = builder.get()]()
                            {
                                CreateJob(source, *builder, result, mutex);
                            });
                    }
                }
            }
            RunTasks(tasks);
            std::sort(result.begin(), result.end(), [](const Job* a, const Job* b) { return a->GetKey() < b->GetKey(); });
            return result;
        }

        void CreateJob(const Source& source, const AssetBuilderSDK::AssetBuilderDesc& builder, std::vector<Job*>& jobs, std::mutex& mutex)
        {
            AssetBuilderSDK::CreateJobsRequest request(builder.m_busId, ToAz(source.file), ToAz(source.folder),
                { AssetBuilderSDK::PlatformInfo(kPlatform, { "tools", "renderer", "dx12" }) }, source.GetId());
            AssetBuilderSDK::CreateJobsResponse response;
            std::string messages;
            tMessages = &messages;
            builder.m_createJobFunction(request, response);
            tMessages = nullptr;
            if (response.m_result != AssetBuilderSDK::CreateJobsResultCode::Success)
            {
                m_failedJobs++;
                Print(true, source.GetFullPath() + " cannot be read.\n" + messages);
                return;
            }
            std::lock_guard<std::mutex> lock(mutex);
            for (const AssetBuilderSDK::JobDescriptor& description : response.m_createJobOutputs)
            {
                auto job = std::make_unique<Job>();
                job->builder = &builder;
                job->source = source;
                job->description = description;
                job->sourceDependencies = response.m_sourceFileDependencyList;
                jobs.push_back(job.get());
                m_jobsByKey[job->GetKey()] = job.get();
                m_jobs.push_back(std::move(job));
            }
        }

        // Runs independent tasks on all threads.
        static void RunTasks(const std::vector<std::function<void()>>& tasks)
        {
            std::atomic<size_t> next = 0;
            std::vector<std::thread> threads;
            for (uint32_t i = 0; i < std::max(1u, std::thread::hardware_concurrency()); i++)
            {
                threads.emplace_back(
                    [&]()
                    {
                        for (size_t index = next++; index < tasks.size(); index = next++)
                        {
                            tasks[index]();
                        }
                    });
            }
            for (std::thread& thread : threads)
            {
                thread.join();
            }
        }

        // Finds the jobs that have to be done before each of these.
        void ConnectJobs(const std::vector<Job*>& jobs)
        {
            const std::set<Job*> all(jobs.begin(), jobs.end());
            for (Job* job : jobs)
            {
                std::set<Job*> dependencies;
                for (const AssetBuilderSDK::JobDependency& dependency : job->description.m_jobDependencyList)
                {
                    Source source;
                    if (!FindSource(ToText(dependency.m_sourceFile.m_sourceFileDependencyPath), source))
                    {
                        continue;
                    }
                    const auto found = m_jobsByKey.find(Lower(source.file) + "|" + ToText(dependency.m_jobKey));
                    if (found != m_jobsByKey.end() && found->second != job) // Images, for example, are not made here.
                    {
                        dependencies.insert(found->second);
                    }
                }
                job->dependencies.assign(dependencies.begin(), dependencies.end());
                for (Job* dependency : dependencies)
                {
                    if (all.count(dependency))
                    {
                        dependency->followers.push_back(job);
                        job->waitCount++;
                    }
                }
            }
        }

        void RunJobs(const std::vector<Job*>& jobs, uint32_t threadCount)
        {
            ConnectJobs(jobs);
            std::mutex mutex;
            std::condition_variable changed;
            std::vector<Job*> ready;
            size_t running = 0;
            for (Job* job : jobs)
            {
                if (job->waitCount == 0)
                {
                    ready.push_back(job);
                }
            }
            const auto work = [&]()
            {
                std::unique_lock<std::mutex> lock(mutex);
                while (true)
                {
                    changed.wait(lock, [&]() { return !ready.empty() || running == 0; });
                    if (ready.empty())
                    {
                        return; // Done, or the rest waits for each other.
                    }
                    Job* job = ready.back();
                    ready.pop_back();
                    running++;
                    lock.unlock();
                    RunJob(*job);
                    lock.lock();
                    running--;
                    for (Job* follower : job->followers)
                    {
                        if (--follower->waitCount == 0)
                        {
                            ready.push_back(follower);
                        }
                    }
                    changed.notify_all();
                }
            };
            std::atomic<uint32_t> activeThreads = threadCount;
            std::vector<std::thread> threads;
            for (uint32_t i = 0; i < threadCount; i++)
            {
                threads.emplace_back(
                    [&]()
                    {
                        work();
                        activeThreads--;
                    });
            }
            while (activeThreads > 0)
            {
                AZ::Data::AssetManager::Instance().DispatchEvents(); // For the files that jobs read.
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            for (std::thread& thread : threads)
            {
                thread.join();
            }
            for (Job* job : jobs)
            {
                if (job->waitCount > 0)
                {
                    job->failed = true;
                    m_failedJobs++;
                    Print(true, job->source.GetFullPath() + " waits for a file that waits for it.");
                }
            }
        }

        static AZ::u64 Combine(AZ::u64 a, AZ::u64 b)
        {
            return AZ::u64(AZ::TypeHash64(reinterpret_cast<const uint8_t*>(&a), sizeof(a), AZ::HashValue64{ b }));
        }

        AZ::u64 HashFile(const std::string& path, AZ::u64 seed)
        {
            {
                std::lock_guard<std::mutex> lock(m_hashMutex);
                const auto found = m_fileHashes.find(path);
                if (found != m_fileHashes.end())
                {
                    return Combine(found->second, seed);
                }
            }
            std::ifstream file(ToPath(path), std::ios::binary);
            std::ostringstream content;
            content << file.rdbuf();
            const std::string text = content.str();
            // One byte more than the file, as an empty file is something else than no file.
            const AZ::u64 hash = file.is_open() ? AZ::u64(AZ::TypeHash64(reinterpret_cast<const uint8_t*>(text.c_str()), text.size() + 1)) : 0;
            std::lock_guard<std::mutex> lock(m_hashMutex);
            m_fileHashes[path] = hash;
            return Combine(hash, seed);
        }

        // Changes when the result of the job can change. Does not use the dates of files, which a download changes.
        AZ::u64 GetFingerprint(const Job& job)
        {
            const std::string text = job.GetKey() + "|" + std::to_string(job.builder->m_version);
            const AZ::u64 seed = Combine(m_toolHash, AZ::u64(AZ::TypeHash64(text.c_str())));
            std::vector<AZ::u64> hashes;
            for (const AssetBuilderSDK::SourceFileDependency& dependency : job.sourceDependencies)
            {
                const std::string path = ToText(dependency.m_sourceFileDependencyPath);
                Source source;
                hashes.push_back(HashFile(FindSource(path, source) ? source.GetFullPath() : path, 0));
            }
            for (const Job* dependency : job.dependencies)
            {
                hashes.push_back(dependency->fingerprint);
            }
            std::sort(hashes.begin(), hashes.end());
            AZ::u64 result = HashFile(job.source.GetFullPath(), seed);
            if (Extension(job.source.file) == ".materialtype")
            {
                result = Combine(m_scriptHash, result);
            }
            for (const AZ::u64 hash : hashes)
            {
                result = Combine(hash, result);
            }
            return result;
        }

        std::string GetProductPath(const Product& product) const
        {
            return (product.intermediate ? m_intermediatePath : m_resultPath) + "/" + product.file;
        }

        bool IsUnchanged(Job& job)
        {
            const auto finished = m_finishedJobs.find(job.GetKey());
            if (finished == m_finishedJobs.end() || finished->second.fingerprint != job.fingerprint)
            {
                return false;
            }
            for (const Product& product : finished->second.products)
            {
                std::error_code error;
                if (!fs::exists(ToPath(GetProductPath(product)), error))
                {
                    return false;
                }
            }
            job.products = finished->second.products;
            return true;
        }

        void RunJob(Job& job)
        {
            for (const Job* dependency : job.dependencies)
            {
                if (dependency->failed)
                {
                    job.failed = true;
                    m_failedJobs++;
                    Print(true, job.source.GetFullPath() + " needs " + dependency->source.file + ", which failed.");
                    return;
                }
            }
            job.fingerprint = GetFingerprint(job);
            if (IsUnchanged(job))
            {
                RegisterProducts(job);
                m_unchangedJobs++;
                return;
            }

            // The name becomes a part of the results, so it is the same every time.
            char name[17];
            std::snprintf(name, sizeof(name), "%016llx", static_cast<unsigned long long>(AZ::TypeHash64(job.GetKey().c_str())));
            const fs::path temporaryPath = ToPath(m_temporaryPath + "/" + name);
            std::error_code error;
            fs::create_directories(temporaryPath, error);
            AssetBuilderSDK::ProcessJobRequest request;
            request.m_sourceFile = ToAz(job.source.file);
            request.m_watchFolder = ToAz(job.source.folder);
            request.m_fullPath = ToAz(job.source.GetFullPath());
            request.m_builderGuid = job.builder->m_busId;
            request.m_jobDescription = job.description;
            request.m_platformInfo =
                AssetBuilderSDK::PlatformInfo(job.description.GetPlatformIdentifier(), { "tools", "renderer", "dx12" });
            request.m_tempDirPath = ToAz(ToText(temporaryPath));
            request.m_jobId = ++m_jobNumber;
            request.m_sourceFileUUID = job.source.GetId();
            request.m_sourceFileDependencyList = job.sourceDependencies;

            AssetBuilderSDK::ProcessJobResponse response;
            std::string messages;
            tMessages = &messages;
            {
                // All material types and materials run their scripts in the same script context of O3DE.
                const std::string extension = Extension(job.source.file);
                std::unique_lock<std::mutex> lock(m_scriptMutex, std::defer_lock);
                if (extension == ".materialtype" || extension == ".material")
                {
                    lock.lock();
                }
                job.builder->m_processJobFunction(request, response);
            }
            tMessages = nullptr;
            job.failed = response.m_resultCode != AssetBuilderSDK::ProcessJobResult_Success || !TakeProducts(job, response, temporaryPath, messages);
            fs::remove_all(temporaryPath, error);
            if (job.failed)
            {
                m_failedJobs++;
                Print(true, job.source.GetFullPath() + " failed.\n" + messages);
                return;
            }
            RegisterProducts(job);
            m_madeJobs++;
            Print(false, messages.find("Error: ") == std::string::npos ? job.source.file : job.source.file + "\n" + messages);
        }

        // Moves the files of a job to their place.
        bool TakeProducts(
            Job& job, const AssetBuilderSDK::ProcessJobResponse& response, const fs::path& temporaryPath, std::string& messages)
        {
            const size_t slash = job.source.file.find_last_of('/');
            const std::string folder = slash == std::string::npos ? std::string() : job.source.file.substr(0, slash + 1);
            for (const AssetBuilderSDK::JobProduct& jobProduct : response.m_outputProducts)
            {
                fs::path path = ToPath(ToText(jobProduct.m_productFileName));
                if (path.is_relative())
                {
                    path = temporaryPath / path;
                }
                Product product;
                product.subId = jobProduct.m_productSubID;
                product.type = jobProduct.m_productAssetType;
                product.intermediate = (static_cast<AZ::u32>(jobProduct.m_outputFlags) &
                                        static_cast<AZ::u32>(AssetBuilderSDK::ProductOutputFlags::IntermediateAsset)) != 0;
                product.file = jobProduct.m_outputPathOverride.empty() ? folder : ToText(jobProduct.m_outputPathOverride) + "/";
                product.file = Lower(product.file + ToText(path.filename()));
                for (const AssetBuilderSDK::ProductDependency& dependency : jobProduct.m_dependencies)
                {
                    product.dependencies.push_back({ dependency.m_dependencyId, dependency.m_flags });
                }
                const fs::path target = ToPath(GetProductPath(product));
                std::error_code error;
                fs::create_directories(target.parent_path(), error);
                fs::rename(path, target, error); // Replaces an earlier version.
                if (error)
                {
                    messages += "Cannot write " + product.file + ": " + error.message() + "\n";
                    return false;
                }
                job.products.push_back(std::move(product));
            }
            return true;
        }

        void AddToCatalog(const Job& job, const Product& product, AzFramework::AssetRegistry& catalog) const
        {
            if (product.intermediate || !kMadeExtensions.count(Extension(product.file)))
            {
                return; // Files between the steps of a shader.
            }
            std::error_code error;
            AZ::Data::AssetInfo info;
            info.m_assetId = AZ::Data::AssetId(job.source.GetId(), product.subId);
            info.m_assetType = product.type;
            info.m_relativePath = ToAz(product.file);
            info.m_sizeBytes = fs::file_size(ToPath(GetProductPath(product)), error);
            catalog.RegisterAsset(info.m_assetId, info);
            catalog.SetAssetDependencies(info.m_assetId, product.dependencies);
        }

        // Makes the files known to later jobs.
        void RegisterProducts(const Job& job)
        {
            auto added = AZStd::make_shared<AzFramework::AssetRegistry>();
            for (const Product& product : job.products)
            {
                AddToCatalog(job, product, *added);
                if (product.intermediate)
                {
                    AddSource({ m_intermediatePath, product.file });
                    std::lock_guard<std::mutex> lock(m_hashMutex);
                    m_fileHashes.erase(GetProductPath(product));
                }
            }
            if (!added->m_assetIdToInfo.empty())
            {
                std::lock_guard<std::mutex> lock(m_catalogMutex);
                AZ::Data::AssetCatalogRequestBus::Broadcast(&AZ::Data::AssetCatalogRequests::AddDeltaCatalog, added);
            }
        }

        bool WriteCatalog()
        {
            std::set<std::string> made;
            for (const auto& job : m_jobs)
            {
                for (const Product& product : job->products)
                {
                    made.insert(product.file);
                }
            }
            // Of the earlier data, keep only what still exists and is not made here.
            std::vector<AZ::Data::AssetId> removed;
            for (const auto& [id, info] : m_catalog.m_assetIdToInfo)
            {
                const std::string file = Lower(ToText(info.m_relativePath));
                const fs::path path = ToPath(m_resultPath + "/" + file);
                std::error_code error;
                if (kMadeExtensions.count(Extension(file)))
                {
                    removed.push_back(id);
                    if (!made.count(file))
                    {
                        fs::remove(path, error);
                    }
                }
                else if (!fs::exists(path, error))
                {
                    removed.push_back(id);
                }
            }
            for (const AZ::Data::AssetId& id : removed)
            {
                m_catalog.UnregisterAsset(id);
                m_catalog.m_assetDependencies.erase(id);
            }
            for (const auto& job : m_jobs)
            {
                for (const Product& product : job->products)
                {
                    AddToCatalog(*job, product, m_catalog);
                }
            }
            if (!AZ::Utils::SaveObjectToFile((m_resultPath + "/assetcatalog.xml").c_str(), AZ::DataStream::ST_BINARY, &m_catalog))
            {
                Print(true, "Cannot write the list of the prepared data.");
                return false;
            }
            return true;
        }

        // One line for each job, file and dependency, with tabs between the values.
        void WriteFinishedJobs() const
        {
            std::ofstream file(ToPath(m_workPath + "/jobs.txt"), std::ios::binary);
            for (const auto& job : m_jobs)
            {
                if (job->failed || job->fingerprint == 0)
                {
                    continue;
                }
                file << "J\t" << job->GetKey() << "\t" << job->fingerprint << "\n";
                for (const Product& product : job->products)
                {
                    file << "P\t" << product.file << "\t" << product.intermediate << "\t" << product.subId << "\t"
                         << product.type.ToString<AZStd::string>().c_str() << "\n";
                    for (const AZ::Data::ProductDependency& dependency : product.dependencies)
                    {
                        file << "D\t" << dependency.m_assetId.m_guid.ToString<AZStd::string>().c_str() << "\t"
                             << dependency.m_assetId.m_subId << "\t" << dependency.m_flags.to_ullong() << "\n";
                    }
                }
            }
        }

        void ReadFinishedJobs()
        {
            std::ifstream file(ToPath(m_workPath + "/jobs.txt"), std::ios::binary);
            FinishedJob* job = nullptr;
            for (std::string line; std::getline(file, line);)
            {
                std::vector<std::string> values;
                std::istringstream stream(line);
                for (std::string value; std::getline(stream, value, '\t');)
                {
                    values.push_back(value);
                }
                if (values.size() == 3 && values[0] == "J")
                {
                    job = &m_finishedJobs[values[1]];
                    job->fingerprint = strtoull(values[2].c_str(), nullptr, 10);
                }
                else if (values.size() == 5 && values[0] == "P" && job)
                {
                    Product product;
                    product.file = values[1];
                    product.intermediate = values[2] == "1";
                    product.subId = AZ::u32(strtoul(values[3].c_str(), nullptr, 10));
                    product.type = AZ::Uuid::CreateString(values[4].c_str());
                    job->products.push_back(product);
                }
                else if (values.size() == 4 && values[0] == "D" && job && !job->products.empty())
                {
                    const AZ::Data::AssetId id(
                        AZ::Uuid::CreateString(values[1].c_str()), AZ::u32(strtoul(values[2].c_str(), nullptr, 10)));
                    job->products.back().dependencies.push_back(
                        { id, AZStd::bitset<64>(strtoull(values[3].c_str(), nullptr, 10)) });
                }
            }
        }

        // Accepts a full path, or a path inside one of the source folders.
        bool FindSource(std::string path, Source& source)
        {
            std::replace(path.begin(), path.end(), '\\', '/');
            const std::string lower = Lower(path);
            for (const std::string& folder : m_folders)
            {
                const std::string start = Lower(folder) + "/";
                if (lower.compare(0, start.size(), start) == 0)
                {
                    path = path.substr(start.size());
                    break;
                }
            }
            std::shared_lock<std::shared_mutex> lock(m_sourceMutex);
            const auto found = m_sources.find(Lower(path));
            if (found != m_sources.end())
            {
                source = found->second;
                return true;
            }
            // Images are only there in their prepared form.
            source = { m_folders.size() > 1 ? m_folders[1] : std::string(), path };
            return m_baseIds.count(source.GetId()) > 0;
        }

        static void SetInfo(const Source& source, AZ::Data::AssetInfo& info, AZStd::string& folder)
        {
            info = {};
            info.m_assetId = AZ::Data::AssetId(source.GetId(), 0);
            info.m_relativePath = ToAz(source.file);
            folder = ToAz(source.folder);
        }

        void RegisterBuilderInformation(const AssetBuilderSDK::AssetBuilderDesc& description) override
        {
            m_builders.push_back(std::make_unique<AssetBuilderSDK::AssetBuilderDesc>(description));
        }

        bool GenerateRelativeSourcePath(const AZStd::string& sourcePath, AZStd::string& relativePath, AZStd::string& rootPath) override
        {
            Source source;
            if (!FindSource(ToText(sourcePath), source))
            {
                relativePath = sourcePath;
                return false;
            }
            relativePath = ToAz(source.file);
            rootPath = ToAz(source.folder);
            return true;
        }

        bool GetSourceInfoBySourcePath(const char* sourcePath, AZ::Data::AssetInfo& info, AZStd::string& folder) override
        {
            Source source;
            if (!FindSource(sourcePath, source))
            {
                return false;
            }
            SetInfo(source, info, folder);
            return true;
        }

        bool GetSourceInfoBySourceUUID(const AZ::Uuid& id, AZ::Data::AssetInfo& info, AZStd::string& folder) override
        {
            std::shared_lock<std::shared_mutex> lock(m_sourceMutex);
            const auto found = m_sourcesById.find(id);
            if (found == m_sourcesById.end())
            {
                return false;
            }
            SetInfo(found->second, info, folder);
            return true;
        }

        bool GetScanFolders(AZStd::vector<AZStd::string>& folders) override
        {
            for (const std::string& folder : m_folders)
            {
                folders.push_back(ToAz(folder));
            }
            return true;
        }

        bool GetAssetSafeFolders(AZStd::vector<AZStd::string>& folders) override
        {
            return GetScanFolders(folders);
        }

        // The builders do not ask the rest.
        bool GetRelativeProductPathFromFullSourceOrProductPath(const AZStd::string&, AZStd::string&) override
        {
            return false;
        }
        bool GetFullSourcePathFromRelativeProductPath(const AZStd::string&, AZStd::string&) override
        {
            return false;
        }
        bool GetAssetInfoById(
            const AZ::Data::AssetId&, const AZ::Data::AssetType&, const AZStd::string&, AZ::Data::AssetInfo&, AZStd::string&) override
        {
            return false;
        }
        bool IsAssetPlatformEnabled(const char* platform) override
        {
            return std::string(platform) == kPlatform;
        }
        int GetPendingAssetsForPlatform(const char*) override
        {
            return 0;
        }
        bool GetAssetsProducedBySourceUUID(const AZ::Uuid&, AZStd::vector<AZ::Data::AssetInfo>&) override
        {
            return false;
        }
        bool ClearFingerprintForAsset(const AZStd::string&) override
        {
            return false;
        }

        const SpeedAtomBuildRequest m_request;
        const std::string m_sourcePath;
        const std::string m_basePath;
        const std::string m_azslcPath;
        const std::string m_workPath;
        const std::string m_resultPath;
        const std::string m_intermediatePath;
        const std::string m_temporaryPath;
        std::vector<std::string> m_folders;

        std::vector<std::unique_ptr<AssetBuilderSDK::AssetBuilderDesc>> m_builders;
        AZ::RPI::MaterialFunctorSourceDataRegistration m_functors;
        AZ::RPI::MaterialBuilder m_materialBuilder;
        AZ::RPI::MaterialTypeBuilder m_materialTypeBuilder;
        AZ::RPI::AnyAssetBuilder m_anyAssetBuilder;
        AZ::RPI::PassBuilder m_passBuilder;
        AZ::RPI::AssetHandlerPtrList m_assetHandlers;

        std::shared_mutex m_sourceMutex;
        std::map<std::string, Source> m_sources; // By the path in small letters.
        std::map<AZ::Uuid, Source> m_sourcesById;
        std::set<AZ::Uuid> m_baseIds;

        std::vector<std::unique_ptr<Job>> m_jobs;
        std::map<std::string, Job*> m_jobsByKey;
        std::map<std::string, FinishedJob> m_finishedJobs;
        std::mutex m_hashMutex;
        std::map<std::string, AZ::u64> m_fileHashes;
        AZ::u64 m_toolHash = 0;
        AZ::u64 m_scriptHash = 0;
        std::mutex m_scriptMutex;
        std::mutex m_catalogMutex;
        AzFramework::AssetRegistry m_catalog;
        std::mutex m_messageMutex;

        std::atomic<AZ::u64> m_jobNumber = 0;
        std::atomic<uint32_t> m_madeJobs = 0;
        std::atomic<uint32_t> m_unchangedJobs = 0;
        std::atomic<uint32_t> m_failedJobs = 0;
    };
} // namespace

extern "C" bool speed_atom_build_data(const SpeedAtomBuildRequest* request, SpeedAtomBuildResult* result)
{
    *result = {};
    try
    {
        const std::string workPath = FullPath(request->workPath);
        // First and last, as the rest uses O3DE's memory.
        std::unique_ptr<BuilderApplication> application(new BuilderApplication(workPath + "/Cache/" + kPlatform, workPath + "/User"));
        return std::make_unique<AssetBuilder>(*request, workPath)->Run(*application, *result);
    }
    catch (const std::exception& exception)
    {
        request->message(request->user, true, exception.what());
        return false;
    }
}
