#include "atom_application.h"

#include <AzCore/Asset/AssetManagerComponent.h>
#include <AzCore/Debug/Budget.h>
#include <AzCore/IO/Streamer/StreamerComponent.h>
#include <AzCore/Jobs/JobManagerComponent.h>
#include <AzCore/Module/Module.h>
#include <AzCore/Script/ScriptSystemComponent.h>
#include <AzCore/Task/TaskGraphSystemComponent.h>
#include <AzFramework/Asset/AssetCatalogBus.h>
#include <AzFramework/Asset/AssetCatalogComponent.h>
#include <AzFramework/Asset/AssetRegistry.h>
#include <AzFramework/Device/DeviceAttributesSystemComponent.h>
#include <AzFramework/IO/LocalFileIO.h>
#include <AzFramework/Quality/QualitySystemComponent.h>
#include <AzFramework/Scene/SceneSystemComponent.h>
#include <AzFramework/StringFunc/StringFunc.h>
#include <AzFramework/Visibility/OctreeSystemComponent.h>

AZ_DEFINE_BUDGET(AzFramework); // Normally in O3DE's module of AzFramework.

extern "C" AZ::Module* CreateModuleClass_Gem_Atom_RHI_Private();
extern "C" AZ::Module* CreateModuleClass_Gem_Atom_RHI_DX12_Private();
extern "C" AZ::Module* CreateModuleClass_Gem_Atom_RPI_Private();
extern "C" AZ::Module* CreateModuleClass_Gem_Atom_Feature_Common();

namespace
{
    // The settings of O3DE that Atom reads while running, from the *.setreg files of O3DE. The attachment pool holds the
    // render targets, history images and shadow maps of all viewports; Atom's default of 512 MB is too small for that.
    constexpr const char* kSettings = R"json(,
"Streamer":{"UseAllHardware":false,"ReportHardware":false,"Profiles":{"Generic":{"Stack":{
"Drive":{"$type":"AZ::IO::WindowsStorageDriveConfig","MaxFileHandles":32,"MaxMetaDataCache":32,"Overcommit":8,
"EnableFileSharing":false,"EnableUnbufferedReads":true,"MinimalReporting":true},
"Splitter":{"$type":"AZ::IO::ReadSplitterConfig","BufferSizeMib":6,"SplitSize":"MaxTransfer","AdjustOffset":true,
"SplitAlignedRequests":false},
"Cache":{"$type":"AZ::IO::BlockCacheConfig","CacheSizeMib":10,"BlockSize":"MaxTransfer"},
"Dedicated cache":{"$type":"AZ::IO::DedicatedCacheConfig","CacheSizeMib":2,"BlockSize":"MemoryAlignment","WriteOnlyEpilog":true},
"Decompressor":{"$type":"AZ::IO::FullFileDecompressorConfig","MaxNumReads":2,"MaxNumJobs":2}}}}}}},
"O3DE":{
"Application":{"LifecycleEvents":{"SystemComponentsActivated":{},"SystemComponentsDeactivated":{},"ReflectionManagerAvailable":{},
"ReflectionManagerUnavailable":{},"SystemAllocatorCreated":{},"SystemAllocatorPendingDestruction":{},"SettingsRegistryAvailable":{},
"SettingsRegistryUnavailable":{},"ConsoleAvailable":{},"ConsoleUnavailable":{},"GemsLoaded":{},"GemsUnloaded":{},"FileIOAvailable":{},
"FileIOUnavailable":{},"LegacySystemInterfaceCreated":{},"CriticalAssetsCompiled":{},"LegacyCommandLineProcessed":{}}},
"Quality":{"DefaultGroup":"q_general","Groups":{
"q_general":{"Levels":["Low","Medium","High","VeryHigh"],"Default":3,"Settings":{"q_graphics":[0,1,2,3]}},
"q_graphics":{"Levels":["Low","Medium","High","VeryHigh"],"Default":3,"Settings":{"q_shadows":[0,1,2,3]}},
"q_shadows":{"Levels":["Low","Medium","High","VeryHigh"],"Settings":{}}},"Devices":{}},
"Atom":{
"RHI":{"PhysicalDeviceDriverInfo":{"$type":"AZ::RHI::PhysicalDeviceDriverValidator","DriverInfo":{
"nVidia":{"$type":"AZ::RHI::PhysicalDeviceDriverInfo","vendor":"nVidia","minVersion":"441.66",
"versionsWithIssues":["460.79","460.89"]},
"Intel":{"$type":"AZ::RHI::PhysicalDeviceDriverInfo","vendor":"Intel","minVersion":"0.0","versionWithIssues":[]},
"AMD":{"$type":"AZ::RHI::PhysicalDeviceDriverInfo","vendor":"AMD","minVersion":"0.0.0","versionWithIssues":["22.2.3"]}}},
"PlatformLimits":{"dx12":{"$type":"AZ::DX12::PlatformLimitsDescriptor","DescriptorHeapLimits":{
"DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV":[500000,1000000],"DESCRIPTOR_HEAP_TYPE_SAMPLER":[2048,2048],
"DESCRIPTOR_HEAP_TYPE_RTV":[2048,0],"DESCRIPTOR_HEAP_TYPE_DSV":[2048,0]}}}},
"RPI":{"Initialization":{"CommonSrgsShaderAssetPath":"shaders/sceneandviewsrgs.azshader",
"ImageSystemDescriptor":{"SystemStreamingImagePoolSize":0,"SystemStreamingImagePoolMipBias":0,"SystemAttachmentImagePoolSize":2147483648},
"GpuQuerySystemDescriptor":{"OcclusionQueryCount":128,"StatisticsQueryCount":256,"TimestampQueryCount":256},
"DynamicDrawSystemDescriptor":{"DynamicBufferPoolSize":16777216}},"UseDebugFallbackImages":false},
"Feature":{"SplashScreenEnable":false}}}})json";

    // A path as text in JSON.
    std::string Quoted(const std::string& path)
    {
        std::string result = "\"";
        for (const char c : path)
        {
            result += c == '\\' ? '/' : c;
        }
        return result + "\"";
    }

    std::string BuildSettings(const std::string& dataPath, const std::string& userPath)
    {
        // O3DE looks for its files in <project_cache_path>/<assets>.
        const size_t slash = dataPath.find_last_of("\\/");
        const std::string parent = slash == std::string::npos ? std::string(".") : dataPath.substr(0, slash);
        const std::string folder = slash == std::string::npos ? dataPath : dataPath.substr(slash + 1);
        return "{\"Amazon\":{\"AzCore\":{\"Bootstrap\":{\"project_path\":" + Quoted(dataPath) + ",\"engine_path\":" + Quoted(dataPath) +
            ",\"project_cache_path\":" + Quoted(parent) + ",\"windows_assets\":" + Quoted(folder) + ",\"assets\":" + Quoted(folder) +
            ",\"project_user_path\":" + Quoted(userPath) + ",\"project_log_path\":" + Quoted(userPath) +
            ",\"remote_filesystem\":0,\"connect_to_remote\":0,\"wait_for_connect\":0}" + kSettings; // Continues in "AzCore".
    }
} // namespace

AtomApplication::AtomApplication(const std::string& dataPath, const std::string& userPath)
    : AtomApplication(BuildSettings(dataPath, userPath))
{
    // Needs O3DE's allocators, which the base class creates.
    m_fileIO = std::make_unique<AZ::IO::LocalFileIO>();
    m_fileIO->SetAlias("@products@", dataPath.c_str());
    m_fileIO->SetAlias("@engroot@", dataPath.c_str());
    m_fileIO->SetAlias("@projectroot@", dataPath.c_str());
    m_fileIO->SetAlias("@user@", userPath.c_str());
    m_fileIO->SetAlias("@log@", userPath.c_str());
    AZ::IO::FileIOBase::SetDirectInstance(m_fileIO.get());
    AZ::IO::FileIOBase::SetInstance(m_fileIO.get());
    AzFramework::ApplicationRequests::Bus::Handler::BusConnect();
    AZ::Debug::TraceMessageBus::Handler::BusConnect();
}

AtomApplication::AtomApplication(const std::string& settings)
    : AZ::ComponentApplication(0, nullptr, AZ::ComponentApplicationSettings{ AZStd::string_view(settings.c_str(), settings.size()) })
{
}

AtomApplication::~AtomApplication()
{
    Stop();
    AZ::Debug::TraceMessageBus::Handler::BusDisconnect();
    AzFramework::ApplicationRequests::Bus::Handler::BusDisconnect();
    AZ::IO::FileIOBase::SetInstance(nullptr);
    AZ::IO::FileIOBase::SetDirectInstance(nullptr);
    m_fileIO.reset();
}

bool AtomApplication::Start()
{
    StartupParameters parameters;
    parameters.m_loadDynamicModules = false;
    parameters.m_loadSettingsRegistry = false; // Passed to the constructor.
    AZ::Entity* systemEntity = Create(Descriptor(), parameters);
    if (systemEntity == nullptr)
    {
        return false;
    }
    m_started = true;
    systemEntity->Init();
    systemEntity->Activate();
    if (systemEntity->GetState() != AZ::Entity::State::Active)
    {
        return false;
    }
    AZ::Data::AssetCatalogRequestBus::Broadcast(&AZ::Data::AssetCatalogRequests::LoadCatalog, "@products@/assetcatalog.xml");
    return true;
}

void AtomApplication::Stop()
{
    if (m_started)
    {
        m_started = false;
        AzFramework::ApplicationLifecycleEvents::Bus::Broadcast(&AzFramework::ApplicationLifecycleEvents::OnApplicationAboutToStop);
        Destroy();
    }
}

void AtomApplication::CreateStaticModules(AZStd::vector<AZ::Module*>& outModules)
{
    ComponentApplication::CreateStaticModules(outModules);
    outModules.push_back(CreateModuleClass_Gem_Atom_RHI_Private());
    outModules.push_back(CreateModuleClass_Gem_Atom_RHI_DX12_Private());
    outModules.push_back(CreateModuleClass_Gem_Atom_RPI_Private());
    outModules.push_back(CreateModuleClass_Gem_Atom_Feature_Common());
}

void AtomApplication::RegisterCoreComponents()
{
    ComponentApplication::RegisterCoreComponents();
    RegisterComponentDescriptor(AzFramework::AssetCatalogComponent::CreateDescriptor());
    RegisterComponentDescriptor(AzFramework::SceneSystemComponent::CreateDescriptor());
    RegisterComponentDescriptor(AzFramework::OctreeSystemComponent::CreateDescriptor());
    RegisterComponentDescriptor(AzFramework::DeviceAttributesSystemComponent::CreateDescriptor());
    RegisterComponentDescriptor(AzFramework::QualitySystemComponent::CreateDescriptor());
}

AZ::ComponentTypeList AtomApplication::GetRequiredSystemComponents() const
{
    return {
        azrtti_typeid<AZ::StreamerComponent>(),
        azrtti_typeid<AZ::JobManagerComponent>(),
        azrtti_typeid<AZ::AssetManagerComponent>(),
        azrtti_typeid<AZ::TaskGraphSystemComponent>(),
        azrtti_typeid<AZ::ScriptSystemComponent>(), // Material types have small scripts, for example for transparency.
        azrtti_typeid<AzFramework::AssetCatalogComponent>(),
        azrtti_typeid<AzFramework::SceneSystemComponent>(),
        azrtti_typeid<AzFramework::OctreeSystemComponent>(), // Finds what a camera or light sees.
        azrtti_typeid<AzFramework::DeviceAttributesSystemComponent>(),
        azrtti_typeid<AzFramework::QualitySystemComponent>(),
    };
}

void AtomApplication::Reflect(AZ::ReflectContext* context)
{
    ComponentApplication::Reflect(context);
    if (auto* serializeContext = azrtti_cast<AZ::SerializeContext*>(context))
    {
        AzFramework::AssetRegistry::ReflectSerialize(serializeContext);
    }
}

void AtomApplication::SetSettingsRegistrySpecializations(AZ::SettingsRegistryInterface::Specializations& specializations)
{
    ComponentApplication::SetSettingsRegistrySpecializations(specializations);
}

void AtomApplication::QueryApplicationType(AZ::ApplicationTypeQuery& appType) const
{
    appType.m_maskValue = AZ::ApplicationTypeQuery::Masks::Game;
}

bool AtomApplication::OnPrintf(const char*, const char*)
{
    return true;
}

void AtomApplication::NormalizePath(AZStd::string& path)
{
    AzFramework::StringFunc::Path::Normalize(path);
}

void AtomApplication::NormalizePathKeepCase(AZStd::string& path)
{
    AzFramework::StringFunc::Path::Normalize(path);
}

void AtomApplication::CalculateBranchTokenForEngineRoot(AZStd::string& token) const
{
    token.clear();
}

const AzFramework::CommandLine* AtomApplication::GetCommandLine()
{
    return &m_emptyCommandLine;
}

const AzFramework::CommandLine* AtomApplication::GetApplicationCommandLine()
{
    return &m_emptyCommandLine;
}
