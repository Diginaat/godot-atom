// speed_atom_probe.dll - RPI-backed Atom DX12 shared-output producer (C ABI v2).
// Implements adapters/atom/spike/dx12-shared-export/speed_atom_probe.h (ABI 2) exactly.
//
// Differences from v1 (clear-only RHI probe): boots a real AzFramework::Application (ComponentApplication) with
// absolute module paths for Atom_RHI.Private / Atom_RHI_DX12.Private / Atom_RPI.Private / Atom_Feature_Common,
// loads the cooked asset catalog, builds an RPI::Scene + View + MainPipeline per viewport slot, renders the
// configured assets (e.g. BistroInterior + hero StandardPBR overrides) into K shareable AttachmentImages and
// exports NT handles + shared fences. Rendering/submission is synchronous on the owner thread (request_frame);
// GPU completion is ordered by the two shared fences. No std::_Exit: destroy() stops the application cleanly.
#include "atom_application.h"
#include "atom_scene_host.h"
#include "../atom_gpu_timeline.h"

#include <Atom/Feature/CoreLights/DirectionalLightFeatureProcessorInterface.h>
#include <Atom/Feature/CoreLights/PhotometricValue.h>
#include <Atom/Feature/CoreLights/PointLightFeatureProcessorInterface.h>
#include <Atom/Feature/CoreLights/ShadowConstants.h>
#include <Atom/Feature/ImageBasedLights/ImageBasedLightFeatureProcessorInterface.h>
#include <Atom/Feature/Mesh/MeshFeatureProcessorInterface.h>
#include <Atom/Feature/PostProcess/PostProcessFeatureProcessorInterface.h>
#include <Atom/Feature/PostProcess/PostProcessSettingsInterface.h>
#include <Atom/Feature/SkyBox/SkyBoxFeatureProcessorInterface.h>

#include <Atom/RHI/Device.h>
#include <Atom/RHI/PipelineStateCache.h>
#include <Atom/RHI/RHISystemInterface.h>
#include <Atom/RHI.Reflect/ImageDescriptor.h>
#include <Atom/RHI.Reflect/MultisampleState.h>

#include <Atom/RHI.Reflect/Base.h>
#include <Atom/RPI.Public/Image/AttachmentImage.h>
#include <Atom/RPI.Public/Image/StreamingImage.h>
#include <Atom/RPI.Public/Material/Material.h>
#include <Atom/RPI.Public/Model/Model.h>
#include <Atom/RPI.Public/Pass/ParentPass.h>
#include <Atom/RPI.Public/Image/ImageSystemInterface.h>
#include <Atom/RHI/Fence.h>
#include <Atom/RHI/FrameGraphInterface.h>
#include <Atom/RPI.Public/Pass/FullscreenTrianglePass.h>
#include <Atom/RPI.Public/Pass/PassFilter.h>
#include <Atom/RPI.Public/Pass/ComputePass.h>
#include <Atom/RPI.Public/Pass/RenderPass.h>
#include <Atom/RPI.Public/Pass/PassSystemInterface.h>
#include <Atom/RPI.Public/RPISystemInterface.h>
#include <Atom/RPI.Public/RenderPipeline.h>
#include <Atom/RPI.Public/Culling.h>
#include <Atom/RPI.Public/Scene.h>
#include <Atom/RPI.Public/View.h>
#include <Atom/RPI.Reflect/Asset/AssetUtils.h>
#include <Atom/RPI.Reflect/Image/AttachmentImageAsset.h>
#include <Atom/RPI.Reflect/Image/AttachmentImageAssetCreator.h>
#include <Atom/RPI.Reflect/Material/MaterialAsset.h>
#include <Atom/RPI.Reflect/Image/StreamingImageAsset.h>
#include <Atom/RPI.Reflect/Model/ModelAsset.h>
#include <Atom/RPI.Reflect/Pass/PassTemplate.h>
#include <Atom/RPI.Reflect/Model/ModelLodAsset.h>
#include <Atom/RPI.Reflect/System/RenderPipelineDescriptor.h>

#include <AzCore/Console/IConsole.h>
#include <AzCore/Asset/AssetManager.h>
#include <AzCore/Compression/zstd_compression.h>
#include <AzCore/Component/ComponentApplication.h>
#include <AzCore/Math/Aabb.h>
#include <AzCore/Math/Color.h>
#include <AzCore/Math/Matrix3x4.h>
#include <AzCore/Math/Matrix4x4.h>
#include <AzCore/Math/MatrixUtils.h>
#include <AzCore/Math/MathUtils.h>
#include <AzCore/Math/PackedVector3.h>
#include <AzCore/Module/ModuleManagerBus.h>
#include <AzCore/std/containers/vector.h>
#include <AzCore/std/string/string.h>
#include <AzCore/std/utility/move.h>

// DX12 private headers (same use as the M1/M2 host and v1 probe).
#include <RHI/CommandQueue.h>
#include <RHI/CommandQueueContext.h>
#include <RHI/Device.h>
#include <RHI/Fence.h>
#include <RHI/Image.h>

#include <Windows.h>
#include <d3d12.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <new>
#include <string>
#include <tuple>
#include <vector>

namespace
{
// SPEED_ATOM_DRED=1 makes D3D12 record what the GPU was doing, and prints that when the device is lost.
bool DredEnabled()
{
    static const bool enabled = std::getenv("SPEED_ATOM_DRED") != nullptr;
    return enabled;
}

// Only affects devices that are created afterwards.
void EnableDred()
{
    Microsoft::WRL::ComPtr<ID3D12DeviceRemovedExtendedDataSettings1> settings;
    if (DredEnabled() && SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&settings))))
    {
        settings->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
        settings->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
        settings->SetBreadcrumbContextEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
    }
}

void PrintDred(ID3D12Device* device)
{
    if (!DredEnabled())
    {
        return;
    }
    std::printf("SPEED_ATOM_DRED reason=0x%08lx\n", static_cast<unsigned long>(device->GetDeviceRemovedReason()));
    Microsoft::WRL::ComPtr<ID3D12DeviceRemovedExtendedData1> data;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&data))))
    {
        std::fflush(stdout);
        return;
    }
    D3D12_DRED_PAGE_FAULT_OUTPUT1 fault = {};
    if (SUCCEEDED(data->GetPageFaultAllocationOutput1(&fault)))
    {
        std::printf("SPEED_ATOM_DRED page_fault_address=0x%llx\n", static_cast<unsigned long long>(fault.PageFaultVA));
        const auto print = [](const char* kind, const D3D12_DRED_ALLOCATION_NODE1* node)
        {
            for (int i = 0; node != nullptr && i < 12; ++i, node = node->pNext)
            {
                std::printf("SPEED_ATOM_DRED %s type=%d name=%ls\n", kind, static_cast<int>(node->AllocationType), node->ObjectNameW ? node->ObjectNameW : L"?");
            }
        };
        print("existing", fault.pHeadExistingAllocationNode);
        print("freed", fault.pHeadRecentFreedAllocationNode);
    }
    D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1 crumbs = {};
    if (SUCCEEDED(data->GetAutoBreadcrumbsOutput1(&crumbs)))
    {
        for (const D3D12_AUTO_BREADCRUMB_NODE1* node = crumbs.pHeadAutoBreadcrumbNode; node != nullptr; node = node->pNext)
        {
            const UINT done = node->pLastBreadcrumbValue ? *node->pLastBreadcrumbValue : 0;
            if (done == node->BreadcrumbCount || done == 0)
            {
                continue; // Finished or not started.
            }
            std::printf("SPEED_ATOM_DRED unfinished list=%ls done=%u of %u\n", node->pCommandListDebugNameW ? node->pCommandListDebugNameW : L"?", done, node->BreadcrumbCount);
            for (UINT i = done > 6 ? done - 6 : 0; i < node->BreadcrumbCount && i < done + 4; ++i)
            {
                std::printf("SPEED_ATOM_DRED   %s op %u: %d\n", i < done ? "done" : "open", i, static_cast<int>(node->pCommandHistory[i]));
            }
            for (UINT i = 0; i < node->BreadcrumbContextsCount; ++i)
            {
                const D3D12_DRED_BREADCRUMB_CONTEXT& context = node->pBreadcrumbContexts[i];
                if (context.BreadcrumbIndex + 40 > done && context.BreadcrumbIndex < done + 4)
                {
                    std::printf("SPEED_ATOM_DRED   context op %u: %ls\n", context.BreadcrumbIndex, context.pContextString);
                }
            }
        }
    }
    std::fflush(stdout);
}

ID3D12Device* g_dredDevice = nullptr;

// After the device is lost the driver often crashes before the loss is noticed, so print the record then as well.
LONG CALLBACK DredOnCrash(EXCEPTION_POINTERS* info)
{
    static std::atomic_flag printed = ATOMIC_FLAG_INIT;
    if (info->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && g_dredDevice != nullptr && !printed.test_and_set())
    {
        PrintDred(g_dredDevice);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

    constexpr uint32_t kInstanceMagic = 0x53505232u; // 'SPR2'
    constexpr uint32_t kViewportMagic = 0x53505632u; // 'SPV2'
    constexpr uint32_t kMinDim = 64u;
    constexpr uint32_t kMaxDim = 3840u;
    constexpr uint32_t kDefaultRingDepth = 3u;
    constexpr uint32_t kDefaultWidth = 1280u;
    constexpr uint32_t kDefaultHeight = 720u;
    constexpr uint32_t kRingFormatTypelessRgba8 = 27u;
    constexpr uint16_t kLastErrorTextCap = 160u;
    constexpr uint32_t kMaxMeshes = 64u;
    constexpr uint32_t kMaxPathBytes = 1024u;    // including NUL
    constexpr uint32_t kMaxAssetPathBytes = 256u; // including NUL
    constexpr float kDefaultLightLux = 8.0f;
    constexpr int kMaxInitTicks = 16;
    constexpr int kMaxMeshSettleTicks = 24;

    constexpr const char* kRequiredFeatureProcessors[] = {
        "AZ::Render::TransformServiceFeatureProcessor",
        "AZ::Render::MeshFeatureProcessor",
        "AZ::Render::SkinnedMeshFeatureProcessor",
        "AZ::Render::DirectionalLightFeatureProcessor",
        "AZ::Render::SimplePointLightFeatureProcessor",
        "AZ::Render::SimpleSpotLightFeatureProcessor",
        "AZ::Render::PointLightFeatureProcessor",
        "AZ::Render::DiskLightFeatureProcessor",
        "AZ::Render::CapsuleLightFeatureProcessor",
        "AZ::Render::QuadLightFeatureProcessor",
        "AZ::Render::PolygonLightFeatureProcessor",
        "AZ::Render::DecalTextureArrayFeatureProcessor",
        "AZ::Render::ProjectedShadowFeatureProcessor",
        "AZ::Render::ImageBasedLightFeatureProcessor",
        "AZ::Render::SkyBoxFeatureProcessor",
        "AZ::Render::PostProcessFeatureProcessor",
        "AZ::Render::AcesDisplayMapperFeatureProcessor",
        "AZ::Render::ReflectionProbeFeatureProcessor",
        "AZ::Render::SpecularReflectionsFeatureProcessor",
        "AZ::Render::SMAAFeatureProcessor",
        "AZ::Render::SkyAtmosphereFeatureProcessor",
        "AZ::Render::VolumetricFogFeatureProcessor",
    };

    // Ambient light and the view through the windows. Products of Atom_Feature_Common / the asset project.
    constexpr const char* kIblDiffusePath =
        "materialeditor/lightingpresets/lythwood_room_4k_latlong_iblskyboxcm_ibldiffuse.exr.streamingimage";
    constexpr const char* kIblSpecularPath =
        "materialeditor/lightingpresets/lythwood_room_4k_latlong_iblskyboxcm_iblspecular.exr.streamingimage";
    constexpr const char* kSkyboxPath =
        "lightingpresets/lowcontrast/palermo_sidewalk_4k_iblskyboxcm.exr.streamingimage";
    constexpr float kIblExposureStops = -1.5f;
    constexpr float kSkyboxExposureStops = 0.0f;

    constexpr float kSunShadowFarMetres = 40.0f;
    constexpr uint16_t kSunShadowCascades = 4;

    // Material slots whose geometry is a lamp; every separate lamp of a slot gets its own point light.
    struct LampSlot
    {
        const char* slot;       // sanitized slot name
        float candela;
        bool belowGeometry;     // emit from under the lamp shade instead of from its centre
        bool shadows;
    };
    constexpr LampSlot kLampSlots[] = {
        { "paris_ceiling_lamp", 6.0f, true, true },
        { "master_interior_01_paris_lantern", 6.0f, true, true },
        { "paris_wall_light_interior", 2.5f, false, false },
    };
    constexpr float kLampColor[3] = { 1.0f, 0.78f, 0.52f }; // about 3000 K
    constexpr float kLampAttenuationRadius = 9.0f;
    constexpr float kLampBulbRadius = 0.05f;
    constexpr float kLampClusterCell = 0.15f;  // metres; parts of one lamp closer than two cells are merged
    constexpr float kLampBelowOffset = 0.06f;
    constexpr size_t kMaxLampLights = 32;
    constexpr size_t kMaxShadowedLampLights = 8; // each one renders six shadow faces

    struct Instance;
    struct Viewport;

    struct MeshConfig
    {
        std::string modelPath;
        std::string materialPath; // empty = none (NULL)
        std::string mapPath;      // empty = none (NULL)
    };

    // A scene of Atom with what the host put into it. Atom does no work for a scene without a viewport that renders.
    struct World
    {
        AZ::RPI::ScenePtr scene;
        bool sceneActivated = false;
        bool sceneRegistered = false;
        AZ::RPI::ViewPtr view; // of the viewport that was drawn last, which the shadows follow
        SceneHost host;
        bool hostReady = false;

        ~World()
        {
            if (hostReady)
            {
                host.Shutdown();
            }
            view = nullptr;
            if (sceneRegistered)
            {
                if (AZ::RPI::RPISystemInterface* rpi = AZ::RPI::RPISystemInterface::Get(); rpi != nullptr)
                {
                    rpi->UnregisterScene(scene);
                }
            }
            if (sceneActivated)
            {
                scene->Deactivate();
            }
        }
    };

    // All AzCore/RPI objects live in LoadedState, allocated only after AzFramework::Application::Start().
    struct LoadedState
    {
        struct Mesh
        {
            std::string modelPath;
            AZ::Data::Asset<AZ::RPI::ModelAsset> modelAsset;
            AZ::Data::Asset<AZ::RPI::MaterialAsset> fallbackAsset;
            AZ::Data::Instance<AZ::RPI::Material> fallbackMaterial;
            AZ::Render::MeshFeatureProcessorInterface::MeshHandle handle;
            bool hasHandle = false;
        };

        AZStd::array<AZStd::unique_ptr<World>, SPEED_ATOM_SCENE_MAX_WORLDS> worlds; // the first always exists
        World* world = nullptr; // that the calls of the host apply to
        AZStd::shared_ptr<SceneHost::Assets> assets;
        AZ::Data::Instance<AZ::RPI::AttachmentImage> brdfTexture; // kept alive between viewports; rendered only once
        AZ::RHI::Device* rhiDevice = nullptr;
        AZ::DX12::Device* dx12Device = nullptr;
        ID3D12DeviceX* d3dDevice = nullptr;
        SpeedAtomLuid luid{};
        AZStd::vector<Mesh> meshes;
        AZ::Render::DirectionalLightFeatureProcessorInterface* lightFp = nullptr;
        AZ::Render::DirectionalLightFeatureProcessorInterface::LightHandle lightHandle;
        bool hasLight = false;
        AZ::Render::PointLightFeatureProcessorInterface* pointLightFp = nullptr;
        AZStd::vector<AZ::Render::PointLightFeatureProcessorInterface::LightHandle> lampLights;
        float sceneRadius = 1.0f;
    };

    struct Instance
    {
        uint32_t magic = 0; // kInstanceMagic only when fully created
        DWORD ownerThreadId = 0;
        bool hostSynchronized = false; // SPEED_ATOM_CONFIG_HOST_SYNCHRONIZED

        // Every call from the host starts with this.
        bool MayCall() const
        {
            if (hostSynchronized)
            {
                // Only one thread at a time is inside Atom, but not always the same one. Assets finish loading on this one.
                AZ::Data::AssetManager::Instance().SetMainThread(AZStd::this_thread::get_id());
                return true;
            }
            return ownerThreadId == GetCurrentThreadId();
        }
        uint32_t ringDepth = kDefaultRingDepth;
        uint32_t defaultWidth = kDefaultWidth;
        uint32_t defaultHeight = kDefaultHeight;
        std::string userPath;
        std::string dataPath;
        std::vector<MeshConfig> meshes;
        SpeedAtomProbeCamera initialCamera{};
        float lightLux = kDefaultLightLux;
        float lightDir[3] = { 0.2f, 0.5f, -0.84f };
        bool hostScene = false; // SPEED_ATOM_CONFIG_HOST_SCENE
        SpeedAtomLuid requiredLuid{};

        AtomApplication* app = nullptr;
        bool appStarted = false;
        LoadedState* loaded = nullptr;

        uint32_t generation = 0;
        Viewport* viewports = nullptr;
    };

    // One end of a pause in the frame: signals a fence after drawing, or waits for one before it.
    class HostEffectPass final : public AZ::RPI::FullscreenTrianglePass
    {
    public:
        AZ_RTTI(HostEffectPass, "{6B0E5C0B-6A0D-4C6B-9C39-0F6A3E1D7A52}", AZ::RPI::FullscreenTrianglePass);
        AZ_CLASS_ALLOCATOR(HostEffectPass, AZ::SystemAllocator);

        static AZ::RPI::Ptr<AZ::RPI::Pass> Create(const AZ::RPI::PassDescriptor& descriptor)
        {
            return aznew HostEffectPass(descriptor);
        }

        AZ::RHI::Fence* m_signal = nullptr;
        AZ::RHI::Fence* m_wait = nullptr;
        bool m_isInFrame = false;

    private:
        explicit HostEffectPass(const AZ::RPI::PassDescriptor& descriptor)
            : AZ::RPI::FullscreenTrianglePass(descriptor)
        {
        }

        void SetupFrameGraphDependencies(AZ::RHI::FrameGraphInterface frameGraph) override
        {
            AZ::RPI::FullscreenTrianglePass::SetupFrameGraphDependencies(frameGraph);
            if (m_signal != nullptr)
            {
                frameGraph.SignalFence(*m_signal);
            }
            if (m_wait != nullptr)
            {
                frameGraph.WaitFence(*m_wait);
            }
            m_isInFrame = true;
        }
    };

    // See speed_atom_scene_viewport_set_projection.
    struct Projection
    {
        bool isOrthogonal = false;
        float sides[4] = { -1.0f, 1.0f, -1.0f, 1.0f }; // left, right, bottom, top

        // Whether it needs more than the field of view of the camera
        bool IsSpecial() const
        {
            const float tolerance = 1.0e-4f;
            return isOrthogonal || std::abs(sides[0] + sides[1]) > tolerance * (sides[1] - sides[0]) ||
                std::abs(sides[2] + sides[3]) > tolerance * (sides[3] - sides[2]);
        }
    };

    // A moment at which the host changes the image, see SpeedAtomSceneEffectImage.
    struct HostEffect
    {
        AZ::Data::Instance<AZ::RPI::AttachmentImage> image; // empty until the host asks for it
        AZ::RHI::Ptr<AZ::RHI::Fence> reached;
        AZ::RHI::Ptr<AZ::RHI::Fence> done;
        HANDLE handles[3] = { nullptr, nullptr, nullptr }; // of the three above
        uint64_t value = 0; // of both fences in the last frame, 0 if it did not pause
    };

    struct Viewport
    {
        uint32_t magic = 0; // kViewportMagic
        Instance* instance = nullptr;
        World* world = nullptr; // that it shows
        Viewport* next = nullptr;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t slotCount = 0;
        uint32_t generation = 0;
        AZ::Data::Asset<AZ::RPI::AttachmentImageAsset> imageAssets[SPEED_ATOM_PROBE_MAX_SLOTS];
        AZ::Data::Instance<AZ::RPI::AttachmentImage> images[SPEED_ATOM_PROBE_MAX_SLOTS]; // shared with the host, so they must outlive every pass rebuild
        AZ::RPI::RenderPipelinePtr pipeline; // draws into one of the images, see SetOutputImage
        AZ::RPI::ViewPtr view; // remembers the previous camera, so viewports cannot share it
        uint32_t antialiasing = 0; // SPEED_ATOM_AA_*
        uint32_t msaaSamples = 1;
        bool transparent = false; // its background
        AZ::DX12::Fence readyFence;
        AZ::DX12::Fence recycleFence;
        HANDLE slotHandles[SPEED_ATOM_PROBE_MAX_SLOTS] = { nullptr, nullptr, nullptr };
        // Empty until the host asks for the depth.
        AZ::Data::Asset<AZ::RPI::AttachmentImageAsset> depthAssets[SPEED_ATOM_PROBE_MAX_SLOTS];
        AZ::Data::Instance<AZ::RPI::AttachmentImage> depthImages[SPEED_ATOM_PROBE_MAX_SLOTS];
        HANDLE depthHandles[SPEED_ATOM_PROBE_MAX_SLOTS] = { nullptr, nullptr, nullptr };
        bool sharesDepth = false;
        // Empty until the host asks for them, see SpeedAtomSceneLightImages.
        AZ::Data::Asset<AZ::RPI::AttachmentImageAsset> lightInputAssets[2];
        AZ::Data::Instance<AZ::RPI::AttachmentImage> lightInputs[2];
        HANDLE lightInputHandles[2] = { nullptr, nullptr };
        AZ::Data::Instance<AZ::RPI::AttachmentImage> light;
        HANDLE lightHandle = nullptr;
        bool drawsLightInputs = false;
        bool usesLight = false;
        bool usedLight = false; // in the frame before
        uint32_t blurredLightSlot = 0;
        uint64_t lightValue = 0; // of lightWritten, that the frame waits for; 0 for none
        AZ::RHI::Ptr<AZ::RHI::Fence> lightWritten;
        HANDLE lightWrittenHandle = nullptr;
        HostEffect effects[SPEED_ATOM_EFFECT_COUNT];
        uint32_t usedEffects = 0; // a bit for each
        AZ::Matrix4x4 lastWorldToClip = AZ::Matrix4x4::CreateIdentity(); // of the last frame, which the light belongs to
        AZ::Matrix4x4 olderWorldToClip = AZ::Matrix4x4::CreateIdentity(); // of the frame before that
        HANDLE readyHandle = nullptr;
        HANDLE recycleHandle = nullptr;
        uint32_t nextSlot = 0;
        bool visible = true;
        bool hasPending = false;
        uint32_t reservedSlot = SPEED_ATOM_PROBE_MAX_SLOTS; // The host knows already that the next frame goes here.
        SpeedAtomFrame pendingFrame{};
        bool slotUsed[SPEED_ATOM_PROBE_MAX_SLOTS] = { false, false, false };
        uint64_t lastRecycleToken[SPEED_ATOM_PROBE_MAX_SLOTS] = { 0, 0, 0 };
        uint64_t readyValue = 0;
        uint64_t framesRendered = 0;
        uint64_t framesSkipped = 0;
        uint64_t ringRebuilds = 0;
        uint32_t lastError = 0;
        char lastErrorText[kLastErrorTextCap] = { 0 };
        SpeedAtomProbeCamera camera{};
        Projection projection;
        uint32_t layers = ~0u; // that it shows
        bool cameraDirty = false;
    };

    Instance* g_instance = nullptr;
    bool g_creating = false;

    void ClearErr(char* err, uint32_t errCap)
    {
        if (err != nullptr && errCap > 0)
        {
            err[0] = '\0';
        }
    }

    void SetErr(char* err, uint32_t errCap, const char* format, ...)
    {
        if (err == nullptr || errCap == 0)
        {
            return;
        }
        char buffer[SPEED_ATOM_PROBE_ERR_CAP];
        va_list args;
        va_start(args, format);
        std::vsnprintf(buffer, sizeof(buffer), format, args);
        va_end(args);
        const size_t length = strnlen(buffer, sizeof(buffer) - 1);
        const size_t copy = length < (errCap - 1) ? length : (errCap - 1);
        std::memcpy(err, buffer, copy);
        err[copy] = '\0';
    }

    void RecordViewportError(Viewport* viewport, uint32_t status, const char* format, ...)
    {
        if (viewport == nullptr)
        {
            return;
        }
        char buffer[kLastErrorTextCap];
        va_list args;
        va_start(args, format);
        std::vsnprintf(buffer, sizeof(buffer), format, args);
        va_end(args);
        buffer[kLastErrorTextCap - 1] = '\0';
        const size_t length = strnlen(buffer, kLastErrorTextCap - 1);
        viewport->lastError = status;
        std::memset(viewport->lastErrorText, 0, kLastErrorTextCap);
        std::memcpy(viewport->lastErrorText, buffer, length);
    }

    bool IsValidInstance(const void* instance)
    {
        return instance != nullptr && instance == g_instance && static_cast<const Instance*>(instance)->magic == kInstanceMagic;
    }

    // Walks the instance's viewport list by pointer identity before dereferencing, so NULL/foreign/stale handles
    // are rejected as no-ops / INVALID_ARGUMENT without ever dereferencing an unknown address.
    bool IsValidViewport(const Instance* instance, const void* viewport)
    {
        if (instance == nullptr || instance->magic != kInstanceMagic || viewport == nullptr)
        {
            return false;
        }
        for (const Viewport* vp = instance->viewports; vp != nullptr; vp = vp->next)
        {
            if (static_cast<const void*>(vp) == viewport)
            {
                return vp->magic == kViewportMagic && vp->instance == instance;
            }
        }
        return false;
    }

    bool CheckOwnerThread(const Instance* instance, char* err, uint32_t errCap)
    {
        if (instance == nullptr || !instance->MayCall())
        {
            SetErr(err, errCap, "call made from a thread other than the owner thread");
            return false;
        }
        return true;
    }

    bool IsFiniteFloat(float v)
    {
        return std::isfinite(v) != 0;
    }

    bool IsValidUtf8(const char* s, size_t len)
    {
        size_t i = 0;
        while (i < len)
        {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            if (c == 0)
            {
                return false; // embedded NUL (cannot happen with strnlen, kept defensive)
            }
            if (c < 0x80)
            {
                ++i;
                continue;
            }
            size_t extra = 0;
            unsigned int cp = 0;
            if ((c & 0xE0) == 0xC0) { extra = 1; cp = c & 0x1F; }
            else if ((c & 0xF0) == 0xE0) { extra = 2; cp = c & 0x0F; }
            else if ((c & 0xF8) == 0xF0) { extra = 3; cp = c & 0x07; }
            else { return false; }
            if (i + extra >= len)
            {
                return false;
            }
            for (size_t k = 1; k <= extra; ++k)
            {
                const unsigned char cc = static_cast<unsigned char>(s[i + k]);
                if ((cc & 0xC0) != 0x80)
                {
                    return false;
                }
                cp = (cp << 6) | (cc & 0x3F);
            }
            if ((extra == 1 && cp < 0x80) || (extra == 2 && cp < 0x800) || (extra == 3 && cp < 0x10000) ||
                cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            {
                return false;
            }
            i += extra + 1;
        }
        return true;
    }

    // Bounded NUL-terminated UTF-8 string read. maxBytesInclNul includes the terminating NUL.
    bool ReadBoundedString(const char* s, bool required, uint32_t maxBytesInclNul, std::string& out, const char* field,
        char* err, uint32_t errCap)
    {
        if (s == nullptr)
        {
            if (required)
            {
                SetErr(err, errCap, "%s must not be NULL", field);
                return false;
            }
            out.clear();
            return true;
        }
        const size_t length = strnlen(s, maxBytesInclNul);
        if (length >= maxBytesInclNul)
        {
            SetErr(err, errCap, "%s is too long or not NUL-terminated (limit %u bytes incl. NUL)", field, maxBytesInclNul);
            return false;
        }
        if (required && length == 0)
        {
            SetErr(err, errCap, "%s must not be empty", field);
            return false;
        }
        if (!IsValidUtf8(s, length))
        {
            SetErr(err, errCap, "%s is not valid UTF-8", field);
            return false;
        }
        out.assign(s, length);
        return true;
    }

    bool IsAbsoluteWindowsPath(const std::string& path)
    {
        if (path.size() >= 3 && std::isalpha(static_cast<unsigned char>(path[0])) != 0 && path[1] == ':' &&
            (path[2] == '\\' || path[2] == '/'))
        {
            return true;
        }
        return path.size() >= 2 && path[0] == '\\' && path[1] == '\\';
    }

    bool ValidateCamera(const SpeedAtomProbeCamera& camera, char* err, uint32_t errCap)
    {
        for (int i = 0; i < 3; ++i)
        {
            if (!IsFiniteFloat(camera.position[i]) || !IsFiniteFloat(camera.forward[i]) || !IsFiniteFloat(camera.up[i]))
            {
                SetErr(err, errCap, "camera position/forward/up must be finite");
                return false;
            }
        }
        if (!IsFiniteFloat(camera.fov_y_deg) || !(camera.fov_y_deg > 1.0f && camera.fov_y_deg < 179.0f))
        {
            SetErr(err, errCap, "camera fov_y_deg must be finite and in (1, 179)");
            return false;
        }
        if (!IsFiniteFloat(camera.near_z) || !IsFiniteFloat(camera.far_z))
        {
            SetErr(err, errCap, "camera near_z/far_z must be finite");
            return false;
        }
        const float fLenSq = camera.forward[0] * camera.forward[0] + camera.forward[1] * camera.forward[1] +
            camera.forward[2] * camera.forward[2];
        const float uLenSq = camera.up[0] * camera.up[0] + camera.up[1] * camera.up[1] + camera.up[2] * camera.up[2];
        if (!(fLenSq > 1e-12f))
        {
            SetErr(err, errCap, "camera forward must be non-zero");
            return false;
        }
        if (!(uLenSq > 1e-12f))
        {
            SetErr(err, errCap, "camera up must be non-zero");
            return false;
        }
        // forward x up must be non-zero (up not parallel to view direction).
        const float cx = camera.forward[1] * camera.up[2] - camera.forward[2] * camera.up[1];
        const float cy = camera.forward[2] * camera.up[0] - camera.forward[0] * camera.up[2];
        const float cz = camera.forward[0] * camera.up[1] - camera.forward[1] * camera.up[0];
        const float cLenSq = cx * cx + cy * cy + cz * cz;
        if (!(cLenSq > (fLenSq * uLenSq) * 1e-12f))
        {
            SetErr(err, errCap, "camera up must not be parallel to forward");
            return false;
        }
        return true;
    }

    bool ValidateConfig(const SpeedAtomProbeConfig* config, char* err, uint32_t errCap)
    {
        if (config == nullptr)
        {
            SetErr(err, errCap, "config must not be NULL");
            return false;
        }
        // Read only struct_size first; short buffers are never read past the first field.
        if (config->struct_size != sizeof(SpeedAtomProbeConfig))
        {
            SetErr(err, errCap, "config struct_size must equal sizeof(SpeedAtomProbeConfig) (%zu)", sizeof(SpeedAtomProbeConfig));
            return false;
        }
        if (config->abi_version != SPEED_ATOM_PROBE_ABI_VERSION)
        {
            SetErr(err, errCap, "config abi_version must be %u (got %u)", SPEED_ATOM_PROBE_ABI_VERSION, config->abi_version);
            return false;
        }
        if ((config->flags & ~(SPEED_ATOM_CONFIG_HOST_SCENE | SPEED_ATOM_CONFIG_HOST_SYNCHRONIZED)) != 0 || config->reserved[0] != 0 || config->reserved[1] != 0 || config->reserved[2] != 0)
        {
            SetErr(err, errCap, "config flags/reserved must be 0");
            return false;
        }
        std::string tmp;
        if (!ReadBoundedString(config->user_path, true, kMaxPathBytes, tmp, "user_path", err, errCap))
        {
            return false;
        }
        if (!IsAbsoluteWindowsPath(tmp))
        {
            SetErr(err, errCap, "user_path must be absolute");
            return false;
        }
        if (!ReadBoundedString(config->data_path, true, kMaxPathBytes, tmp, "data_path", err, errCap))
        {
            return false;
        }
        if (!IsAbsoluteWindowsPath(tmp))
        {
            SetErr(err, errCap, "data_path must be absolute");
            return false;
        }
        const bool hostScene = (config->flags & SPEED_ATOM_CONFIG_HOST_SCENE) != 0;
        if ((config->mesh_count < 1 && !hostScene) || config->mesh_count > kMaxMeshes)
        {
            SetErr(err, errCap, "mesh_count must be in 1..%u", kMaxMeshes);
            return false;
        }
        if (config->meshes == nullptr && config->mesh_count > 0)
        {
            SetErr(err, errCap, "meshes must not be NULL when mesh_count > 0");
            return false;
        }
        for (uint32_t i = 0; i < config->mesh_count; ++i)
        {
            const SpeedAtomProbeMeshDesc& mesh = config->meshes[i];
            if (mesh.flags != 0 || mesh.reserved != 0)
            {
                SetErr(err, errCap, "meshes[%u] flags/reserved must be 0", i);
                return false;
            }
            if (!ReadBoundedString(mesh.model_asset_path, true, kMaxAssetPathBytes, tmp, "meshes[].model_asset_path", err, errCap))
            {
                return false;
            }
            if (mesh.material_asset_path != nullptr &&
                !ReadBoundedString(mesh.material_asset_path, true, kMaxAssetPathBytes, tmp, "meshes[].material_asset_path", err, errCap))
            {
                return false;
            }
            if (mesh.material_map_path != nullptr)
            {
                if (!ReadBoundedString(mesh.material_map_path, true, kMaxPathBytes, tmp, "meshes[].material_map_path", err, errCap))
                {
                    return false;
                }
                if (!IsAbsoluteWindowsPath(tmp))
                {
                    SetErr(err, errCap, "meshes[%u].material_map_path must be absolute", i);
                    return false;
                }
            }
        }
        if (config->ring_depth > SPEED_ATOM_PROBE_MAX_SLOTS)
        {
            SetErr(err, errCap, "ring_depth must be 0 (default %u) or 1..%u", kDefaultRingDepth, SPEED_ATOM_PROBE_MAX_SLOTS);
            return false;
        }
        if (config->width != 0 && (config->width < kMinDim || config->width > kMaxDim))
        {
            SetErr(err, errCap, "width must be 0 or in %u..%u", kMinDim, kMaxDim);
            return false;
        }
        if (config->height != 0 && (config->height < kMinDim || config->height > kMaxDim))
        {
            SetErr(err, errCap, "height must be 0 or in %u..%u", kMinDim, kMaxDim);
            return false;
        }
        if (!ValidateCamera(config->camera, err, errCap))
        {
            return false;
        }
        if (!IsFiniteFloat(config->light_lux))
        {
            SetErr(err, errCap, "light_lux must be finite");
            return false;
        }
        for (int i = 0; i < 3; ++i)
        {
            if (!IsFiniteFloat(config->light_direction[i]))
            {
                SetErr(err, errCap, "light_direction must be finite");
                return false;
            }
        }
        return true;
    }

    std::string SanitizeSlotName(const char* name)
    {
        std::string out;
        bool pendingUnderscore = false;
        for (const char* p = name; p != nullptr && *p != '\0'; ++p)
        {
            const unsigned char c = static_cast<unsigned char>(*p);
            if (std::isalnum(c) != 0)
            {
                if (pendingUnderscore && !out.empty())
                {
                    out.push_back('_');
                }
                pendingUnderscore = false;
                out.push_back(static_cast<char>(std::tolower(c)));
            }
            else
            {
                pendingUnderscore = true;
            }
        }
        return out;
    }

    // Builds CustomMaterialMap for one mesh from the optional TSV file (slot<TAB>product path); returns false
    // with a message in error on any parse/load failure.
    bool BuildMaterialOverrides(const AZ::RPI::ModelAsset& modelAsset, const char* tsvPath,
        AZ::Render::CustomMaterialMap& outMap, std::string& error)
    {
        using namespace AZ;
        std::FILE* file = nullptr;
        if (fopen_s(&file, tsvPath, "rb") != 0 || file == nullptr)
        {
            error = std::string("cannot open material map file: ") + tsvPath;
            return false;
        }
        char lineBuffer[1024];
        uint32_t entries = 0;
        while (std::fgets(lineBuffer, sizeof(lineBuffer), file) != nullptr)
        {
            std::string line(lineBuffer);
            while (!line.empty() && (line.back() == '\n' || line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            {
                line.pop_back();
            }
            size_t start = 0;
            while (start < line.size() && (line[start] == ' ' || line[start] == '\t'))
            {
                ++start;
            }
            line.erase(0, start);
            if (line.empty() || line[0] == '#')
            {
                continue;
            }
            size_t sep = line.find('\t');
            if (sep == std::string::npos)
            {
                sep = line.find('=');
            }
            if (sep == std::string::npos || sep == 0 || sep + 1 >= line.size())
            {
                std::fclose(file);
                error = "malformed material map line: " + line;
                return false;
            }
            const std::string slotName = line.substr(0, sep);
            std::string productPath = line.substr(sep + 1);
            while (!productPath.empty() && (productPath.front() == ' ' || productPath.front() == '\t'))
            {
                productPath.erase(0, 1);
            }
            if (productPath.size() >= kMaxAssetPathBytes)
            {
                std::fclose(file);
                error = "material map product path too long for slot " + slotName;
                return false;
            }
            uint32_t matchedStableId = 0;
            bool slotFound = false;
            const std::string sanitizedRequested = SanitizeSlotName(slotName.c_str());
            for (const auto& [stableId, slot] : modelAsset.GetMaterialSlots())
            {
                const char* display = slot.m_displayName.GetCStr();
                if (slotName == display || sanitizedRequested == SanitizeSlotName(display))
                {
                    matchedStableId = stableId;
                    slotFound = true;
                    break;
                }
            }
            if (!slotFound)
            {
                std::fclose(file);
                error = "material map slot not found in model: " + slotName;
                return false;
            }
            Data::Asset<RPI::MaterialAsset> materialAsset = RPI::AssetUtils::LoadAssetByProductPath<RPI::MaterialAsset>(
                productPath.c_str(), RPI::AssetUtils::TraceLevel::Error);
            Data::Instance<RPI::Material> material =
                materialAsset.IsReady() ? RPI::Material::FindOrCreate(materialAsset) : nullptr;
            if (material == nullptr)
            {
                std::fclose(file);
                error = "material map product not loaded: " + productPath + " (slot " + slotName + ")";
                return false;
            }
            outMap[Render::CustomMaterialId(Render::DefaultCustomMaterialLodIndex, matchedStableId)] =
                Render::CustomMaterialInfo{ material, {} };
            ++entries;
        }
        std::fclose(file);
        if (entries == 0)
        {
            error = "material map file has no entries";
            return false;
        }
        return true;
    }

    // Atom has one number of samples for the whole application.
    void ApplyMultisampling(const Instance& instance)
    {
        uint32_t samples = 1;
        for (const Viewport* viewport = instance.viewports; viewport != nullptr; viewport = viewport->next)
        {
            samples = AZStd::max(samples, viewport->msaaSamples);
        }
        auto* rpi = AZ::RPI::RPISystemInterface::Get();
        AZ::RHI::MultisampleState state = rpi->GetApplicationMultisampleState();
        if (state.m_samples != samples)
        {
            state.m_samples = static_cast<uint16_t>(samples);
            rpi->SetApplicationMultisampleState(state);
        }
    }

    // Switches the passes on that the settings and the scene need.
    void ApplyPassSettings(const Viewport& viewport, const SceneHost* host)
    {
        // RenderPipeline::SetActiveAAMethod allows one method at a time; Godot can combine them.
        const auto setEnabled = [&viewport](const char* passName, bool enabled)
        {
            const auto filter = AZ::RPI::PassFilter::CreateWithPassName(AZ::Name(passName), viewport.pipeline.get());
            // TaaPass is the name of a parent and of its child.
            AZ::RPI::PassSystemInterface::Get()->ForEachPass(filter, [enabled](AZ::RPI::Pass* pass)
            {
                if (pass->IsEnabled() != enabled)
                {
                    pass->SetEnabled(enabled);
                }
                return AZ::RPI::PassFilterExecutionFlow::ContinueVisitingPasses;
            });
        };
        const bool taa = (viewport.antialiasing & SPEED_ATOM_AA_TAA) != 0;
        setEnabled("TaaPass", taa);
        setEnabled("ContrastAdaptiveSharpeningPass", taa);
        setEnabled("SMAA1xApplyLinearHDRColorPass", (viewport.antialiasing & SPEED_ATOM_AA_SMAA) != 0);
        for (const char* passName : { "HostAlphaOpaquePass", "HostAlphaSavePass", "HostAlphaApplyPass" })
        {
            setEnabled(passName, viewport.transparent);
        }
        // Without multisampling no pixel shows more than one surface.
        const bool hasEdges = AZ::RPI::RPISystemInterface::Get()->GetApplicationMultisampleState().m_samples > 1;
        setEnabled("MultisampleEdgeStencilPass", hasEdges);
        // Reflection probes only replace the reflections, and only in a part of the image. Without them one pass can do both.
        const bool hasProbes = host == nullptr || host->HasProbes();
        for (const char* passName : { "DiffuseGlobalFullscreenEdgesPass", "ReflectionGlobalFullscreenEdgesPass" })
        {
            setEnabled(passName, hasEdges && hasProbes);
        }
        for (const char* passName : { "GlobalFullscreenEdgesPass", "DiffuseGlobalFullscreenEdgesOnlyPass" })
        {
            setEnabled(passName, hasEdges && !hasProbes);
        }
        for (const char* passName : { "HostScreenPass", "HostScreenMipsPass" })
        {
            setEnabled(passName, host != nullptr && host->ReadsScreen());
        }
        // Nothing uses the images of the following passes in these situations. Every pass also takes time on the CPU, for each view.
        setEnabled("MotionVectorPass", taa);
        setEnabled("DownsampleSinglePassLuminance", host == nullptr || host->UsesAutoExposure());
        for (const char* passName : { "ReflectionProbeRenderOuterPass", "ReflectionProbeRenderInnerPass" })
        {
            setEnabled(passName, host == nullptr || host->HasProbes());
        }
        // A host has its own motion blur, user interface and debug drawing, or none.
        for (const char* passName : { "VelocityTileMaxHor", "VelocityTileMaxVer", "VelocityTileFilter", "AuxGeomPass", "2DPass", "ImGuiPass",
                 "RayTracingAccelerationStructurePass" })
        {
            setEnabled(passName, false);
        }
        // Without materials for them these passes only clear, resolve and copy images of the full size, which their fallback
        // connections skip.
        setEnabled("ForwardSubsurface", host != nullptr && host->HasEnhancedMaterials());
        for (const char* passName : { "MSAAResolveScatterDistancePass", "SubsurfaceScatteringPass" })
        {
            setEnabled(passName, host != nullptr && host->HasSubsurfaceMaterials());
        }
    }

    // Sets the current viewport's camera/projection from the v2 camera description (Z-up RH world, +Y forward camera
    // matrix, reverse-Z RH projection). Near/far are used when valid (>0 and far>near), otherwise derived from the
    // loaded scene radius.
    bool ApplyCamera(LoadedState& loaded, World& world, const SpeedAtomProbeCamera& camera, const Projection& projection, uint32_t width, uint32_t height)
    {
        using namespace AZ;
        if (world.view == nullptr)
        {
            return false;
        }
        const Vector3 forward = Vector3(camera.forward[0], camera.forward[1], camera.forward[2]).GetNormalized();
        const Vector3 upHint(camera.up[0], camera.up[1], camera.up[2]);
        const Vector3 right = forward.Cross(upHint).GetNormalized();
        if (right.IsZero())
        {
            return false;
        }
        const Vector3 up = right.Cross(forward).GetNormalized();
        const Vector3 position(camera.position[0], camera.position[1], camera.position[2]);
        world.view->SetCameraTransform(Matrix3x4::CreateFromColumns(right, forward, up, position));

        float nearPlane = camera.near_z;
        float farPlane = camera.far_z;
        if (!(nearPlane > 0.0f && farPlane > nearPlane))
        {
            const float radius = AZStd::max(loaded.sceneRadius, 0.001f);
            nearPlane = AZStd::max(0.01f, radius * 0.0005f);
            farPlane = radius * 60.0f;
        }
        const float aspect = static_cast<float>(width) / static_cast<float>(height);
        Matrix4x4 viewToClip;
        const float* sides = projection.sides;
        const bool isSpecial = projection.IsSpecial();
        if (projection.isOrthogonal)
        {
            MakeOrthographicMatrixRH(viewToClip, sides[0], sides[1], sides[2], sides[3], nearPlane, farPlane, true /*reverseDepth*/);
        }
        else if (isSpecial)
        {
            MakeFrustumMatrixRH(viewToClip, sides[0] * nearPlane, sides[1] * nearPlane, sides[2] * nearPlane, sides[3] * nearPlane,
                nearPlane, farPlane, true /*reverseDepth*/);
        }
        else
        {
            MakePerspectiveFovMatrixRH(viewToClip, DegToRad(camera.fov_y_deg), aspect, nearPlane, farPlane, true /*reverseDepth*/);
        }
        world.view->SetViewToClipMatrix(viewToClip);
        if (world.hostReady)
        {
            world.view->SetMaxLodError(world.host.GetLodThreshold());
        }

        if (loaded.hasLight || world.hostReady)
        {
            Camera::Configuration shadowCamera;
            shadowCamera.m_fovRadians = DegToRad(camera.fov_y_deg);
            shadowCamera.m_nearClipDistance = nearPlane;
            shadowCamera.m_farClipDistance = farPlane;
            shadowCamera.m_frustumHeight = 2.0f * farPlane * std::tan(shadowCamera.m_fovRadians * 0.5f);
            shadowCamera.m_frustumWidth = shadowCamera.m_frustumHeight * aspect;
            if (isSpecial)
            {
                // Shadows only know views with the camera in the middle, so this is the smallest one around the view.
                const float halfWidth = AZStd::max(std::abs(sides[0]), std::abs(sides[1]));
                const float halfHeight = AZStd::max(std::abs(sides[2]), std::abs(sides[3]));
                const float distance = projection.isOrthogonal ? 1.0f : farPlane;
                shadowCamera.m_fovRadians = projection.isOrthogonal ? 0.0f : 2.0f * std::atan(halfHeight);
                shadowCamera.m_frustumWidth = 2.0f * halfWidth * distance;
                shadowCamera.m_frustumHeight = 2.0f * halfHeight * distance;
            }
            if (loaded.hasLight)
            {
                loaded.lightFp->SetCameraConfiguration(loaded.lightHandle, shadowCamera);
                loaded.lightFp->SetCameraTransform(loaded.lightHandle, world.view->GetCameraTransform());
            }
            if (world.hostReady)
            {
                world.host.SetShadowCamera(shadowCamera, world.view->GetCameraTransform());
            }
        }
        return true;
    }

    AZ::Data::Asset<AZ::RPI::StreamingImageAsset> LoadLightingImage(const char* path, std::string& error)
    {
        auto asset = AZ::RPI::AssetUtils::LoadAssetByProductPath<AZ::RPI::StreamingImageAsset>(
            path, AZ::RPI::AssetUtils::TraceLevel::Error);
        if (!asset.IsReady())
        {
            error = std::string("lighting image not found or not loadable: ") + path;
        }
        return asset;
    }

    // Groups the vertices of one mesh into separate objects: occupied grid cells that touch form one cluster.
    std::vector<AZ::Aabb> ClusterVertices(AZStd::span<const AZ::PackedVector3f> positions)
    {
        using Cell = std::tuple<int, int, int>;
        std::map<Cell, AZ::Aabb> cells;
        for (const AZ::PackedVector3f& packed : positions)
        {
            const AZ::Vector3 p(packed.GetX(), packed.GetY(), packed.GetZ());
            const Cell key{ static_cast<int>(std::floor(p.GetX() / kLampClusterCell)),
                static_cast<int>(std::floor(p.GetY() / kLampClusterCell)),
                static_cast<int>(std::floor(p.GetZ() / kLampClusterCell)) };
            auto [it, inserted] = cells.try_emplace(key, AZ::Aabb::CreateNull());
            it->second.AddPoint(p);
        }

        std::vector<AZ::Aabb> clusters;
        std::vector<Cell> open;
        while (!cells.empty())
        {
            AZ::Aabb bounds = cells.begin()->second;
            open.push_back(cells.begin()->first);
            cells.erase(cells.begin());
            while (!open.empty())
            {
                const auto [cx, cy, cz] = open.back();
                open.pop_back();
                for (int dx = -1; dx <= 1; ++dx)
                {
                    for (int dy = -1; dy <= 1; ++dy)
                    {
                        for (int dz = -1; dz <= 1; ++dz)
                        {
                            const auto found = cells.find(Cell{ cx + dx, cy + dy, cz + dz });
                            if (found != cells.end())
                            {
                                bounds.AddAabb(found->second);
                                open.push_back(found->first);
                                cells.erase(found);
                            }
                        }
                    }
                }
            }
            clusters.push_back(bounds);
        }
        return clusters;
    }

    // Places one point light at every lamp found in the loaded models. Models without lamp slots get none.
    bool AddLampLights(LoadedState& loaded, std::string& error)
    {
        using namespace AZ;
        loaded.pointLightFp = loaded.world->scene->GetFeatureProcessor<Render::PointLightFeatureProcessorInterface>();
        if (loaded.pointLightFp == nullptr)
        {
            error = "PointLightFeatureProcessor not available";
            return false;
        }
        size_t shadowed = 0;
        size_t found = 0;
        for (const LoadedState::Mesh& mesh : loaded.meshes)
        {
            const auto lods = mesh.modelAsset->GetLodAssets();
            if (lods.empty() || !lods[0])
            {
                continue;
            }
            for (const LampSlot& lamp : kLampSlots)
            {
                for (const RPI::ModelLodAsset::Mesh& part : lods[0]->GetMeshes())
                {
                    const RPI::ModelMaterialSlot& slot = mesh.modelAsset->FindMaterialSlot(part.GetMaterialSlotId());
                    if (SanitizeSlotName(slot.m_displayName.GetCStr()) != lamp.slot)
                    {
                        continue;
                    }
                    for (const Aabb& bounds : ClusterVertices(part.GetSemanticBufferTyped<PackedVector3f>(Name("POSITION"))))
                    {
                        ++found;
                        if (loaded.lampLights.size() >= kMaxLampLights)
                        {
                            continue;
                        }
                        Vector3 position = bounds.GetCenter();
                        if (lamp.belowGeometry)
                        {
                            position.SetZ(bounds.GetMin().GetZ() - kLampBelowOffset);
                        }
                        auto handle = loaded.pointLightFp->AcquireLight();
                        if (!handle.IsValid())
                        {
                            error = "point light AcquireLight failed";
                            return false;
                        }
                        loaded.lampLights.push_back(handle);
                        loaded.pointLightFp->SetPosition(handle, position);
                        loaded.pointLightFp->SetRgbIntensity(handle,
                            Render::PhotometricColor<Render::PhotometricUnit::Candela>(Color(
                                kLampColor[0] * lamp.candela, kLampColor[1] * lamp.candela, kLampColor[2] * lamp.candela, 1.0f)));
                        loaded.pointLightFp->SetAttenuationRadius(handle, kLampAttenuationRadius);
                        loaded.pointLightFp->SetBulbRadius(handle, kLampBulbRadius);
                        if (lamp.shadows && shadowed < kMaxShadowedLampLights)
                        {
                            ++shadowed;
                            loaded.pointLightFp->SetShadowsEnabled(handle, true);
                            loaded.pointLightFp->SetShadowmapMaxResolution(handle, Render::ShadowmapSize::Size512);
                            loaded.pointLightFp->SetShadowFilterMethod(handle, Render::ShadowFilterMethod::Pcf);
                            loaded.pointLightFp->SetFilteringSampleCount(handle, 16);
                            loaded.pointLightFp->SetUseCachedShadows(handle, true);
                        }
                        std::printf("SPEED_ATOM_LAMP slot=%s position=%.2f,%.2f,%.2f size=%.2f,%.2f,%.2f\n", lamp.slot,
                            static_cast<float>(position.GetX()), static_cast<float>(position.GetY()), static_cast<float>(position.GetZ()),
                            static_cast<float>(bounds.GetXExtent()), static_cast<float>(bounds.GetYExtent()), static_cast<float>(bounds.GetZExtent()));
                    }
                }
            }
        }
        std::printf("SPEED_ATOM_LAMPS found=%zu lights=%zu shadowed=%zu\n", found, loaded.lampLights.size(), shadowed);
        return true;
    }

    // Renders the lookup texture that all image based reflections are multiplied with. O3DE does this in its
    // Bootstrap gem, which is not used here; without it every reflection of the environment is black.
    bool AddBrdfTexture(LoadedState& loaded, std::string& error)
    {
        using namespace AZ;
        const auto passTemplate = RPI::PassSystemInterface::Get()->GetPassTemplate(Name("BRDFTextureTemplate"));
        if (passTemplate == nullptr || passTemplate->m_imageAttachments.empty())
        {
            error = "BRDFTextureTemplate pass template not available";
            return false;
        }
        const auto asset = RPI::AssetUtils::LoadAssetById<RPI::AttachmentImageAsset>(
            passTemplate->m_imageAttachments[0].m_assetRef.m_assetId, RPI::AssetUtils::TraceLevel::Error);
        loaded.brdfTexture = asset.IsReady() ? RPI::AttachmentImage::FindOrCreate(asset) : nullptr;

        RPI::RenderPipelineDescriptor desc;
        desc.m_name = "SpeedAtomBrdfTexture";
        desc.m_mainViewTagName = "MainCamera";
        desc.m_rootPassTemplate = "BRDFTexturePipeline";
        desc.m_executeOnce = true;
        const RPI::RenderPipelinePtr pipeline = RPI::RenderPipeline::CreateRenderPipeline(desc);
        if (loaded.brdfTexture == nullptr || pipeline == nullptr)
        {
            error = "cannot create the BRDF texture";
            return false;
        }
        loaded.world->scene->AddRenderPipeline(pipeline);
        return true;
    }

    // Image based ambient light, sky, ambient occlusion and the lamps. The sun is created by BuildScene.
    bool AddEnvironment(LoadedState& loaded, World& world, bool hostScene, std::string& error)
    {
        using namespace AZ;
        auto* iblFp = world.scene->GetFeatureProcessor<Render::ImageBasedLightFeatureProcessorInterface>();
        auto* skyFp = world.scene->GetFeatureProcessor<Render::SkyBoxFeatureProcessorInterface>();
        auto* postFp = world.scene->GetFeatureProcessor<Render::PostProcessFeatureProcessorInterface>();
        if (iblFp == nullptr || skyFp == nullptr || postFp == nullptr)
        {
            error = "image based light, sky box or post process feature processor not available";
            return false;
        }

        // The settings are looked up by entity id; this scene has no entities, so any valid id works.
        Render::PostProcessSettingsInterface* post = postFp->GetOrCreateSettingsInterface(EntityId(1));
        if (post == nullptr)
        {
            error = "post process settings not available";
            return false;
        }
        Render::AoSettingsInterface* ao = post->GetOrCreateAoSettingsInterface();
        ao->SetEnabled(true);
        post->OnConfigChanged();

        if (hostScene)
        {
            return true; // the host supplies the lights and the sky
        }

        const auto diffuse = LoadLightingImage(kIblDiffusePath, error);
        const auto specular = LoadLightingImage(kIblSpecularPath, error);
        const auto sky = LoadLightingImage(kSkyboxPath, error);
        if (!error.empty())
        {
            return false;
        }
        iblFp->SetDiffuseImage(diffuse);
        iblFp->SetSpecularImage(specular);
        iblFp->SetExposure(kIblExposureStops);

        const Data::Instance<RPI::Image> skyImage = RPI::StreamingImage::FindOrCreate(sky);
        if (skyImage == nullptr)
        {
            error = std::string("cannot create sky box image: ") + kSkyboxPath;
            return false;
        }
        skyFp->SetSkyboxMode(Render::SkyBoxMode::Cubemap);
        skyFp->SetCubemap(skyImage);
        skyFp->SetCubemapExposure(kSkyboxExposureStops);
        skyFp->Enable(true);

        return AddLampLights(loaded, error);
    }

    // Returns null with the reason in error.
    AZStd::unique_ptr<World> CreateWorld(uint32_t index, std::string& error)
    {
        using namespace AZ;
        auto world = AZStd::make_unique<World>();
        RPI::SceneDescriptor description;
        description.m_nameId = Name(AZStd::string::format("SpeedAtomWorld%u", index));
        world->scene = RPI::Scene::CreateScene(description);
        if (world->scene == nullptr)
        {
            error = "Scene::CreateScene failed";
            return nullptr;
        }
        for (const char* name : kRequiredFeatureProcessors)
        {
            if (world->scene->EnableFeatureProcessor(RPI::FeatureProcessorId{ name }) == nullptr)
            {
                error = std::string("feature processor not available: ") + name;
                return nullptr;
            }
        }
        world->scene->Activate();
        world->sceneActivated = true;
        RPI::RPISystemInterface::Get()->RegisterScene(world->scene);
        world->sceneRegistered = true;
        return world;
    }

    // Prepares a world for the host.
    bool FillWorld(LoadedState& loaded, World& world, bool hostScene, std::string& error)
    {
        if (!AddEnvironment(loaded, world, hostScene, error))
        {
            return false;
        }
        if (loaded.assets == nullptr)
        {
            loaded.assets = SceneHost::CreateAssets(error);
            if (loaded.assets == nullptr)
            {
                return false;
            }
        }
        world.hostReady = true; // also when it fails halfway, for the destructor
        return world.host.Init(*world.scene, loaded.assets, error);
    }

    // Diagnostics, enabled with the environment variable SPEED_ATOM_PROFILE: prints the CPU time per stage and the
    // GPU time per pass, averaged over kProfileFrames.
    constexpr uint32_t kProfileFrames = 100;

    struct Profile
    {
        bool enabled = std::getenv("SPEED_ATOM_PROFILE") != nullptr;
        uint32_t frames = 0;
        uint32_t total = 0;
        double materials = 0.0, tick = 0.0, systemTick = 0.0;
        std::map<std::string, double> passes;
    };
    Profile g_profile;

    AtomGpuTimeline g_timeline;

    double NowMs()
    {
        LARGE_INTEGER counter, frequency;
        QueryPerformanceCounter(&counter);
        QueryPerformanceFrequency(&frequency);
        return double(counter.QuadPart) * 1000.0 / double(frequency.QuadPart);
    }

    void ProfilePass(AZ::RPI::Pass& pass, const std::string& path)
    {
        if (!pass.IsEnabled())
        {
            return;
        }
        if (AZ::RPI::ParentPass* parent = pass.AsParent())
        {
            for (const auto& child : parent->GetChildren())
            {
                ProfilePass(*child, path.empty() ? std::string(child->GetName().GetCStr()) : path + "/" + child->GetName().GetCStr());
            }
            return;
        }
        pass.SetTimestampQueryEnabled(true);
        g_profile.passes[path] += double(pass.GetLatestTimestampResult().GetDurationInNanoseconds()) / 1e6;
    }

    struct PassTime
    {
        uint64_t begin = 0, end = 0;
        std::string path;
    };

    void CollectPassTimes(AZ::RPI::Pass& pass, const std::string& path, std::vector<PassTime>& times)
    {
        if (AZ::RPI::ParentPass* parent = pass.AsParent())
        {
            for (const auto& child : parent->GetChildren())
            {
                CollectPassTimes(*child, path.empty() ? std::string(child->GetName().GetCStr()) : path + "/" + child->GetName().GetCStr(), times);
            }
            return;
        }
        if (!pass.IsEnabled())
        {
            return;
        }
        pass.SetTimestampQueryEnabled(true);
        const AZ::RPI::TimestampResult result = pass.GetLatestTimestampResult();
        if (result.GetDurationInTicks() > 0)
        {
            times.push_back({ result.GetTimestampBeginInTicks(), result.GetTimestampBeginInTicks() + result.GetDurationInTicks(), path });
        }
    }

    // Prints the average time that the GPU spends between the passes: barriers, clears and starting command lists.
    void ProfileGaps(AZ::RPI::RenderPipeline& pipeline, ID3D12CommandQueue* queue)
    {
        static std::map<std::string, double> gaps; // before a pass
        static uint32_t frames = 0;
        std::vector<PassTime> times;
        CollectPassTimes(*pipeline.GetRootPass(), "", times);
        uint64_t frequency = 0;
        if (times.empty() || FAILED(queue->GetTimestampFrequency(&frequency)) || frequency == 0)
        {
            return;
        }
        std::sort(times.begin(), times.end(), [](const PassTime& a, const PassTime& b) { return a.begin < b.begin; });
        const double toMs = 1000.0 / double(frequency);
        uint64_t last = times.front().begin;
        for (const PassTime& time : times)
        {
            gaps[time.path] += time.begin > last ? double(time.begin - last) * toMs : 0.0;
            last = AZStd::max(last, time.end);
        }
        gaps["(whole frame)"] += double(last - times.front().begin) * toMs;
        if (++frames < kProfileFrames)
        {
            return;
        }
        std::vector<std::pair<double, std::string>> sorted;
        for (const auto& [name, ms] : gaps)
        {
            sorted.emplace_back(ms / frames, name);
        }
        std::sort(sorted.rbegin(), sorted.rend());
        std::printf("TIMELINE gaps");
        for (size_t i = 0; i < sorted.size() && i < 32; ++i)
        {
            std::printf(" %s=%.3f", sorted[i].second.c_str(), sorted[i].first);
        }
        std::printf(" passes=%zu\n", times.size());
        std::printf("TIMELINE atom_passes begin=%.3f end=%.3f first=%s last=%s\n", AtomGpuTimeline::to_cpu_ms(queue, times.front().begin),
            AtomGpuTimeline::to_cpu_ms(queue, last), times.front().path.c_str(), times.back().path.c_str());
        // The passes of the last frame, in the order in which they started.
        const double firstMs = AtomGpuTimeline::to_cpu_ms(queue, times.front().begin);
        for (const PassTime& time : times)
        {
            std::printf("SCHEDULE %s begin=%.3f end=%.3f\n", time.path.c_str(), firstMs + double(time.begin - times.front().begin) * toMs,
                firstMs + double(time.end - times.front().begin) * toMs);
        }
        gaps.clear();
        frames = 0;
    }
    void ProfileFrame(AZ::RPI::RenderPipeline& pipeline)
    {
        ProfilePass(*pipeline.GetRootPass(), "");
        ++g_profile.total;
        if (++g_profile.frames < kProfileFrames)
        {
            return;
        }
        const double n = g_profile.frames;
        double gpu = 0.0;
        std::vector<std::pair<double, std::string>> sorted;
        for (const auto& [name, ms] : g_profile.passes)
        {
            gpu += ms / n;
            sorted.emplace_back(ms / n, name);
        }
        std::sort(sorted.rbegin(), sorted.rend());
        std::printf("SPEED_ATOM_PROFILE frame=%u cpu_materials=%.2f cpu_tick=%.2f cpu_system=%.2f gpu_passes=%.2f", g_profile.total,
            g_profile.materials / n, g_profile.tick / n, g_profile.systemTick / n, gpu);
        for (size_t i = 0; i < sorted.size() && i < 32; ++i)
        {
            std::printf(" %s=%.2f", sorted[i].second.c_str(), sorted[i].first);
        }
        std::printf("\n");
        std::fflush(stdout);
        const uint32_t total = g_profile.total;
        g_profile = Profile();
        g_profile.total = total;
    }

    void CloseViewportHandles(Viewport* viewport)
    {
        for (uint32_t i = 0; i < SPEED_ATOM_PROBE_MAX_SLOTS; ++i)
        {
            if (viewport->slotHandles[i] != nullptr)
            {
                CloseHandle(viewport->slotHandles[i]);
                viewport->slotHandles[i] = nullptr;
            }
            if (viewport->depthHandles[i] != nullptr)
            {
                CloseHandle(viewport->depthHandles[i]);
                viewport->depthHandles[i] = nullptr;
            }
        }
        for (HANDLE* handle : { &viewport->lightInputHandles[0], &viewport->lightInputHandles[1], &viewport->lightHandle, &viewport->lightWrittenHandle })
        {
            if (*handle != nullptr)
            {
                CloseHandle(*handle);
                *handle = nullptr;
            }
        }
        for (HostEffect& effect : viewport->effects)
        {
            for (HANDLE& handle : effect.handles)
            {
                if (handle != nullptr)
                {
                    CloseHandle(handle);
                    handle = nullptr;
                }
            }
        }
        if (viewport->readyHandle != nullptr)
        {
            CloseHandle(viewport->readyHandle);
            viewport->readyHandle = nullptr;
        }
        if (viewport->recycleHandle != nullptr)
        {
            CloseHandle(viewport->recycleHandle);
            viewport->recycleHandle = nullptr;
        }
    }

    // Creates an image that another D3D12 device can open. Returns a description of the problem, or null.
    const char* CreateSharedImage(LoadedState& loaded, const char* name, uint32_t width, uint32_t height, AZ::RHI::Format format,
        AZ::Data::Asset<AZ::RPI::AttachmentImageAsset>& outAsset, AZ::Data::Instance<AZ::RPI::AttachmentImage>& outImage, HANDLE& outHandle)
    {
        using namespace AZ;
        RHI::ImageDescriptor imageDesc =
            RHI::ImageDescriptor::Create2D(RHI::ImageBindFlags::Color | RHI::ImageBindFlags::ShaderRead, width, height, format);
        imageDesc.m_isShareable = true;

        RPI::AttachmentImageAssetCreator creator;
        creator.Begin(Data::AssetId(Uuid::CreateName(name)));
        creator.SetImageDescriptor(imageDesc);
        creator.SetName(Name(name), false);
        Data::Asset<RPI::AttachmentImageAsset> asset;
        if (!creator.End(asset) || !asset.GetId().IsValid())
        {
            return "shareable AttachmentImageAsset creation failed";
        }
        Data::Instance<RPI::AttachmentImage> image = RPI::AttachmentImage::FindOrCreate(asset);
        RHI::Image* rhiImage = image != nullptr ? image->GetRHIImage() : nullptr;
        if (rhiImage == nullptr)
        {
            return "AttachmentImage has no RHI image";
        }
        auto* dx12Image = static_cast<DX12::Image*>(rhiImage->GetDeviceImage(0).get());
        ID3D12Resource* nativeResource = dx12Image != nullptr ? dx12Image->GetMemoryView().GetMemory() : nullptr;
        if (nativeResource == nullptr)
        {
            return "shareable image has no native resource";
        }
        const D3D12_RESOURCE_DESC desc = nativeResource->GetDesc();
        const D3D12_RESOURCE_FLAGS requiredFlags =
            D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
        const bool descOk = (desc.Flags & requiredFlags) == requiredFlags &&
            (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER) == 0 && desc.Width == width && desc.Height == height &&
            desc.MipLevels == 1 && desc.DepthOrArraySize == 1 && desc.SampleDesc.Count == 1;
        if (!descOk)
        {
            return "shareable resource description verification failed";
        }
        HANDLE handle = nullptr;
        if (loaded.dx12Device->CreateSharedHandle(nativeResource, handle) != RHI::ResultCode::Success || handle == nullptr)
        {
            return "CreateSharedHandle(image) failed";
        }
        outAsset = asset;
        outImage = image;
        outHandle = handle;
        return nullptr;
    }

    // The attachment of the pipeline that holds the image it draws into.
    AZ::RPI::PassAttachment* FindOutput(const Viewport& viewport)
    {
        for (const AZ::RPI::PassAttachmentBinding& binding : viewport.pipeline->GetRootPass()->GetAttachmentBindings())
        {
            AZ::RPI::PassAttachment* attachment = binding.GetAttachment().get();
            for (uint32_t i = 0; attachment != nullptr && i < viewport.slotCount; ++i)
            {
                if (attachment->m_importedResource == viewport.images[i])
                {
                    return attachment;
                }
            }
        }
        return nullptr;
    }

    // One pipeline draws all images in turn. With a pipeline per image, Atom would update the shadows of lamps for one of
    // them only, and everything that looks back at the previous frame would see an older one.
    bool SetOutputImage(const Viewport& viewport, uint32_t slot)
    {
        AZ::RPI::PassAttachment* output = FindOutput(viewport);
        if (output != nullptr)
        {
            output->m_importedResource = viewport.images[slot];
        }
        return output != nullptr;
    }

    bool HasOutputImage(const Viewport& viewport, uint32_t slot)
    {
        const AZ::RPI::PassAttachment* output = FindOutput(viewport);
        return output != nullptr && output->m_importedResource == viewport.images[slot];
    }

    AZ::RPI::PassAttachment* FindDepthOutput(const Viewport& viewport, AZ::RPI::Pass*& outPass)
    {
        const auto filter = AZ::RPI::PassFilter::CreateWithPassName(AZ::Name("DepthExportPass"), viewport.pipeline.get());
        outPass = AZ::RPI::PassSystemInterface::Get()->FindFirstPass(filter);
        return outPass != nullptr && outPass->GetOutputCount() > 0 ? outPass->GetOutputBinding(0).GetAttachment().get() : nullptr;
    }

    void SetDepthOutput(const Viewport& viewport, uint32_t slot)
    {
        AZ::RPI::Pass* pass = nullptr;
        AZ::RPI::PassAttachment* output = viewport.sharesDepth ? FindDepthOutput(viewport, pass) : nullptr;
        if (output != nullptr)
        {
            output->m_importedResource = viewport.depthImages[slot];
            output->m_descriptor.m_image = viewport.depthImages[slot]->GetRHIImage()->GetDescriptor();
            pass->SetEnabled(true);
        }
    }

    bool HasDepthOutput(const Viewport& viewport, uint32_t slot)
    {
        AZ::RPI::Pass* pass = nullptr;
        const AZ::RPI::PassAttachment* output = viewport.sharesDepth ? FindDepthOutput(viewport, pass) : nullptr;
        return !viewport.sharesDepth || (output != nullptr && output->m_importedResource == viewport.depthImages[slot]);
    }

    AZ::RPI::Pass* FindLightInputsPass(const Viewport& viewport)
    {
        const auto filter = AZ::RPI::PassFilter::CreateWithPassName(AZ::Name("HostLightInputsPass"), viewport.pipeline.get());
        AZ::RPI::Pass* pass = AZ::RPI::PassSystemInterface::Get()->FindFirstPass(filter);
        return pass != nullptr && pass->GetOutputCount() == 2 && pass->GetOutputBinding(0).GetAttachment() && pass->GetOutputBinding(1).GetAttachment() ? pass : nullptr;
    }

    void SetHostLight(const Viewport& viewport)
    {
        if (viewport.light == nullptr)
        {
            return;
        }
        if (AZ::RPI::Pass* pass = FindLightInputsPass(viewport))
        {
            for (uint32_t i = 0; i < 2; ++i)
            {
                AZ::RPI::PassAttachment* output = pass->GetOutputBinding(i).GetAttachment().get();
                output->m_importedResource = viewport.lightInputs[i];
                output->m_descriptor.m_image = viewport.lightInputs[i]->GetRHIImage()->GetDescriptor();
            }
            if (pass->IsEnabled() != viewport.drawsLightInputs)
            {
                pass->SetEnabled(viewport.drawsLightInputs);
            }
        }
        for (const char* name : { "DiffuseGlobalFullscreenPass", "DiffuseGlobalFullscreenEdgesPass", "ReflectionGlobalFullscreenPass",
                 "ReflectionGlobalFullscreenEdgesPass", "GlobalFullscreenEdgesPass", "DiffuseGlobalFullscreenEdgesOnlyPass", "TransparentPass", "Forward", "ForwardSubsurface" })
        {
            const auto filter = AZ::RPI::PassFilter::CreateWithPassName(AZ::Name(name), viewport.pipeline.get());
            // The parent of the transparent pass has the same name, and does not draw anything itself.
            AZ::RPI::RenderPass* pass = nullptr;
            AZ::RPI::PassSystemInterface::Get()->ForEachPass(filter, [&pass](AZ::RPI::Pass* found)
                {
                    pass = azrtti_cast<AZ::RPI::RenderPass*>(found);
                    return pass != nullptr ? AZ::RPI::PassFilterExecutionFlow::StopVisitingPasses : AZ::RPI::PassFilterExecutionFlow::ContinueVisitingPasses;
                });
            const auto srg = pass != nullptr ? pass->GetShaderResourceGroup() : nullptr;
            if (srg != nullptr)
            {
                // These only need the blurred light, so they don't have to wait until that of the last frame is done.
                const bool isBeforeWait = viewport.lightValue != 0 && AZStd::string_view(name).starts_with("Forward");
                const uint32_t slot = isBeforeWait ? 1 - viewport.blurredLightSlot : viewport.blurredLightSlot;
                const bool enabled = viewport.usesLight && (!isBeforeWait || viewport.usedLight);
                srg->SetImage(srg->FindShaderInputImageIndex(AZ::Name("m_hostLight")), viewport.light);
                srg->SetConstant(srg->FindShaderInputConstantIndex(AZ::Name("m_hostLightWorldToClip")), isBeforeWait ? viewport.olderWorldToClip : viewport.lastWorldToClip);
                srg->SetConstant(srg->FindShaderInputConstantIndex(AZ::Name("m_hostLightEnabled")), enabled ? 1u + slot : 0u);
            }
            if (pass != nullptr && AZStd::string_view(name) == "DiffuseGlobalFullscreenPass")
            {
                pass->SetWaitFence(viewport.lightValue != 0 ? viewport.lightWritten : nullptr);
            }
        }
        // While the light uses the compute queue, ambient occlusion there would wait for it, and the next passes for ambient occlusion.
        for (const char* name : { "DepthDownsample", "GtaoCompute", "SsaoCompute" })
        {
            const auto filter = AZ::RPI::PassFilter::CreateWithPassName(AZ::Name(name), viewport.pipeline.get());
            AZ::RPI::PassSystemInterface::Get()->ForEachPass(filter, [&viewport](AZ::RPI::Pass* found)
                {
                    if (auto* pass = azrtti_cast<AZ::RPI::ComputePass*>(found))
                    {
                        pass->SetUseAsyncCompute(viewport.lightValue == 0);
                    }
                    return AZ::RPI::PassFilterExecutionFlow::ContinueVisitingPasses;
                });
        }
    }

    bool HasLightInputs(const Viewport& viewport)
    {
        if (!viewport.drawsLightInputs || viewport.light == nullptr)
        {
            return true;
        }
        AZ::RPI::Pass* pass = FindLightInputsPass(viewport);
        return pass != nullptr && pass->GetOutputBinding(0).GetAttachment()->m_importedResource == viewport.lightInputs[0] &&
            pass->GetOutputBinding(1).GetAttachment()->m_importedResource == viewport.lightInputs[1];
    }

    // Both ends of a pause. Null for a pass that does not exist yet.
    void FindEffectPasses(const Viewport& viewport, uint32_t moment, HostEffectPass*& outExport, HostEffectPass*& outImport)
    {
        static const char* const names[SPEED_ATOM_EFFECT_COUNT][2] = { { "HostEffectExportBeforeTransparent", "HostEffectImportBeforeTransparent" },
            { "HostEffectExportAfterTransparent", "HostEffectImportAfterTransparent" } };
        const auto find = [&viewport](const char* name)
        {
            const auto filter = AZ::RPI::PassFilter::CreateWithPassName(AZ::Name(name), viewport.pipeline.get());
            return azrtti_cast<HostEffectPass*>(AZ::RPI::PassSystemInterface::Get()->FindFirstPass(filter));
        };
        outExport = find(names[moment][0]);
        outImport = find(names[moment][1]);
    }

    AZ::RPI::PassAttachment* GetEffectOutput(HostEffectPass& exportPass)
    {
        return exportPass.GetOutputCount() > 0 ? exportPass.GetOutputBinding(0).GetAttachment().get() : nullptr;
    }

    AZ::DX12::Fence& GetNativeFence(const AZ::RHI::Ptr<AZ::RHI::Fence>& fence)
    {
        return static_cast<AZ::DX12::FenceImpl*>(fence->GetDeviceFence(0).get())->Get();
    }

    // Prepares the pauses of the next frame. The fences get their values here, so this has to happen once per submitted frame.
    void SetHostEffects(Viewport& viewport, uint32_t moments)
    {
        for (uint32_t i = 0; i < SPEED_ATOM_EFFECT_COUNT; ++i)
        {
            HostEffect& effect = viewport.effects[i];
            effect.value = 0;
            if (effect.image == nullptr)
            {
                continue;
            }
            HostEffectPass* exportPass = nullptr;
            HostEffectPass* importPass = nullptr;
            FindEffectPasses(viewport, i, exportPass, importPass);
            if (exportPass == nullptr || importPass == nullptr)
            {
                continue;
            }
            AZ::RPI::PassAttachment* output = GetEffectOutput(*exportPass);
            const bool enabled = (moments & (1u << i)) != 0 && output != nullptr;
            if (enabled)
            {
                output->m_importedResource = effect.image;
                output->m_descriptor.m_image = effect.image->GetRHIImage()->GetDescriptor();
                effect.reached->Reset();
                effect.done->Reset();
                exportPass->m_signal = effect.reached.get();
                importPass->m_wait = effect.done.get();
            }
            for (HostEffectPass* pass : { exportPass, importPass })
            {
                pass->m_isInFrame = false;
                if (pass->IsEnabled() != enabled)
                {
                    pass->SetEnabled(enabled);
                }
            }
        }
    }

    // Whether the frame has the pauses that were asked for. Only then the host may wait for them.
    bool HasHostEffects(Viewport& viewport, uint32_t moments)
    {
        bool complete = true;
        for (uint32_t i = 0; i < SPEED_ATOM_EFFECT_COUNT; ++i)
        {
            HostEffect& effect = viewport.effects[i];
            if ((moments & (1u << i)) == 0 || effect.image == nullptr)
            {
                continue;
            }
            HostEffectPass* exportPass = nullptr;
            HostEffectPass* importPass = nullptr;
            FindEffectPasses(viewport, i, exportPass, importPass);
            const AZ::RPI::PassAttachment* output = exportPass != nullptr ? GetEffectOutput(*exportPass) : nullptr;
            if (output != nullptr && importPass != nullptr && output->m_importedResource == effect.image && exportPass->m_isInFrame && importPass->m_isInFrame)
            {
                effect.value = GetNativeFence(effect.done).GetPendingValue();
            }
            else
            {
                complete = false;
            }
        }
        return complete;
    }

    // Lets everything continue that waits for the host.
    void ReleaseHostEffects(Viewport& viewport)
    {
        for (HostEffect& effect : viewport.effects)
        {
            effect.value = 0;
            if (effect.done != nullptr)
            {
                effect.done->SignalOnCpu();
            }
        }
    }

    // An image that both sides write, with 3 layers for light.
    const char* CreateWritableImage(LoadedState& loaded, const char* name, uint32_t width, uint32_t height, uint16_t layers,
        AZ::Data::Instance<AZ::RPI::AttachmentImage>& outImage, HANDLE& outHandle)
    {
        using namespace AZ;
        RPI::CreateAttachmentImageRequest request;
        request.m_imageName = Name(name);
        request.m_imagePool = RPI::ImageSystemInterface::Get()->GetSystemAttachmentPool().get();
        constexpr RHI::ImageBindFlags usage = RHI::ImageBindFlags::Color | RHI::ImageBindFlags::ShaderReadWrite;
        request.m_imageDescriptor = layers > 1 ? RHI::ImageDescriptor::Create2DArray(usage, width, height, layers, RHI::Format::R16G16B16A16_FLOAT)
                                               : RHI::ImageDescriptor::Create2D(usage, width, height, RHI::Format::R16G16B16A16_FLOAT);
        request.m_imageDescriptor.m_isShareable = true;
        const Data::Instance<RPI::AttachmentImage> image = RPI::AttachmentImage::Create(request);
        auto* native = image != nullptr ? static_cast<DX12::Image*>(image->GetRHIImage()->GetDeviceImage(0).get())->GetMemoryView().GetMemory() : nullptr;
        HANDLE handle = nullptr;
        if (native == nullptr || loaded.dx12Device->CreateSharedHandle(native, handle) != RHI::ResultCode::Success || handle == nullptr)
        {
            return "cannot create a shared image that the host can write";
        }
        outImage = image;
        outHandle = handle;
        return nullptr;
    }

    const char* CreateSharedFence(LoadedState& loaded, AZ::RHI::Ptr<AZ::RHI::Fence>& outFence, HANDLE& outHandle)
    {
        using namespace AZ;
        outFence = aznew RHI::Fence;
        // An owner makes the fence shareable.
        if (outFence->Init(RHI::MultiDevice::AllDevices, RHI::FenceState::Reset, false, 0) != RHI::ResultCode::Success ||
            FAILED(loaded.d3dDevice->CreateSharedHandle(GetNativeFence(outFence).Get(), nullptr, GENERIC_ALL, nullptr, &outHandle)))
        {
            outHandle = nullptr;
            return "cannot create a fence that is shared with the host";
        }
        return nullptr;
    }

    const char* CreateHostEffect(LoadedState& loaded, Viewport& viewport, uint32_t moment)
    {
        using namespace AZ;
        HostEffect& effect = viewport.effects[moment];
        for (RHI::Ptr<RHI::Fence>* fence : { &effect.reached, &effect.done })
        {
            HANDLE& handle = effect.handles[fence == &effect.reached ? 1 : 2];
            const char* problem = handle == nullptr ? CreateSharedFence(loaded, *fence, handle) : nullptr;
            if (problem != nullptr)
            {
                return problem;
            }
        }
        // Last, because an image means that the rest exists.
        return effect.image != nullptr ? nullptr
                                       : CreateWritableImage(loaded, "SpeedHostEffect", viewport.width, viewport.height, 1, effect.image, effect.handles[0]);
    }

    // Releases the pipeline and assets of a viewport. Called before the viewport's memory is freed and while the
    // scene + DX12 device are still alive.
    void ReleaseViewportResources(Viewport* viewport, Instance* instance, bool waitForIdle)
    {
        if (viewport == nullptr)
        {
            return;
        }
        LoadedState* loaded = instance != nullptr ? instance->loaded : nullptr;
        ReleaseHostEffects(*viewport);
        if (viewport->lightWritten != nullptr)
        {
            viewport->lightWritten->SignalOnCpu();
        }
        if (waitForIdle && loaded != nullptr && loaded->rhiDevice != nullptr)
        {
            loaded->rhiDevice->WaitForIdle();
        }
        if (viewport->pipeline)
        {
            viewport->pipeline->RemoveFromRenderTick();
            if (viewport->world != nullptr)
            {
                viewport->world->scene->RemoveRenderPipeline(viewport->pipeline->GetId());
            }
            viewport->pipeline = nullptr;
        }
        viewport->view = nullptr;
        for (uint32_t i = 0; i < SPEED_ATOM_PROBE_MAX_SLOTS; ++i)
        {
            viewport->images[i] = nullptr;
            viewport->imageAssets[i] = {};
            viewport->depthImages[i] = nullptr;
            viewport->depthAssets[i] = {};
        }
        for (uint32_t i = 0; i < 2; ++i)
        {
            viewport->lightInputs[i] = nullptr;
            viewport->lightInputAssets[i] = {};
        }
        viewport->light = nullptr;
        viewport->lightWritten = nullptr;
        for (HostEffect& effect : viewport->effects)
        {
            effect.image = nullptr;
            effect.reached = nullptr;
            effect.done = nullptr;
        }
        viewport->readyFence.Shutdown();
        viewport->recycleFence.Shutdown();
        CloseViewportHandles(viewport);
    }

    void DestroyViewportInternal(Instance* instance, Viewport* viewport)
    {
        if (viewport == nullptr)
        {
            return;
        }
        if (instance != nullptr)
        {
            Viewport** link = &instance->viewports;
            while (*link != nullptr)
            {
                if (*link == viewport)
                {
                    *link = viewport->next;
                    break;
                }
                link = &(*link)->next;
            }
        }
        ReleaseViewportResources(viewport, instance, true);
        viewport->magic = 0;
        delete viewport;
    }

    SpeedAtomStatus FailViewportCreate(Viewport* viewport, Instance* instance, SpeedAtomStatus status, const char* message,
        char* err, uint32_t errCap)
    {
        SetErr(err, errCap, "%s", message);
        if (viewport != nullptr)
        {
            DestroyViewportInternal(instance, viewport);
        }
        return status;
    }

    // Stops the ComponentApplication and frees everything; leaves the Instance struct allocated for the caller.
    void TearDownInstance(Instance* instance)
    {
        if (instance == nullptr)
        {
            return;
        }
        while (instance->viewports != nullptr)
        {
            DestroyViewportInternal(instance, instance->viewports);
        }
        if (instance->loaded != nullptr)
        {
            LoadedState* loaded = instance->loaded;
            instance->loaded = nullptr;
            if (loaded->world != nullptr && loaded->meshes.size() > 0)
            {
                auto* meshFp = loaded->world->scene->GetFeatureProcessor<AZ::Render::MeshFeatureProcessorInterface>();
                if (meshFp != nullptr)
                {
                    for (LoadedState::Mesh& mesh : loaded->meshes)
                    {
                        if (mesh.hasHandle)
                        {
                            meshFp->ReleaseMesh(mesh.handle);
                            mesh.hasHandle = false;
                        }
                    }
                }
            }
            if (loaded->pointLightFp != nullptr)
            {
                for (auto& handle : loaded->lampLights)
                {
                    loaded->pointLightFp->ReleaseLight(handle);
                }
                loaded->lampLights.clear();
            }
            if (loaded->hasLight && loaded->lightFp != nullptr)
            {
                loaded->lightFp->ReleaseLight(loaded->lightHandle);
                loaded->hasLight = false;
            }
            loaded->meshes.clear();
            loaded->brdfTexture = nullptr;
            loaded->world = nullptr;
            for (auto& world : loaded->worlds)
            {
                world.reset();
            }
            loaded->assets = nullptr;
            delete loaded;
        }
        if (instance->app != nullptr)
        {
            if (instance->appStarted)
            {
                instance->app->Stop();
                instance->appStarted = false;
            }
            delete instance->app;
            instance->app = nullptr;
        }
        instance->magic = 0;
    }

    // Starts O3DE's base with the parts that Atom needs. Returns false with error text on failure.
    bool BootApplication(Instance* instance, std::string& error)
    {
        instance->app = new AtomApplication(instance->dataPath, instance->userPath);
        instance->appStarted = true; // Also stops an application that started halfway.
        if (!instance->app->Start())
        {
            error = "the base of Atom did not start";
            return false;
        }

        AZ::RPI::RPISystemInterface* rpi = AZ::RPI::RPISystemInterface::Get();
        if (rpi == nullptr)
        {
            error = "RPISystemInterface is null after Start (module load or system component activation failed)";
            return false;
        }
        for (int tick = 0; tick < kMaxInitTicks && !rpi->IsInitialized(); ++tick)
        {
            instance->app->Tick();
        }
        if (!rpi->IsInitialized())
        {
            error = "RPI system assets failed to initialize (missing asset catalog or core assets under project Cache)";
            return false;
        }
        return true;
    }

    // Creates scene, view, meshes, light and initial camera from the validated config. Requires a booted app.
    bool BuildScene(Instance* instance, std::string& error)
    {
        using namespace AZ;
        RPI::RPISystemInterface* rpi = RPI::RPISystemInterface::Get();
        auto* loaded = new (std::nothrow) LoadedState();
        if (loaded == nullptr)
        {
            error = "out of memory allocating loaded state";
            return false;
        }
        instance->loaded = loaded;

        RHI::Device* rhiDevice = RHI::RHISystemInterface::Get()->GetDevice(0);
        if (rhiDevice == nullptr)
        {
            error = "no RHI device after application start";
            return false;
        }
        // One after another, the first start on a computer takes seconds longer.
        RHI::RHISystemInterface::Get()->GetPipelineStateCache()->SetCompilingInParallel(std::getenv("SPEED_ATOM_SERIAL_PIPELINES") == nullptr);
        auto* dx12Device = static_cast<DX12::Device*>(rhiDevice);
        ID3D12DeviceX* d3dDevice = dx12Device->GetDevice();
        if (d3dDevice == nullptr)
        {
            error = "null DX12 device after application start";
            return false;
        }
        if (FAILED(d3dDevice->GetDeviceRemovedReason()) || rhiDevice->WasDeviceRemoved())
        {
            error = "DX12 device removed during initialization";
            return false;
        }
        const LUID luid = d3dDevice->GetAdapterLuid();
        loaded->luid.low = luid.LowPart;
        loaded->luid.high = luid.HighPart;
        // Strict comparison against the selected adapter LUID (v2 header: required_luid is compared before
        // scene/assets are created; no wildcard value).
        if (instance->requiredLuid.low != loaded->luid.low || instance->requiredLuid.high != loaded->luid.high)
        {
            error = "adapter LUID mismatch";
            return false;
        }
        loaded->rhiDevice = rhiDevice;
        loaded->dx12Device = dx12Device;
        loaded->d3dDevice = d3dDevice;
    if (DredEnabled())
    {
        g_dredDevice = d3dDevice;
        AddVectoredExceptionHandler(1, DredOnCrash);
    }

        RHI::MultisampleState appMultisample;
        appMultisample.m_samples = 1;
        rpi->SetApplicationMultisampleState(appMultisample);

        // Draws equal meshes with equal materials together. SPEED_ATOM_NO_INSTANCING is for comparisons.
        if (std::getenv("SPEED_ATOM_NO_INSTANCING") == nullptr)
        {
            AZ::Interface<AZ::IConsole>::Get()->PerformCommand("r_meshInstancingEnabled true");
        }

        // Atom keeps a mesh record and a simplified material for every lod of every object. Only ray tracing and the
        // deferred pipeline read them. Neither is used here yet, and they take about 2 GB of RAM for 100,000 objects with
        // lods. Must be set before the scene is created. Turn both on again together with ray tracing.
        AZ::Interface<AZ::IConsole>::Get()->PerformCommand("r_meshInfoEnabled false");
        AZ::Interface<AZ::IConsole>::Get()->PerformCommand("r_fallbackPBRMaterialEnabled false");

        // Without this, everything that crosses the ground at height 0 is checked again for every view and shadow.
        AZ::Interface<AZ::IConsole>::Get()->PerformCommand("bg_octreeRootOffset 0.3333333");
        if (const char* command = std::getenv("SPEED_ATOM_COMMAND")) // one for O3DE's console, to compare settings
        {
            AZ::Interface<AZ::IConsole>::Get()->PerformCommand(command);
        }
        if (const char* culling = std::getenv("SPEED_ATOM_GPU_CULLING")) // 0 never, 1 in large scenes, 2 always
        {
            AZ::Interface<AZ::IConsole>::Get()->PerformCommand(AZStd::string::format("r_meshGpuCulling %d", std::atoi(culling)).c_str());
        }

        // Before the first pipeline, which has these passes.
        if (!RPI::PassSystemInterface::Get()->HasCreatorForClass(Name("SpeedHostEffect")))
        {
            RPI::PassSystemInterface::Get()->AddPassCreator(Name("SpeedHostEffect"), &HostEffectPass::Create);
        }

        loaded->worlds[0] = CreateWorld(0, error);
        if (loaded->worlds[0] == nullptr)
        {
            return false;
        }
        loaded->world = loaded->worlds[0].get();

        auto* meshFp = loaded->world->scene->GetFeatureProcessor<Render::MeshFeatureProcessorInterface>();
        if (meshFp == nullptr)
        {
            error = "MeshFeatureProcessor not available";
            return false;
        }

        loaded->meshes.reserve(instance->meshes.size());
        float sceneRadius = 0.001f;
        for (const MeshConfig& meshCfg : instance->meshes)
        {
            LoadedState::Mesh mesh;
            mesh.modelPath = meshCfg.modelPath;
            mesh.modelAsset = RPI::AssetUtils::LoadAssetByProductPath<RPI::ModelAsset>(
                meshCfg.modelPath.c_str(), RPI::AssetUtils::TraceLevel::Error);
            if (!mesh.modelAsset.IsReady())
            {
                error = "model asset not found or not loadable: " + meshCfg.modelPath;
                return false;
            }
            Render::CustomMaterialMap customMaterials;
            if (!meshCfg.materialPath.empty())
            {
                mesh.fallbackAsset = RPI::AssetUtils::LoadAssetByProductPath<RPI::MaterialAsset>(
                    meshCfg.materialPath.c_str(), RPI::AssetUtils::TraceLevel::Error);
                mesh.fallbackMaterial = mesh.fallbackAsset.IsReady() ? RPI::Material::FindOrCreate(mesh.fallbackAsset) : nullptr;
                if (mesh.fallbackMaterial == nullptr)
                {
                    error = "fallback material not found or not loadable: " + meshCfg.materialPath;
                    return false;
                }
                customMaterials[Render::DefaultCustomMaterialId] = Render::CustomMaterialInfo{ mesh.fallbackMaterial, {} };
            }
            // Material map entries are loaded into per-mesh arrays first only to keep asset instances alive;
            // BuildMaterialOverrides inserts the instances into the map directly and the returned asset handles
            // are held alive by the Material instances themselves. To keep the assets owned until teardown, we
            // re-load the override asset handles into mesh.overrideAssets via a small wrapper below.
            if (!meshCfg.mapPath.empty())
            {
                // Load override materials and keep handles alive alongside the map.
                std::FILE* mapFile = nullptr;
                if (fopen_s(&mapFile, meshCfg.mapPath.c_str(), "rb") != 0 || mapFile == nullptr)
                {
                    error = "cannot open material map file: " + meshCfg.mapPath;
                    return false;
                }
                std::fclose(mapFile);
                Render::CustomMaterialMap parsedOverrides;
                std::string overrideError;
                if (!BuildMaterialOverrides(*mesh.modelAsset, meshCfg.mapPath.c_str(), parsedOverrides, overrideError))
                {
                    error = overrideError;
                    return false;
                }
                for (const auto& [id, info] : parsedOverrides)
                {
                    customMaterials[id] = info;
                }
            }

            const auto lodAssets = mesh.modelAsset->GetLodAssets();
            if (!lodAssets.empty() && lodAssets[0])
            {
                if (const Aabb& aabb = lodAssets[0]->GetAabb(); aabb.IsValid())
                {
                    sceneRadius = AZStd::max(sceneRadius, aabb.GetExtents().GetMaxElement());
                }
            }

            Render::MeshHandleDescriptor meshDesc(mesh.modelAsset);
            meshDesc.m_customMaterials = customMaterials;
            mesh.handle = meshFp->AcquireMesh(meshDesc);
            mesh.hasHandle = true;
            meshFp->SetTransform(mesh.handle, Transform::CreateIdentity());
            loaded->meshes.push_back(AZStd::move(mesh));
        }
        loaded->sceneRadius = sceneRadius;

        // Settle: MeshLoader attaches the model on SystemTickBus; pipelines do not exist yet so TickSystem is cheap.
        for (int tick = 0; tick < kMaxMeshSettleTicks; ++tick)
        {
            bool allReady = true;
            for (const LoadedState::Mesh& mesh : loaded->meshes)
            {
                if (meshFp->GetModel(mesh.handle) == nullptr)
                {
                    allReady = false;
                    break;
                }
            }
            if (allReady)
            {
                break;
            }
            instance->app->Tick();
            instance->app->TickSystem();
        }
        for (const LoadedState::Mesh& mesh : loaded->meshes)
        {
            if (meshFp->GetModel(mesh.handle) == nullptr)
            {
                error = "mesh model did not load: " + mesh.modelPath;
                return false;
            }
        }

        loaded->lightFp = loaded->world->scene->GetFeatureProcessor<Render::DirectionalLightFeatureProcessorInterface>();
        if (loaded->lightFp == nullptr)
        {
            error = "DirectionalLightFeatureProcessor not available";
            return false;
        }
        if (!instance->hostScene)
        {
            loaded->lightHandle = loaded->lightFp->AcquireLight();
            loaded->hasLight = loaded->lightHandle.IsValid();
            if (!loaded->hasLight)
            {
                error = "directional light AcquireLight failed";
                return false;
            }
            loaded->lightFp->SetDirection(loaded->lightHandle, Vector3(instance->lightDir[0], instance->lightDir[1], instance->lightDir[2]));
            loaded->lightFp->SetRgbIntensity(loaded->lightHandle,
                Render::PhotometricColor<Render::PhotometricUnit::Lux>(Color(instance->lightLux, instance->lightLux, instance->lightLux)));
            loaded->lightFp->SetAngularDiameter(loaded->lightHandle, 0.5f);
            loaded->lightFp->SetShadowmapSize(loaded->lightHandle, Render::ShadowmapSize::Size2048);
            loaded->lightFp->SetCascadeCount(loaded->lightHandle, kSunShadowCascades);
            loaded->lightFp->SetShadowmapFrustumSplitSchemeRatio(loaded->lightHandle, 0.8f);
            loaded->lightFp->SetShadowFarClipDistance(loaded->lightHandle, kSunShadowFarMetres);
            loaded->lightFp->SetShadowFilterMethod(loaded->lightHandle, Render::ShadowFilterMethod::Pcf);
            loaded->lightFp->SetFilteringSampleCount(loaded->lightHandle, 32);
            loaded->lightFp->SetShadowReceiverPlaneBiasEnabled(loaded->lightHandle, true);
            loaded->lightFp->SetShadowBias(loaded->lightHandle, 0.0015f);
            loaded->lightFp->SetNormalShadowBias(loaded->lightHandle, 2.5f);
            loaded->lightFp->SetShadowEnabled(loaded->lightHandle, true);
        }

        return AddBrdfTexture(*loaded, error) && FillWorld(*loaded, *loaded->world, instance->hostScene, error);
    }

    void SetVerifiedErr(char* err, uint32_t errCap, const std::string& error)
    {
        SetErr(err, errCap, "%s", error.c_str());
    }

} // namespace

SceneHost* GetSceneHost(void* instance)
{
    if (!IsValidInstance(instance))
    {
        return nullptr;
    }
    const auto* inst = static_cast<const Instance*>(instance);
    const bool usable = inst->MayCall() && inst->loaded != nullptr && inst->loaded->world != nullptr && inst->loaded->world->hostReady;
    return usable ? &inst->loaded->world->host : nullptr;
}

extern "C"
{

SPEED_ATOM_PROBE_API uint32_t SPEED_ATOM_PROBE_CALL speed_atom_probe_abi_version(void)
{
    return SPEED_ATOM_PROBE_ABI_VERSION;
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_probe_create_ex(
    const SpeedAtomProbeConfig* config, char* err, uint32_t err_cap, void** out_instance)
{
    ClearErr(err, err_cap);
    if (out_instance == nullptr)
    {
        SetErr(err, err_cap, "out_instance must not be NULL");
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    *out_instance = nullptr;
    if (!ValidateConfig(config, err, err_cap))
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    if (g_instance != nullptr || g_creating)
    {
        SetErr(err, err_cap, "a producer instance already exists (single instance per process)");
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    g_creating = true;
    Instance* instance = new (std::nothrow) Instance();
    if (instance == nullptr)
    {
        g_creating = false;
        SetErr(err, err_cap, "out of memory allocating producer instance");
        return SPEED_ATOM_OUT_OF_MEMORY;
    }
    instance->ownerThreadId = GetCurrentThreadId();
    EnableDred();
    instance->hostSynchronized = (config->flags & SPEED_ATOM_CONFIG_HOST_SYNCHRONIZED) != 0;
    g_instance = instance; // reserve the single-instance slot for the duration of boot

    // Copy validated config (caller may free strings/array on return).
    std::string copyError;
    bool copiesOk = true;
    auto copyString = [&](const char* s, bool required, uint32_t maxBytes, std::string& out, const char* field)
    {
        if (!copiesOk)
        {
            return;
        }
        if (!ReadBoundedString(s, required, maxBytes, out, field, nullptr, 0))
        {
            copiesOk = false;
            copyError = std::string("failed to copy ") + field;
        }
    };
    try
    {
        instance->ringDepth = config->ring_depth == 0 ? kDefaultRingDepth : config->ring_depth;
        instance->defaultWidth = config->width == 0 ? kDefaultWidth : config->width;
        instance->defaultHeight = config->height == 0 ? kDefaultHeight : config->height;
        instance->requiredLuid = config->required_luid;
        instance->initialCamera = config->camera;
        instance->hostScene = (config->flags & SPEED_ATOM_CONFIG_HOST_SCENE) != 0;
        instance->lightLux = config->light_lux <= 0.0f ? kDefaultLightLux : config->light_lux;
        float dir[3] = { config->light_direction[0], config->light_direction[1], config->light_direction[2] };
        float lenSq = dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2];
        if (!(lenSq > 1e-12f))
        {
            dir[0] = 0.2f; dir[1] = 0.5f; dir[2] = -0.84f;
            lenSq = dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2];
        }
        const float invLen = 1.0f / std::sqrt(lenSq);
        for (int i = 0; i < 3; ++i)
        {
            instance->lightDir[i] = dir[i] * invLen;
        }
        copyString(config->user_path, true, kMaxPathBytes, instance->userPath, "user_path");
        copyString(config->data_path, true, kMaxPathBytes, instance->dataPath, "data_path");
        instance->meshes.reserve(config->mesh_count);
        for (uint32_t i = 0; i < config->mesh_count && copiesOk; ++i)
        {
            MeshConfig mesh;
            copyString(config->meshes[i].model_asset_path, true, kMaxAssetPathBytes, mesh.modelPath, "meshes[].model_asset_path");
            if (config->meshes[i].material_asset_path != nullptr)
            {
                copyString(config->meshes[i].material_asset_path, true, kMaxAssetPathBytes, mesh.materialPath, "meshes[].material_asset_path");
            }
            if (config->meshes[i].material_map_path != nullptr)
            {
                copyString(config->meshes[i].material_map_path, true, kMaxPathBytes, mesh.mapPath, "meshes[].material_map_path");
            }
            instance->meshes.push_back(std::move(mesh));
        }
    }
    catch (...)
    {
        copiesOk = false;
        copyError = "out of memory copying config";
    }
    if (!copiesOk)
    {
        TearDownInstance(instance);
        g_instance = nullptr;
        g_creating = false;
        delete instance;
        SetVerifiedErr(err, err_cap, copyError.empty() ? "config copy failed" : copyError);
        return SPEED_ATOM_OUT_OF_MEMORY;
    }

    SpeedAtomStatus status = SPEED_ATOM_OK;
    std::string stageError;
    try
    {
        if (!BootApplication(instance, stageError))
        {
            status = SPEED_ATOM_UNSUPPORTED;
        }
        else if (!BuildScene(instance, stageError))
        {
            // LUID mismatch is reported as ADAPTER_MISMATCH; classify by message prefix.
            status = stageError.rfind("adapter LUID mismatch", 0) == 0 ? SPEED_ATOM_ADAPTER_MISMATCH
                : (stageError.rfind("DX12 device removed", 0) == 0 ? SPEED_ATOM_DEVICE_REMOVED : SPEED_ATOM_UNSUPPORTED);
        }
        if (status == SPEED_ATOM_OK && instance->loaded == nullptr)
        {
            stageError = "internal error: loaded state missing";
            status = SPEED_ATOM_INTERNAL;
        }
    }
    catch (const std::bad_alloc&)
    {
        status = SPEED_ATOM_OUT_OF_MEMORY;
        stageError = "out of memory during producer creation";
    }
    catch (...)
    {
        status = SPEED_ATOM_INTERNAL;
        stageError = "internal error during producer creation";
    }
    if (status != SPEED_ATOM_OK)
    {
        TearDownInstance(instance);
        g_instance = nullptr;
        g_creating = false;
        delete instance;
        SetVerifiedErr(err, err_cap, stageError.empty() ? "producer creation failed" : stageError);
        return status;
    }

    instance->magic = kInstanceMagic;
    g_creating = false;
    *out_instance = instance;
    return SPEED_ATOM_OK;
}

SPEED_ATOM_PROBE_API void SPEED_ATOM_PROBE_CALL speed_atom_probe_destroy(void* instance)
{
    if (!IsValidInstance(instance))
    {
        return; // NULL / foreign pointer: no-op (never dereferenced)
    }
    auto* inst = static_cast<Instance*>(instance);
    if (!inst->MayCall())
    {
        return; // owner thread only; silently ignore wrong-thread destroy
    }
    TearDownInstance(inst);
    if (g_instance == inst)
    {
        g_instance = nullptr;
    }
    delete inst;
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_probe_viewport_create(
    void* instance, uint32_t width, uint32_t height, uint32_t slot_count,
    SpeedAtomRingDesc* out_ring, char* err, uint32_t err_cap, void** out_viewport)
{
    using namespace AZ;
    ClearErr(err, err_cap);
    if (out_viewport == nullptr)
    {
        SetErr(err, err_cap, "out_viewport must not be NULL");
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    *out_viewport = nullptr;
    if (out_ring == nullptr)
    {
        SetErr(err, err_cap, "out_ring must not be NULL");
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    {
        const uint32_t declaredSize = out_ring->struct_size;
        if (declaredSize != sizeof(SpeedAtomRingDesc))
        {
            SetErr(err, err_cap, "out_ring struct_size must equal sizeof(SpeedAtomRingDesc)");
            return SPEED_ATOM_INVALID_ARGUMENT;
        }
        const uint32_t abiVersion = out_ring->abi_version;
        uint32_t reservedNonZero = 0;
        for (uint32_t i = 0; i < 4; ++i)
        {
            reservedNonZero |= out_ring->reserved[i];
        }
        if (abiVersion != SPEED_ATOM_PROBE_ABI_VERSION || reservedNonZero != 0)
        {
            std::memset(out_ring, 0, sizeof(SpeedAtomRingDesc));
            SetErr(err, err_cap, "out_ring abi_version/reserved invalid");
            return SPEED_ATOM_INVALID_ARGUMENT;
        }
        std::memset(out_ring, 0, sizeof(SpeedAtomRingDesc));
    }

    if (!IsValidInstance(instance))
    {
        SetErr(err, err_cap, "invalid instance handle");
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    auto* inst = static_cast<Instance*>(instance);
    if (!CheckOwnerThread(inst, err, err_cap))
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    LoadedState* loaded = inst->loaded;
    if (loaded == nullptr || loaded->world == nullptr || loaded->dx12Device == nullptr)
    {
        SetErr(err, err_cap, "producer instance is not fully initialized");
        return SPEED_ATOM_INTERNAL;
    }
    // Header contract: viewport_create width/height must be 64..3840 (INVALID_ARGUMENT otherwise; no 0 default).
    if (width < kMinDim || width > kMaxDim || height < kMinDim || height > kMaxDim)
    {
        SetErr(err, err_cap, "width/height must be in %u..%u", kMinDim, kMaxDim);
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    if (slot_count == 0)
    {
        slot_count = inst->ringDepth;
    }
    if (slot_count < 1 || slot_count > SPEED_ATOM_PROBE_MAX_SLOTS)
    {
        SetErr(err, err_cap, "slot_count must be 0 (instance ring_depth) or 1..%u", SPEED_ATOM_PROBE_MAX_SLOTS);
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    if (inst->generation == UINT32_MAX)
    {
        SetErr(err, err_cap, "viewport generation counter exhausted");
        return SPEED_ATOM_INTERNAL;
    }
    if (FAILED(loaded->d3dDevice->GetDeviceRemovedReason()) || loaded->rhiDevice->WasDeviceRemoved())
    {
        SetErr(err, err_cap, "DX12 device removed");
        return SPEED_ATOM_DEVICE_REMOVED;
    }

    Viewport* viewport = nullptr;
    try
    {
        viewport = new (std::nothrow) Viewport();
        if (viewport == nullptr)
        {
            SetErr(err, err_cap, "out of memory allocating viewport");
            return SPEED_ATOM_OUT_OF_MEMORY;
        }
        viewport->instance = inst;
        viewport->world = loaded->world;
        viewport->width = width;
        viewport->height = height;
        viewport->slotCount = slot_count;
        viewport->camera = inst->initialCamera;
        const uint32_t nextGeneration = inst->generation + 1;

        for (uint32_t i = 0; i < slot_count; ++i)
        {
            char name[96];
            std::snprintf(name, sizeof(name), "SpeedViewport%p_g%u_s%u", static_cast<void*>(inst), nextGeneration, i);
            const char* problem = CreateSharedImage(*loaded, name, width, height, RHI::Format::R8G8B8A8_UNORM,
                viewport->imageAssets[i], viewport->images[i], viewport->slotHandles[i]);
            if (problem != nullptr)
            {
                return FailViewportCreate(viewport, inst, SPEED_ATOM_SHARING_UNSUPPORTED, problem, err, err_cap);
            }
        }

        char pipelineName[96];
        std::snprintf(pipelineName, sizeof(pipelineName), "SpeedViewport%p_g%u", static_cast<void*>(inst), nextGeneration);
        RPI::RenderPipelineDescriptor pipelineDesc;
        pipelineDesc.m_name = pipelineName;
        pipelineDesc.m_mainViewTagName = "MainCamera";
        pipelineDesc.m_rootPassTemplate = "MainPipeline";
        pipelineDesc.m_materialPipelineTag = "MainPipeline";
        pipelineDesc.m_renderSettings.m_multisampleState = RPI::RPISystemInterface::Get()->GetApplicationMultisampleState();
        pipelineDesc.m_allowModification = true;
        viewport->pipeline = RPI::RenderPipeline::CreateRenderPipelineForImage(pipelineDesc, viewport->imageAssets[0]);
        if (viewport->pipeline == nullptr)
        {
            return FailViewportCreate(viewport, inst, SPEED_ATOM_INTERNAL, "CreateRenderPipelineForImage(MainPipeline) failed", err, err_cap);
        }
        viewport->world->scene->AddRenderPipeline(viewport->pipeline);
        viewport->pipeline->RemoveFromRenderTick(); // default RenderEveryTick; it renders when a frame is requested
        viewport->view = RPI::View::CreateView(Name("SpeedAtomView"), RPI::View::UsageFlags::UsageCamera);
        viewport->pipeline->SetDefaultView(viewport->view);
        viewport->world->view = viewport->view;

        if (viewport->readyFence.InitShared(loaded->d3dDevice, RHI::FenceState::Reset) != RHI::ResultCode::Success ||
            viewport->recycleFence.InitShared(loaded->d3dDevice, RHI::FenceState::Reset) != RHI::ResultCode::Success)
        {
            return FailViewportCreate(viewport, inst, SPEED_ATOM_SHARING_UNSUPPORTED, "shared fence creation failed", err, err_cap);
        }
        if (loaded->dx12Device->CreateSharedHandle(viewport->readyFence.Get(), viewport->readyHandle) != RHI::ResultCode::Success ||
            viewport->readyHandle == nullptr)
        {
            return FailViewportCreate(viewport, inst, SPEED_ATOM_SHARING_UNSUPPORTED, "CreateSharedHandle(ready fence) failed", err, err_cap);
        }
        if (loaded->dx12Device->CreateSharedHandle(viewport->recycleFence.Get(), viewport->recycleHandle) != RHI::ResultCode::Success ||
            viewport->recycleHandle == nullptr)
        {
            return FailViewportCreate(viewport, inst, SPEED_ATOM_SHARING_UNSUPPORTED, "CreateSharedHandle(recycle fence) failed", err, err_cap);
        }

        // Apply the camera for this viewport's aspect ratio.
        if (!ApplyCamera(*loaded, *viewport->world, viewport->camera, viewport->projection, viewport->width, viewport->height))
        {
            return FailViewportCreate(viewport, inst, SPEED_ATOM_INTERNAL, "camera application failed", err, err_cap);
        }

        inst->generation = nextGeneration;
        viewport->generation = nextGeneration;
        viewport->next = inst->viewports;
        inst->viewports = viewport;

        out_ring->struct_size = sizeof(SpeedAtomRingDesc);
        out_ring->abi_version = SPEED_ATOM_PROBE_ABI_VERSION;
        out_ring->generation = viewport->generation;
        out_ring->slot_count = slot_count;
        for (uint32_t i = 0; i < slot_count; ++i)
        {
            out_ring->slots[i].nt_handle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(viewport->slotHandles[i]));
            out_ring->slots[i].width = width;
            out_ring->slots[i].height = height;
            out_ring->slots[i].format = kRingFormatTypelessRgba8;
            out_ring->slots[i].reserved = 0;
        }
        out_ring->ready_fence_handle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(viewport->readyHandle));
        out_ring->recycle_fence_handle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(viewport->recycleHandle));
        out_ring->adapter_luid = loaded->luid;
        viewport->magic = kViewportMagic;
        *out_viewport = viewport;
        return SPEED_ATOM_OK;
    }
    catch (...)
    {
        return FailViewportCreate(viewport, inst, SPEED_ATOM_INTERNAL, "internal error while creating viewport", err, err_cap);
    }
}

SPEED_ATOM_PROBE_API void SPEED_ATOM_PROBE_CALL speed_atom_probe_viewport_destroy(void* instance, void* viewport)
{
    if (!IsValidInstance(instance) || viewport == nullptr)
    {
        return;
    }
    auto* inst = static_cast<Instance*>(instance);
    if (!inst->MayCall())
    {
        return;
    }
    if (!IsValidViewport(inst, viewport))
    {
        return; // instance-foreign viewport: no-op
    }
    DestroyViewportInternal(inst, static_cast<Viewport*>(viewport));
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_probe_viewport_set_visible(
    void* instance, void* viewport, int visible)
{
    if (!IsValidInstance(instance) || !IsValidViewport(static_cast<Instance*>(instance), viewport))
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    const auto* inst = static_cast<const Instance*>(instance);
    if (!inst->MayCall())
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    static_cast<Viewport*>(viewport)->visible = visible != 0;
    return SPEED_ATOM_OK;
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_probe_viewport_set_camera(
    void* instance, void* viewport, const SpeedAtomProbeCamera* camera)
{
    if (!IsValidInstance(instance) || !IsValidViewport(static_cast<Instance*>(instance), viewport))
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    auto* inst = static_cast<Instance*>(instance);
    if (!inst->MayCall())
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    auto* vp = static_cast<Viewport*>(viewport);
    if (camera == nullptr)
    {
        RecordViewportError(vp, SPEED_ATOM_INVALID_ARGUMENT, "camera must not be NULL");
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    char camErr[160] = { 0 };
    if (!ValidateCamera(*camera, camErr, sizeof(camErr)))
    {
        RecordViewportError(vp, SPEED_ATOM_INVALID_ARGUMENT, "invalid camera: %s", camErr);
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    vp->camera = *camera;
    vp->cameraDirty = true;
    return SPEED_ATOM_OK;
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_set_antialiasing(
    void* instance, void* viewport, uint32_t flags, uint32_t msaa_samples)
{
    if (!IsValidInstance(instance) || !IsValidViewport(static_cast<Instance*>(instance), viewport) ||
        !static_cast<Instance*>(instance)->MayCall() || (flags & ~(SPEED_ATOM_AA_TAA | SPEED_ATOM_AA_SMAA)) != 0 ||
        (msaa_samples != 1 && msaa_samples != 2 && msaa_samples != 4 && msaa_samples != 8))
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    auto* vp = static_cast<Viewport*>(viewport);
    vp->antialiasing = flags;
    vp->msaaSamples = msaa_samples;
    return SPEED_ATOM_OK;
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_set_transparent(
    void* instance, void* viewport, uint32_t transparent)
{
    if (!IsValidInstance(instance) || !IsValidViewport(static_cast<Instance*>(instance), viewport) ||
        !static_cast<Instance*>(instance)->MayCall() || transparent > 1)
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    static_cast<Viewport*>(viewport)->transparent = transparent != 0;
    return SPEED_ATOM_OK;
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_set_projection(
    void* instance, void* viewport, uint32_t orthogonal, const float sides[4])
{
    if (!IsValidInstance(instance) || !IsValidViewport(static_cast<Instance*>(instance), viewport) || sides == nullptr ||
        !static_cast<Instance*>(instance)->MayCall() || orthogonal > 1)
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    if (!IsFiniteFloat(sides[0]) || !IsFiniteFloat(sides[1]) || !IsFiniteFloat(sides[2]) || !IsFiniteFloat(sides[3]) ||
        !(sides[1] > sides[0]) || !(sides[3] > sides[2]))
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    auto* vp = static_cast<Viewport*>(viewport);
    vp->projection.isOrthogonal = orthogonal != 0;
    std::copy(sides, sides + 4, vp->projection.sides);
    return SPEED_ATOM_OK;
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_set_layers(
    void* instance, void* viewport, uint32_t layers)
{
    if (!IsValidInstance(instance) || !IsValidViewport(static_cast<Instance*>(instance), viewport) ||
        !static_cast<Instance*>(instance)->MayCall())
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    static_cast<Viewport*>(viewport)->layers = layers;
    return SPEED_ATOM_OK;
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_share_depth(
    void* instance, void* viewport, uint64_t* out_handles)
{
    if (!IsValidInstance(instance) || !IsValidViewport(static_cast<Instance*>(instance), viewport) || out_handles == nullptr ||
        !static_cast<Instance*>(instance)->MayCall() || static_cast<Instance*>(instance)->loaded == nullptr)
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    auto* vp = static_cast<Viewport*>(viewport);
    try
    {
        for (uint32_t i = 0; i < vp->slotCount; ++i)
        {
            if (vp->depthHandles[i] == nullptr)
            {
                char name[96];
                std::snprintf(name, sizeof(name), "SpeedViewport%p_g%u_d%u", instance, vp->generation, i);
                const char* problem = CreateSharedImage(*static_cast<Instance*>(instance)->loaded, name, vp->width, vp->height,
                    AZ::RHI::Format::R32_FLOAT, vp->depthAssets[i], vp->depthImages[i], vp->depthHandles[i]);
                if (problem != nullptr)
                {
                    RecordViewportError(vp, SPEED_ATOM_SHARING_UNSUPPORTED, problem);
                    return SPEED_ATOM_SHARING_UNSUPPORTED;
                }
            }
            out_handles[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(vp->depthHandles[i]));
        }
        vp->sharesDepth = true;
        return SPEED_ATOM_OK;
    }
    catch (...)
    {
        RecordViewportError(vp, SPEED_ATOM_INTERNAL, "internal error while sharing the depth");
        return SPEED_ATOM_INTERNAL;
    }
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_share_light(
    void* instance, void* viewport, SpeedAtomSceneLightImages* out_images)
{
    if (!IsValidInstance(instance) || !IsValidViewport(static_cast<Instance*>(instance), viewport) || out_images == nullptr ||
        !static_cast<Instance*>(instance)->MayCall() || static_cast<Instance*>(instance)->loaded == nullptr)
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    auto* vp = static_cast<Viewport*>(viewport);
    LoadedState& loaded = *static_cast<Instance*>(instance)->loaded;
    try
    {
        constexpr AZ::RHI::Format formats[2] = { AZ::RHI::Format::R8G8B8A8_UNORM, AZ::RHI::Format::R16G16B16A16_FLOAT };
        const char* problem = nullptr;
        for (uint32_t i = 0; i < 2 && problem == nullptr; ++i)
        {
            if (vp->lightInputHandles[i] == nullptr)
            {
                char name[96];
                std::snprintf(name, sizeof(name), "SpeedViewport%p_g%u_l%u", instance, vp->generation, i);
                problem = CreateSharedImage(loaded, name, vp->width, vp->height, formats[i], vp->lightInputAssets[i], vp->lightInputs[i], vp->lightInputHandles[i]);
            }
        }
        if (problem == nullptr && vp->light == nullptr)
        {
            problem = CreateWritableImage(loaded, "SpeedHostLight", vp->width, vp->height, 4, vp->light, vp->lightHandle);
        }
        if (problem != nullptr)
        {
            RecordViewportError(vp, SPEED_ATOM_SHARING_UNSUPPORTED, problem);
            return SPEED_ATOM_SHARING_UNSUPPORTED;
        }
        if (problem == nullptr && vp->lightWrittenHandle == nullptr)
        {
            problem = CreateSharedFence(loaded, vp->lightWritten, vp->lightWrittenHandle);
            if (problem != nullptr)
            {
                RecordViewportError(vp, SPEED_ATOM_SHARING_UNSUPPORTED, problem);
                return SPEED_ATOM_SHARING_UNSUPPORTED;
            }
        }
        const auto forHost = [](HANDLE handle) { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(handle)); };
        out_images->written_fence = forHost(vp->lightWrittenHandle);
        out_images->normal_roughness = forHost(vp->lightInputHandles[0]);
        out_images->color = forHost(vp->lightInputHandles[1]);
        out_images->light = forHost(vp->lightHandle);
        return SPEED_ATOM_OK;
    }
    catch (...)
    {
        RecordViewportError(vp, SPEED_ATOM_INTERNAL, "internal error while sharing the images for indirect light");
        return SPEED_ATOM_INTERNAL;
    }
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_use_light(
    void* instance, void* viewport, int draw_inputs, int use_light, uint32_t blurred_slot, uint64_t written_value)
{
    if (!IsValidInstance(instance) || !IsValidViewport(static_cast<Instance*>(instance), viewport) || !static_cast<Instance*>(instance)->MayCall() || blurred_slot > 1)
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    auto* vp = static_cast<Viewport*>(viewport);
    vp->drawsLightInputs = draw_inputs != 0 && vp->light != nullptr;
    vp->usedLight = vp->usesLight;
    vp->usesLight = use_light != 0 && vp->light != nullptr;
    vp->blurredLightSlot = blurred_slot;
    vp->lightValue = vp->usesLight && vp->lightWritten != nullptr ? written_value : 0;
    if (vp->lightValue != 0)
    {
        // A pass waits for the pending value.
        AZ::DX12::Fence& fence = GetNativeFence(vp->lightWritten);
        while (fence.GetPendingValue() < written_value)
        {
            fence.Increment();
        }
    }
    return SPEED_ATOM_OK;
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_share_effect(
    void* instance, void* viewport, uint32_t moment, SpeedAtomSceneEffectImage* out_image)
{
    if (!IsValidInstance(instance) || !IsValidViewport(static_cast<Instance*>(instance), viewport) || out_image == nullptr ||
        moment >= SPEED_ATOM_EFFECT_COUNT || !static_cast<Instance*>(instance)->MayCall() || static_cast<Instance*>(instance)->loaded == nullptr)
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    auto* vp = static_cast<Viewport*>(viewport);
    try
    {
        if (const char* problem = CreateHostEffect(*static_cast<Instance*>(instance)->loaded, *vp, moment))
        {
            RecordViewportError(vp, SPEED_ATOM_SHARING_UNSUPPORTED, problem);
            return SPEED_ATOM_SHARING_UNSUPPORTED;
        }
        const auto forHost = [](HANDLE handle) { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(handle)); };
        out_image->color = forHost(vp->effects[moment].handles[0]);
        out_image->reached_fence = forHost(vp->effects[moment].handles[1]);
        out_image->done_fence = forHost(vp->effects[moment].handles[2]);
        return SPEED_ATOM_OK;
    }
    catch (...)
    {
        RecordViewportError(vp, SPEED_ATOM_INTERNAL, "internal error while sharing the image for effects");
        return SPEED_ATOM_INTERNAL;
    }
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_use_effects(void* instance, void* viewport, uint32_t moments)
{
    if (!IsValidInstance(instance) || !IsValidViewport(static_cast<Instance*>(instance), viewport) || !static_cast<Instance*>(instance)->MayCall() ||
        moments >= (1u << SPEED_ATOM_EFFECT_COUNT))
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    static_cast<Viewport*>(viewport)->usedEffects = moments;
    return SPEED_ATOM_OK;
}

// The next image that the host does not use, or SPEED_ATOM_PROBE_MAX_SLOTS.
static uint32_t FindFreeSlot(const Viewport& viewport)
{
    const uint64_t recycleCompleted = viewport.recycleFence.GetCompletedValue();
    for (uint32_t i = 0; i < viewport.slotCount; ++i)
    {
        const uint32_t candidate = (viewport.nextSlot + i) % viewport.slotCount;
        if (!viewport.slotUsed[candidate] || (viewport.lastRecycleToken[candidate] != 0 && recycleCompleted >= viewport.lastRecycleToken[candidate]))
        {
            return candidate;
        }
    }
    return SPEED_ATOM_PROBE_MAX_SLOTS;
}

// Counts the image as used and moves on to the next one.
static void TakeSlot(Viewport& viewport, uint32_t slot, uint64_t readyValue)
{
    viewport.readyValue = readyValue;
    viewport.slotUsed[slot] = true;
    viewport.nextSlot = (slot + 1) % viewport.slotCount;
}

// The GPU of the host waits for a reserved frame, so it must also end when rendering fails.
struct ReservedFrameEnd
{
    Viewport& viewport;
    uint32_t slot;
    bool done = false;

    ~ReservedFrameEnd()
    {
        if (slot != SPEED_ATOM_PROBE_MAX_SLOTS && !done)
        {
            const uint64_t value = viewport.readyValue + 1;
            viewport.readyFence.Get()->Signal(value);
            TakeSlot(viewport, slot, value);
        }
    }
};

SPEED_ATOM_PROBE_API void SPEED_ATOM_PROBE_CALL speed_atom_scene_use_device(void* d3d12_device)
{
    AZ::DX12::Device::SetHostDevice(static_cast<ID3D12Device*>(d3d12_device));
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_reserve_frame(
    void* instance, void* viewport, SpeedAtomFrame* out_frame)
{
    if (!IsValidInstance(instance) || !IsValidViewport(static_cast<Instance*>(instance), viewport) || out_frame == nullptr ||
        !static_cast<Instance*>(instance)->MayCall())
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    auto* vp = static_cast<Viewport*>(viewport);
    if (vp->hasPending || vp->reservedSlot != SPEED_ATOM_PROBE_MAX_SLOTS || vp->readyValue >= UINT64_MAX - 1)
    {
        RecordViewportError(vp, SPEED_ATOM_INVALID_ARGUMENT, "this viewport cannot reserve a frame now");
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    const uint32_t slot = vp->visible ? FindFreeSlot(*vp) : SPEED_ATOM_PROBE_MAX_SLOTS;
    if (slot == SPEED_ATOM_PROBE_MAX_SLOTS)
    {
        ++vp->framesSkipped;
        return SPEED_ATOM_NO_FRAME;
    }
    vp->reservedSlot = slot;
    *out_frame = {};
    out_frame->slot_index = slot;
    out_frame->ready_value = vp->readyValue + 1;
    return SPEED_ATOM_OK;
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_viewport_effect_values(
    void* instance, void* viewport, uint64_t out_values[SPEED_ATOM_EFFECT_COUNT])
{
    if (!IsValidInstance(instance) || !IsValidViewport(static_cast<Instance*>(instance), viewport) || out_values == nullptr ||
        !static_cast<Instance*>(instance)->MayCall())
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    for (uint32_t i = 0; i < SPEED_ATOM_EFFECT_COUNT; ++i)
    {
        out_values[i] = static_cast<Viewport*>(viewport)->effects[i].value;
    }
    return SPEED_ATOM_OK;
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_world_select(void* instance, uint32_t world)
{
    if (!IsValidInstance(instance) || world >= SPEED_ATOM_SCENE_MAX_WORLDS)
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    auto* inst = static_cast<Instance*>(instance);
    if (!inst->MayCall() || inst->loaded == nullptr || !inst->hostScene)
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    auto& selected = inst->loaded->worlds[world];
    if (selected == nullptr)
    {
        std::string error;
        auto created = CreateWorld(world, error);
        if (created == nullptr || !FillWorld(*inst->loaded, *created, true, error))
        {
            std::printf("SPEED_ATOM_SCENE cannot create world %u: %s\n", world, error.c_str());
            return SPEED_ATOM_INTERNAL;
        }
        selected = AZStd::move(created);
    }
    inst->loaded->world = selected.get();
    return SPEED_ATOM_OK;
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_environment_select(void* instance, uint32_t environment)
{
    SceneHost* host = GetSceneHost(instance);
    if (host == nullptr || environment >= SPEED_ATOM_SCENE_MAX_ENVIRONMENTS)
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    host->SelectEnvironment(environment);
    return SPEED_ATOM_OK;
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_probe_viewport_request_frame(void* instance, void* viewport)
{
    if (!IsValidInstance(instance) || !IsValidViewport(static_cast<Instance*>(instance), viewport))
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    auto* inst = static_cast<Instance*>(instance);
    auto* vp = static_cast<Viewport*>(viewport);
    if (!inst->MayCall())
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    ReservedFrameEnd reserved{ *vp, vp->reservedSlot };
    vp->reservedSlot = SPEED_ATOM_PROBE_MAX_SLOTS;
    LoadedState* loaded = inst->loaded;
    if (loaded == nullptr || loaded->d3dDevice == nullptr)
    {
        RecordViewportError(vp, SPEED_ATOM_INTERNAL, "producer instance is not fully initialized");
        return SPEED_ATOM_INTERNAL;
    }
    try
    {
        if (FAILED(loaded->d3dDevice->GetDeviceRemovedReason()) || loaded->rhiDevice->WasDeviceRemoved())
        {
            PrintDred(loaded->d3dDevice);
            RecordViewportError(vp, SPEED_ATOM_DEVICE_REMOVED, "DX12 device removed");
            return SPEED_ATOM_DEVICE_REMOVED;
        }
        if (!vp->visible)
        {
            return SPEED_ATOM_NO_FRAME;
        }
        if (vp->hasPending)
        {
            return SPEED_ATOM_OK;
        }
        if (vp->readyValue == UINT64_MAX)
        {
            RecordViewportError(vp, SPEED_ATOM_INTERNAL, "ready fence value would wrap");
            return SPEED_ATOM_INTERNAL;
        }

        const bool isReserved = reserved.slot != SPEED_ATOM_PROBE_MAX_SLOTS;
        const uint32_t chosenSlot = isReserved ? reserved.slot : FindFreeSlot(*vp);
        if (chosenSlot == SPEED_ATOM_PROBE_MAX_SLOTS)
        {
            ++vp->framesSkipped;
            return SPEED_ATOM_NO_FRAME;
        }

        World& world = *vp->world;
        if (world.view != vp->view)
        {
            world.view = vp->view;
            vp->cameraDirty = true; // shadows follow the camera of the viewport that is drawn
        }
        if (vp->cameraDirty)
        {
            if (!ApplyCamera(*loaded, world, vp->camera, vp->projection, vp->width, vp->height))
            {
                RecordViewportError(vp, SPEED_ATOM_INTERNAL, "camera application failed");
                return SPEED_ATOM_INTERNAL;
            }
            vp->cameraDirty = false;
        }

        ID3D12CommandQueue* atomQueue =
            loaded->dx12Device->GetCommandQueueContext().GetCommandQueue(AZ::RHI::HardwareQueueClass::Graphics).GetPlatformQueue();
        g_timeline.mark(loaded->d3dDevice, atomQueue, "atom_begin");
        world.scene->GetCullingScene()->SetVisibleLayers(vp->layers);
        ApplyMultisampling(*inst);
        const double start = g_profile.enabled ? NowMs() : 0.0;
        world.host.CompileMaterials();
        world.host.UpdateTerrain();
        world.host.StartPendingSkins();
        world.host.UpdateAutoExposure();
        world.host.SelectShadowedLights(world.view->GetCameraTransform().GetTranslation());
        const double beforeTick = g_profile.enabled ? NowMs() : 0.0;
        double beforeSystemTick = beforeTick;
        // When Atom rebuilds the pipeline during a frame, it goes back to the first image. Then the frame is drawn again.
        bool drawn = false;
        for (int attempt = 0; !drawn && attempt < 3; ++attempt)
        {
            SetOutputImage(*vp, chosenSlot);
            SetDepthOutput(*vp, chosenSlot);
            SetHostLight(*vp);
            // The last attempt does without effects, so that the frame is not lost.
            const uint32_t effects = attempt < 2 ? vp->usedEffects : 0;
            SetHostEffects(*vp, effects);
            ApplyPassSettings(*vp, world.hostReady ? &world.host : nullptr); // a rebuilt pipeline starts with the settings of its template
            vp->pipeline->AddToRenderTickOnce();
            // Pump TickBus (queued functions / streamer) and SystemTickBus (RPISystemComponent -> SimulationTick +
            // RenderTick -> FrameUpdate submit; RPISystem -> ImageSystem::Update).
            inst->app->Tick();
            beforeSystemTick = g_profile.enabled ? NowMs() : 0.0;
            inst->app->TickSystem();
            const bool hasEffects = HasHostEffects(*vp, effects);
            drawn = hasEffects && HasOutputImage(*vp, chosenSlot) && HasDepthOutput(*vp, chosenSlot) && HasLightInputs(*vp);
            if (!drawn && effects != 0)
            {
                // The host never sees this attempt, so nothing else would end its pauses.
                ReleaseHostEffects(*vp);
                loaded->rhiDevice->WaitForIdle();
            }
        }
        vp->olderWorldToClip = vp->lastWorldToClip;
        vp->lastWorldToClip = vp->view->GetWorldToClipMatrixWithOffset();
        if (g_profile.enabled)
        {
            g_profile.materials += beforeTick - start;
            g_profile.tick += beforeSystemTick - beforeTick;
            g_profile.systemTick += NowMs() - beforeSystemTick;
            ProfileFrame(*vp->pipeline);
        }
        if (!drawn)
        {
            RecordViewportError(vp, SPEED_ATOM_INTERNAL, "the render pipeline does not keep its output image");
            return SPEED_ATOM_INTERNAL;
        }
        if (FAILED(loaded->d3dDevice->GetDeviceRemovedReason()) || loaded->rhiDevice->WasDeviceRemoved())
        {
            PrintDred(loaded->d3dDevice);
            RecordViewportError(vp, SPEED_ATOM_DEVICE_REMOVED, "DX12 device removed during render");
            return SPEED_ATOM_DEVICE_REMOVED;
        }

        g_timeline.mark(loaded->d3dDevice, atomQueue, "atom_end");
        if (AtomGpuTimeline::is_enabled())
        {
            ProfileGaps(*vp->pipeline, atomQueue);
        }
        const uint64_t newReadyValue = vp->readyValue + 1;
        const HRESULT signalResult = atomQueue != nullptr ? atomQueue->Signal(vp->readyFence.Get(), newReadyValue) : E_FAIL;
        if (FAILED(signalResult))
        {
            RecordViewportError(vp, SPEED_ATOM_DEVICE_REMOVED, "ready fence signal failed");
            return SPEED_ATOM_DEVICE_REMOVED;
        }

        TakeSlot(*vp, chosenSlot, newReadyValue);
        reserved.done = true;
        vp->pendingFrame.slot_index = chosenSlot;
        vp->pendingFrame.reserved = 0;
        vp->pendingFrame.ready_value = newReadyValue;
        vp->hasPending = !isReserved;
        ++vp->framesRendered;
        return SPEED_ATOM_OK;
    }
    catch (...)
    {
        RecordViewportError(vp, SPEED_ATOM_INTERNAL, "internal error while requesting frame");
        return SPEED_ATOM_INTERNAL;
    }
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_probe_viewport_acquire_ready(
    void* instance, void* viewport, SpeedAtomFrame* out_frame)
{
    if (!IsValidInstance(instance) || !IsValidViewport(static_cast<Instance*>(instance), viewport))
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    const auto* inst = static_cast<const Instance*>(instance);
    if (!inst->MayCall())
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    auto* vp = static_cast<Viewport*>(viewport);
    if (out_frame == nullptr)
    {
        RecordViewportError(vp, SPEED_ATOM_INVALID_ARGUMENT, "out_frame must not be NULL");
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    if (!vp->hasPending)
    {
        std::memset(out_frame, 0, sizeof(SpeedAtomFrame));
        return SPEED_ATOM_NO_FRAME;
    }
    *out_frame = vp->pendingFrame;
    out_frame->reserved = 0;
    vp->hasPending = false;
    return SPEED_ATOM_OK;
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_probe_viewport_recycle(
    void* instance, void* viewport, uint32_t slot_index, uint64_t recycle_token)
{
    if (!IsValidInstance(instance) || !IsValidViewport(static_cast<Instance*>(instance), viewport))
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    const auto* inst = static_cast<const Instance*>(instance);
    if (!inst->MayCall())
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    auto* vp = static_cast<Viewport*>(viewport);
    if (slot_index >= vp->slotCount || recycle_token == 0)
    {
        RecordViewportError(vp, SPEED_ATOM_INVALID_ARGUMENT, "recycle arguments invalid (slot_index or token)");
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    if (recycle_token <= vp->lastRecycleToken[slot_index])
    {
        return SPEED_ATOM_OK; // stale/duplicate token: no-op, never regress
    }
    vp->lastRecycleToken[slot_index] = recycle_token;
    return SPEED_ATOM_OK;
}

SPEED_ATOM_PROBE_API SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_probe_viewport_stats(
    void* instance, void* viewport, SpeedAtomProbeStats* out_stats)
{
    if (!IsValidInstance(instance) || !IsValidViewport(static_cast<Instance*>(instance), viewport))
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    const auto* inst = static_cast<const Instance*>(instance);
    if (!inst->MayCall())
    {
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    auto* vp = static_cast<Viewport*>(viewport);
    if (out_stats == nullptr)
    {
        RecordViewportError(vp, SPEED_ATOM_INVALID_ARGUMENT, "out_stats must not be NULL");
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    if (out_stats->struct_size < sizeof(SpeedAtomProbeStats))
    {
        RecordViewportError(vp, SPEED_ATOM_INVALID_ARGUMENT, "out_stats struct_size is shorter than SpeedAtomProbeStats");
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    if (out_stats->abi_version != SPEED_ATOM_PROBE_ABI_VERSION || out_stats->reserved != 0)
    {
        RecordViewportError(vp, SPEED_ATOM_INVALID_ARGUMENT, "out_stats abi_version/reserved invalid");
        return SPEED_ATOM_INVALID_ARGUMENT;
    }
    const uint64_t framesRendered = vp->framesRendered;
    const uint64_t framesSkipped = vp->framesSkipped;
    const uint64_t ringRebuilds = vp->ringRebuilds;
    const uint32_t lastError = vp->lastError;
    char lastErrorText[kLastErrorTextCap];
    std::memcpy(lastErrorText, vp->lastErrorText, kLastErrorTextCap);
    lastErrorText[kLastErrorTextCap - 1] = '\0';
    const size_t lastErrorLength = strnlen(lastErrorText, kLastErrorTextCap - 1);

    std::memset(out_stats, 0, sizeof(SpeedAtomProbeStats));
    out_stats->struct_size = sizeof(SpeedAtomProbeStats);
    out_stats->abi_version = SPEED_ATOM_PROBE_ABI_VERSION;
    out_stats->frames_rendered = framesRendered;
    out_stats->frames_skipped = framesSkipped;
    out_stats->ring_rebuilds = ringRebuilds;
    out_stats->last_error = lastError;
    out_stats->reserved = 0;
    std::memcpy(out_stats->last_error_text, lastErrorText, lastErrorLength);
    out_stats->last_error_text[kLastErrorTextCap - 1] = '\0';
    return SPEED_ATOM_OK;
}

} // extern "C"
