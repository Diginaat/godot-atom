// Host-filled part of the Atom scene: textures, materials, meshes, instances, lights and environment that
// arrive through speed_atom_scene.h. Owned by the producer instance; lives between scene activation and teardown.
#pragma once

#include "../speed_atom_scene.h"

#include <Atom/Feature/CoreLights/DirectionalLightFeatureProcessorInterface.h>
#include <Atom/Feature/CoreLights/DiskLightFeatureProcessorInterface.h>
#include "atom_terrain.h"

#include <Atom/Feature/Decals/DecalFeatureProcessorInterface.h>
#include <Atom/Feature/CoreLights/PointLightFeatureProcessorInterface.h>
#include <Atom/Feature/DisplayMapper/DisplayMapperFeatureProcessorInterface.h>
#include <Atom/Feature/SpecularReflections/SpecularReflectionsFeatureProcessorInterface.h>
#include <Atom/Feature/ImageBasedLights/ImageBasedLightFeatureProcessorInterface.h>
#include <Atom/Feature/Mesh/MeshFeatureProcessorInterface.h>
#include <Atom/Feature/CoreLights/QuadLightFeatureProcessorInterface.h>
#include <Atom/Feature/PostProcess/PostProcessSettingsInterface.h>
#include <Atom/Feature/ReflectionProbe/ReflectionProbeFeatureProcessorInterface.h>
#include <Atom/Feature/SkinnedMesh/SkinnedMeshFeatureProcessorInterface.h>
#include <Atom/Feature/SkinnedMesh/SkinnedMeshInputBuffers.h>
#include <Atom/RPI.Reflect/Model/MorphTargetMetaAsset.h>
#include <Atom/Feature/SkyAtmosphere/SkyAtmosphereFeatureProcessorInterface.h>
#include <Atom/Feature/SkyBox/SkyBoxFeatureProcessorInterface.h>
#include <Atom/Feature/TransformService/TransformServiceFeatureProcessorInterface.h>
#include <Atom/Feature/VolumetricFog/VolumetricFogFeatureProcessorInterface.h>
#include <Atom/RPI.Public/Culling.h>
#include <Atom/RPI.Public/Image/StreamingImage.h>
#include <Atom/RPI.Public/Buffer/Buffer.h>
#include <Atom/RPI.Public/Material/Material.h>
#include <Atom/RPI.Public/Scene.h>
#include <Atom/RPI.Reflect/Material/MaterialAsset.h>
#include <Atom/RPI.Reflect/Model/ModelAsset.h>

#include <AzCore/std/containers/array.h>
#include <AzCore/std/containers/unordered_map.h>
#include <AzCore/std/containers/unordered_set.h>
#include <AzCore/std/containers/vector.h>
#include <AzCore/std/smart_ptr/unique_ptr.h>

#include <RHI/Fence.h>

#include <string>

class SceneHost
{
public:
    using MeshFp = AZ::Render::MeshFeatureProcessorInterface;
    using SkinFp = AZ::Render::SkinnedMeshFeatureProcessorInterface;
    using DirectionalFp = AZ::Render::DirectionalLightFeatureProcessorInterface;
    using PointFp = AZ::Render::PointLightFeatureProcessorInterface;
    using DiskFp = AZ::Render::DiskLightFeatureProcessorInterface;
    using QuadFp = AZ::Render::QuadLightFeatureProcessorInterface;
    using ProbeFp = AZ::Render::ReflectionProbeFeatureProcessorInterface;
    using DecalFp = AZ::Render::DecalFeatureProcessorInterface;

    // What all worlds share. Lives as long as one of them.
    struct Assets;
    static AZStd::shared_ptr<Assets> CreateAssets(std::string& error); // null after an error

    bool Init(AZ::RPI::Scene& scene, const AZStd::shared_ptr<Assets>& assets, std::string& error);
    void Shutdown();

    // Called right before a frame is rendered.
    void CompileMaterials();
    void StartPendingSkins();
    void UpdateAutoExposure();
    // Gives shadows to the point and spot lights that matter most to the camera. Call before every frame.
    void SelectShadowedLights(const AZ::Vector3& cameraPosition);
    void SetShadowCamera(const ::Camera::Configuration& configuration, const AZ::Transform& transform);

    SpeedAtomStatus SetTexture(uint64_t id, const SpeedAtomSceneTexture& texture);
    SpeedAtomStatus SetHostTexture(uint64_t id, const SpeedAtomSceneHostTexture& texture);
    SpeedAtomStatus CreateSharedTexture(uint64_t id, uint32_t format, uint32_t width, uint32_t height, uint64_t& handle);
    void RemoveTexture(uint64_t id);
    SpeedAtomStatus SetShader(uint64_t id, const SpeedAtomSceneShader* shaders, uint32_t shaderCount);
    void RemoveShader(uint64_t id);
    SpeedAtomStatus SetShaderGlobals(float time, const void* values, uint32_t valuesSize);
    SpeedAtomStatus SetCompilingInBackground(bool enabled);
    SpeedAtomStatus SetMaterial(uint64_t id, const SpeedAtomSceneMaterial& material);
    SpeedAtomStatus SetTypedMaterial(uint64_t id, const SpeedAtomSceneTypedMaterial& material);
    void RemoveMaterial(uint64_t id);
    SpeedAtomStatus SetMesh(uint64_t id, const SpeedAtomSceneSurface* surfaces, uint32_t surfaceCount);
    void RemoveMesh(uint64_t id);
    SpeedAtomStatus SetInstance(uint64_t id, const SpeedAtomSceneInstance& object);
    SpeedAtomStatus SetInstanceTransform(uint64_t id, const float transform[12]);
    SpeedAtomStatus SetInstanceTransforms(uint32_t count, const uint64_t* ids, const float* transforms);
    SpeedAtomStatus SetInstancePose(uint64_t id, const SpeedAtomScenePose& pose);
    SpeedAtomStatus SetCopies(uint64_t id, const SpeedAtomSceneCopies& copies);
    SpeedAtomStatus CreateCopyImage(uint32_t height, uint64_t& handle);
    SpeedAtomStatus UseCopyImage();
    SpeedAtomStatus SetGpuCopies(uint64_t id, const SpeedAtomSceneGpuCopies& copies);
    SpeedAtomStatus SetInstanceVisible(uint64_t id, bool visible);
    void RemoveInstance(uint64_t id);
    void SetLodThreshold(float threshold) { m_lodThreshold = threshold; }
    float GetLodThreshold() const { return m_lodThreshold; }
    SpeedAtomStatus SetLight(uint64_t id, const SpeedAtomSceneLight& light);
    void RemoveLight(uint64_t id);
    SpeedAtomStatus SetDecal(uint64_t id, const SpeedAtomSceneDecal& decal);
    void RemoveDecal(uint64_t id);
    SpeedAtomStatus SetTerrain(const SpeedAtomSceneTerrain* terrain);
    SpeedAtomStatus SetTerrainRegion(int32_t x, int32_t z, const SpeedAtomSceneTerrainRegion* region);
    // Called right before a frame is rendered, after the materials are compiled.
    void UpdateTerrain();
    void SelectEnvironment(uint32_t index);
    SpeedAtomStatus SetEnvironment(const SpeedAtomSceneEnvironment& environment);
    SpeedAtomStatus SetPostEffects(const SpeedAtomScenePostEffects& effects);
    SpeedAtomStatus SetVolumetricFog(const SpeedAtomSceneVolumetricFog& fog);
    SpeedAtomStatus SetAtmosphere(const SpeedAtomSceneAtmosphere& atmosphere);
    SpeedAtomStatus CreateAtmosphereImage(uint64_t& handle);
    SpeedAtomStatus CreateSky(SpeedAtomSceneSkyImages& images);
    SpeedAtomStatus CreateProbeImage(uint64_t id, uint32_t size, uint64_t& handle);
    SpeedAtomStatus SetProbe(uint64_t id, const SpeedAtomSceneReflectionProbe& probe);
    void RemoveProbe(uint64_t id);
    SpeedAtomStatus GetImageFence(uint64_t& handle);
    SpeedAtomStatus ImagesWritten(uint64_t fenceValue);
    // Whether a material has a shader that reads the image, depth or normals of the opaque objects.
    bool ReadsScreen() const;
    // Whether there are materials with Atom's Enhanced lighting, and with subsurface scattering.
    bool HasEnhancedMaterials() const;
    bool HasSubsurfaceMaterials() const;
    // For the selected environment.
    bool UsesAutoExposure() const;
    bool HasProbes() const { return !m_probes.empty(); }

private:
    // A buffer that shaders find by its bindless index.
    struct HostBuffer
    {
        AZ::Data::Instance<AZ::RPI::Buffer> buffer;
        AZ::RHI::Ptr<AZ::RHI::BufferView> view;
        AZStd::vector<uint8_t> contents;

        bool Set(const AZStd::vector<uint8_t>& bytes);
        uint32_t GetIndex() const;
    };

    struct MaterialEntry
    {
        AZ::Data::Instance<AZ::RPI::Material> material;
        // Changing one of these selects other shaders or pipeline states, so it needs a new material.
        uint32_t flags = 0;
        uint32_t opacityMode = 0;
        uint64_t shader = 0;
        AZStd::string type; // For one of Atom's own types, see SetTypedMaterial.
        // For a shader of the host.
        HostBuffer values;
        AZStd::vector<AZ::Data::Instance<AZ::RPI::Image>> images;
    };

    using HostShaders = AZStd::unordered_map<AZStd::string, AZ::Data::Asset<AZ::RPI::ShaderAsset>>;

    struct MeshEntry
    {
        AZ::Data::Asset<AZ::RPI::ModelAsset> model;
        AZ::Data::Asset<AZ::RPI::ModelAsset> mirrored; // created when an instance first needs it
        AZStd::array<float, AZ::RPI::Cullable::MaxLodCount> lodErrors = {}; // of the model's lods; the first is the full mesh
        // Inputs of the skinning shader for both models, created when an instance first needs them.
        AZStd::intrusive_ptr<AZ::Render::SkinnedMeshInputBuffers> skinInputs;
        AZStd::intrusive_ptr<AZ::Render::SkinnedMeshInputBuffers> mirroredSkinInputs;
        bool deformable = false; // has bones or blend shapes
        uint32_t boneLimit = 0; // above every bone index that is used
        uint32_t shapeCount = 0;
        // The blend shapes of the surfaces, and for each of these the index of its weight.
        AZStd::vector<AZ::RPI::MorphTargetMetaAsset::MorphTarget> shapes;
        AZStd::vector<uint32_t> shapeIndices;
        AZ::RPI::BufferAssetView shapeDeltas;
        AZ::RPI::BufferAssetView mirroredShapeDeltas;
        uint32_t surfaceCount = 0;
        uint64_t version = 0;
    };

    // The vertices of one instance with a skeleton or blend shapes, computed by Atom from the mesh and the pose.
    struct Skin
    {
        AZStd::vector<float> matrices; // the first one is an identity matrix, for surfaces without bones
        AZStd::vector<float> shapeWeights;
        uint32_t boneLimit = 0; // of the mesh
        AZStd::vector<uint32_t> targetShapes; // the shapeIndices of the mesh
        AZStd::vector<float> targetWeights; // the weights that belong to these
        AZ::Aabb bounds = AZ::Aabb::CreateNull();
        AZStd::intrusive_ptr<AZ::Render::SkinnedMeshInputBuffers> inputs;
        AZStd::intrusive_ptr<AZ::Render::SkinnedMeshInstance> output;
        SkinFp::SkinnedMeshHandle handle; // invalid until the first frame with a render pipeline
    };

    struct InstanceEntry
    {
        AZStd::unique_ptr<Skin> skin;
        MeshFp::MeshHandle handle;
        uint64_t mesh = 0;
        uint64_t meshVersion = 0;
        bool mirrored = false;
        float lodBias = 1.0f;
        uint32_t layers = 1;
        uint32_t flags = 0; // SPEED_ATOM_INSTANCE_*
        uint32_t shaderData = 0;
        float rangeEnd = 0.0f;
        bool visible = true; // as asked by the host
        bool drawable = true; // false while the transform has no volume
        AZStd::vector<uint64_t> materials;
        float transform[12] = {};
        // Only with SPEED_ATOM_INSTANCE_GPU_COPIES.
        uint32_t firstCopy = 0;
        uint32_t copyCount = 0;
        AZ::Aabb copyBounds = AZ::Aabb::CreateNull();
    };

    struct CopiesEntry
    {
        AZStd::vector<InstanceEntry> copies;
        bool visible = true;
    };

    struct LightEntry
    {
        uint32_t type = SPEED_ATOM_LIGHT_DIRECTIONAL;
        DirectionalFp::LightHandle directional;
        PointFp::LightHandle point;
        DiskFp::LightHandle disk;
        QuadFp::LightHandle quad;
        uint32_t cascadeCount = 0;
        bool shadow = false; // for a sun: whether it asks for one
        SpeedAtomSceneLight light = {}; // as asked by the host; a point or spot light only gets its shadow when it is important enough
    };

    // Owns the NT handle with which the host opens an image or fence.
    struct SharedHandle
    {
        void* value = nullptr;

        SharedHandle() = default;
        SharedHandle(SharedHandle&& other) noexcept : value(other.value) { other.value = nullptr; }
        SharedHandle& operator=(SharedHandle&& other) noexcept;
        ~SharedHandle();
        uint64_t ForHost() const { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(value)); }
    };

    // An image that the host reads or writes on the GPU.
    struct SharedImage
    {
        AZ::Data::Instance<AZ::RPI::Image> image; // null when it could not be created
        SharedHandle handle;
    };

    struct ImageFence
    {
        AZ::DX12::Fence written;
        SharedHandle handle;

        ~ImageFence() { written.Shutdown(); }
    };

    struct Sky
    {
        SharedImage background;
        SharedImage specular;
        SharedImage diffuse;
    };

    // What belongs to one of the environments of the host.
    struct EnvironmentEntry
    {
        struct ColorImage
        {
            float color[3] = {};
            AZ::Data::Instance<AZ::RPI::Image> image; // null until it is needed
        };

        AZStd::unique_ptr<Sky> sky; // null until the host asks for the images
        SharedImage atmosphere; // the same
        ColorImage colors[3]; // background, ambient and reflection
        float autoExposureSpeed = 0.0f; // 0 = off
        uint32_t autoExposureJumpFrames = 0;
    };

    struct ProbeEntry
    {
        SharedImage image;
        AZ::Render::ReflectionProbeHandle handle = AZ::Render::ReflectionProbeHandle::CreateNull(); // until the first set
    };

    struct DecalEntry
    {
        DecalFp::DecalHandle handle;
        AZStd::array<AZ::Data::Instance<AZ::RPI::Image>, 4> images; // that the shader reads
    };

    static SharedImage CreateSharedImage(const char* name, const AZ::RHI::ImageDescriptor& descriptor, const AZ::RHI::ImageViewDescriptor& view);
    static SharedImage CreateSharedCubemap(const char* name, uint32_t size, uint16_t mips);
    void UpdateShadowedSun();
    void ApplyLocalLight(LightEntry& entry);
    void ReleaseLocalLight(LightEntry& entry);
    void SetLocalShadow(LightEntry& entry, bool shadow);
    AZ::Data::Instance<AZ::RPI::Material> FindMaterial(uint64_t id) const;
    bool HasMatchingMesh(const InstanceEntry& entry) const;
    AZ::Data::Instance<AZ::RPI::Material> CopySimilarMaterial(const SpeedAtomSceneMaterial& desc) const;
    // Null when the type cannot be loaded.
    AZ::Data::Asset<AZ::RPI::MaterialAsset> GetTypedMaterial(const char* type);
    void SetTypedProperties(AZ::RPI::Material& material, const SpeedAtomSceneTypedMaterial& desc);
    // Lets the users of a material and the next frame know that it has changed.
    void FinishMaterial(uint64_t id, const MaterialEntry& entry, bool isNew, bool replaced, bool isCutout);
    AZ::Data::Instance<AZ::RPI::Image> FindTexture(uint64_t id) const;
    void ApplyMaterialProperties(AZ::RPI::Material& material, const SpeedAtomSceneMaterial& desc);
    bool ApplyHostShader(MaterialEntry& entry, const SpeedAtomSceneMaterial& desc);
    AZ::Render::CustomMaterialMap MakeMaterialMap(const InstanceEntry& entry) const;
    SpeedAtomStatus RefreshInstance(InstanceEntry& entry);
    SpeedAtomStatus CheckInstance(const SpeedAtomSceneInstance& object) const;
    SpeedAtomStatus UpdateInstance(InstanceEntry& entry, const SpeedAtomSceneInstance& object, const AZStd::vector<uint64_t>& materials, const float transform[12]);
    template<typename Function>
    void ForEachInstance(Function&& function);
    void UpdateMaterialUsers(uint64_t material, bool replaced);
    SpeedAtomStatus UpdateMeshUsers(uint64_t mesh);
    AZ::Data::Asset<AZ::RPI::ModelAsset> CreateSkinnedModel(Skin& skin, MeshEntry& mesh, bool mirrored);
    void SetPose(Skin& skin, const SpeedAtomScenePose& pose);
    static bool HasSizeOf(const Skin& skin, const SpeedAtomScenePose& pose);
    AZStd::vector<float> PoseMatrices(const InstanceEntry& entry) const;
    void ApplyPose(InstanceEntry& entry);
    void ApplyShapeWeights(Skin& skin);
    void ReleaseInstanceMesh(InstanceEntry& entry);
    void ApplyLods(const InstanceEntry& entry, const MeshEntry& mesh);
    void ApplyTransform(InstanceEntry& entry);
    void ApplyGpuCopies(InstanceEntry& entry);
    void ReleaseLight(LightEntry& entry);

    AZ::RPI::Scene* m_scene = nullptr;
    MeshFp* m_meshFp = nullptr;
    AZ::Render::TransformServiceFeatureProcessorInterface* m_transformFp = nullptr;
    SkinFp* m_skinFp = nullptr;
    bool m_hasPendingSkins = false;
    DirectionalFp* m_directionalFp = nullptr;
    PointFp* m_pointFp = nullptr;
    DiskFp* m_diskFp = nullptr;
    QuadFp* m_quadFp = nullptr;
    AZ::Render::ImageBasedLightFeatureProcessorInterface* m_iblFp = nullptr;
    AZ::Render::SkyBoxFeatureProcessorInterface* m_skyFp = nullptr;
    AZ::Render::DisplayMapperFeatureProcessorInterface* m_displayMapperFp = nullptr;
    AZ::Render::SpecularReflectionsFeatureProcessorInterface* m_reflectionsFp = nullptr;
    ProbeFp* m_probeFp = nullptr;
    DecalFp* m_decalFp = nullptr;
    AZ::Render::VolumetricFogFeatureProcessorInterface* m_fogFp = nullptr;
    AZ::Render::SkyAtmosphereFeatureProcessorInterface* m_atmosphereFp = nullptr;
    AZ::Render::PostProcessSettingsInterface* m_postSettings = nullptr;
    AZStd::array<EnvironmentEntry, SPEED_ATOM_SCENE_MAX_ENVIRONMENTS> m_environments;
    uint32_t m_environment = 0; // the selected one
    SharedImage m_newCopyImage; // until the host has written it
    SharedImage m_copyImage;

    AZStd::shared_ptr<Assets> m_assets;
    float m_shaderTime = 0.0f; // of the last frame of this world
    AZStd::unordered_map<uint64_t, InstanceEntry> m_instances;
    AZStd::unordered_map<uint64_t, CopiesEntry> m_copies;
    AZStd::unordered_map<uint64_t, LightEntry> m_lights;
    AZStd::unordered_map<uint64_t, ProbeEntry> m_probes;
    AZStd::unordered_map<uint64_t, DecalEntry> m_decals;
    AZStd::unique_ptr<HostTerrain> m_terrain;
    DirectionalFp::LightHandle m_shadowedSun; // Atom has shadows for one
    // Lights with a shadow that nobody uses now. Adding or removing a shadow makes Atom rebuild the draw data of the whole
    // scene, so these are kept for the next light that needs one.
    AZStd::vector<PointFp::LightHandle> m_freeShadowedPoints;
    AZStd::vector<DiskFp::LightHandle> m_freeShadowedDisks;
    float m_lodThreshold = 1.0f / 1920.0f;
};

struct SceneHost::Assets
{
    AZStd::vector<SceneHost*> hosts; // that use this

    AZ::Data::Asset<AZ::RPI::MaterialAsset> baseMaterial;
    AZ::Data::Asset<AZ::RPI::MaterialAsset> hostShaderMaterial;
    AZ::Data::Asset<AZ::RPI::MaterialAsset> enhancedHostShaderMaterial;
    AZ::Data::Instance<AZ::RPI::Material> defaultMaterial;
    uint32_t screenReaders = 0; // materials with SPEED_ATOM_MATERIAL_READS_SCREEN
    uint32_t enhancedMaterials = 0; // and those with one of SPEED_ATOM_MATERIAL_ENHANCED
    uint32_t subsurfaceMaterials = 0; // and with SPEED_ATOM_MATERIAL_SUBSURFACE

    void CountFlags(uint32_t flags, bool added);
    // The material that all materials with a shader start with.
    const AZ::Data::Asset<AZ::RPI::MaterialAsset>& GetHostShaderMaterial(bool isEnhanced) const
    {
        return isEnhanced ? enhancedHostShaderMaterial : hostShaderMaterial;
    }
    AZStd::unordered_map<uint64_t, HostShaders> shaders;
    HostBuffer shaderGlobals;
    AZStd::unordered_map<uint64_t, AZ::Data::Instance<AZ::RPI::Image>> textures;
    AZStd::unordered_map<uint64_t, MaterialEntry> materials;
    // For each shader of the host (0 without one), a material for each combination of flags and opacity mode. See CopySimilarMaterial.
    AZStd::unordered_map<uint64_t, AZStd::unordered_map<uint64_t, uint64_t>> similarMaterials;
    // A material with the defaults of each used type of Atom, by the path of the type.
    AZStd::unordered_map<AZStd::string, AZ::Data::Asset<AZ::RPI::MaterialAsset>> typedMaterials;
    AZStd::unordered_set<uint64_t> missingMaterials; // used by an instance before they exist
    AZStd::unordered_map<uint64_t, MeshEntry> meshes;
    uint64_t nextMeshVersion = 1;
    AZStd::vector<AZ::Data::Instance<AZ::RPI::Material>> pendingCompile;
    AZStd::unique_ptr<ImageFence> imageFence; // null until the host asks for it
    SharedHandle newTextureHandle; // until the host has opened it
};

// Implemented by the producer: the scene of a valid instance on its owner thread, else null.
SceneHost* GetSceneHost(void* instance);
