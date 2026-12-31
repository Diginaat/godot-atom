#pragma once

#include "../speed_atom_scene.h"

#include <Atom/RPI.Public/Material/Material.h>
#include <Atom/RPI.Public/Scene.h>

#include <AzCore/std/containers/unordered_map.h>
#include <AzCore/std/containers/vector.h>
#include <AzCore/std/smart_ptr/unique_ptr.h>
#include <AzFramework/Terrain/TerrainDataRequestBus.h>

#include <TerrainRenderer/TerrainAreaMaterialRequestBus.h>
#include <TerrainRenderer/TerrainMacroMaterialBus.h>

namespace Terrain
{
    class TerrainFeatureProcessor;
}

// Gives the terrain of the host to the renderer of O3DE's Terrain gem, in the place of O3DE's own terrain system.
class HostTerrain final
    : private AzFramework::Terrain::TerrainDataRequestBus::Handler
    , private Terrain::TerrainAreaMaterialRequestBus::Handler
{
public:
    using Material = AZ::Data::Instance<AZ::RPI::Material>;
    using Image = AZ::Data::Instance<AZ::RPI::Image>;

    // Null when another scene already has a terrain, or when Atom's files for it are missing.
    static AZStd::unique_ptr<HostTerrain> Create(AZ::RPI::Scene& scene);
    ~HostTerrain();

    static bool IsValid(const SpeedAtomSceneTerrain& description);
    // Whether it needs new regions.
    bool IsSameGrid(const SpeedAtomSceneTerrain& description) const;
    void Set(const SpeedAtomSceneTerrain& description);
    const AZStd::vector<uint64_t>& GetLayers() const { return m_layerIds; }

    bool SetRegion(int32_t x, int32_t z, const SpeedAtomSceneTerrainRegion& region, const Image& color, const Image& normal);
    void RemoveRegion(int32_t x, int32_t z);

    // Call before every frame, with a material for each layer.
    void UpdateLayers(const AZStd::vector<Material>& materials);

private:
    using Mask = AzFramework::Terrain::TerrainDataNotifications::TerrainDataChangedMask;

    struct ColorLayer; // The color texture of a region.

    struct Region
    {
        AZStd::vector<float> heights;
        AZStd::vector<uint8_t> layers;
        AZStd::unique_ptr<ColorLayer> color;
    };

    struct Point
    {
        float height = 0.0f;
        const uint8_t* layers = nullptr; // null where there is no ground
    };

    explicit HostTerrain(AZ::RPI::Scene& scene);

    const Region* FindRegion(int32_t x, int32_t z) const;
    Point GetPoint(int32_t x, int32_t z) const;
    Point GetPoint(float worldX, float worldY) const;
    AZ::Aabb GetBounds(int32_t firstX, int32_t firstZ, int32_t lastX, int32_t lastZ) const;
    void UpdateArea();
    void Notify(const AZ::Aabb& bounds, Mask changed);
    void FillPoint(const Point& point, AzFramework::SurfaceData::SurfacePoint& result) const;
    void QueryRows(const AzFramework::Terrain::TerrainQueryRegion& region, size_t firstRow, size_t lastRow,
        const AzFramework::Terrain::SurfacePointRegionFillCallback& callback) const;

    // AzFramework::Terrain::TerrainDataRequests
    float GetTerrainHeightQueryResolution() const override { return m_spacing; }
    void SetTerrainHeightQueryResolution(float) override {}
    float GetTerrainSurfaceDataQueryResolution() const override { return m_spacing; }
    void SetTerrainSurfaceDataQueryResolution(float) override {}
    AZ::Aabb GetTerrainAabb() const override { return m_area; }
    AzFramework::Terrain::FloatRange GetTerrainHeightBounds() const override { return m_heights; }
    void SetTerrainHeightBounds(const AzFramework::Terrain::FloatRange&) override {}
    bool TerrainAreaExistsInBounds(const AZ::Aabb& bounds) const override;
    float GetHeight(const AZ::Vector3& position, Sampler sampler, bool* exists) const override;
    float GetHeightFromVector2(const AZ::Vector2& position, Sampler sampler, bool* exists) const override;
    float GetHeightFromFloats(float x, float y, Sampler sampler, bool* exists) const override;
    bool GetIsHole(const AZ::Vector3& position, Sampler sampler) const override;
    bool GetIsHoleFromVector2(const AZ::Vector2& position, Sampler sampler) const override;
    bool GetIsHoleFromFloats(float x, float y, Sampler sampler) const override;
    AZ::Vector3 GetNormal(const AZ::Vector3& position, Sampler sampler, bool* exists) const override;
    AZ::Vector3 GetNormalFromVector2(const AZ::Vector2& position, Sampler sampler, bool* exists) const override;
    AZ::Vector3 GetNormalFromFloats(float x, float y, Sampler sampler, bool* exists) const override;
    AzFramework::SurfaceData::SurfaceTagWeight GetMaxSurfaceWeight(const AZ::Vector3& position, Sampler sampler, bool* exists) const override;
    AzFramework::SurfaceData::SurfaceTagWeight GetMaxSurfaceWeightFromVector2(
        const AZ::Vector2& position, Sampler sampler, bool* exists) const override;
    AzFramework::SurfaceData::SurfaceTagWeight GetMaxSurfaceWeightFromFloats(float x, float y, Sampler sampler, bool* exists) const override;
    void GetSurfaceWeights(const AZ::Vector3& position, AzFramework::SurfaceData::SurfaceTagWeightList& weights, Sampler sampler,
        bool* exists) const override;
    void GetSurfaceWeightsFromVector2(const AZ::Vector2& position, AzFramework::SurfaceData::SurfaceTagWeightList& weights, Sampler sampler,
        bool* exists) const override;
    void GetSurfaceWeightsFromFloats(float x, float y, AzFramework::SurfaceData::SurfaceTagWeightList& weights, Sampler sampler,
        bool* exists) const override;
    const char* GetMaxSurfaceName(const AZ::Vector3&, Sampler, bool*) const override { return nullptr; }
    void GetSurfacePoint(const AZ::Vector3& position, AzFramework::SurfaceData::SurfacePoint& result, Sampler sampler, bool* exists) const override;
    void GetSurfacePointFromVector2(
        const AZ::Vector2& position, AzFramework::SurfaceData::SurfacePoint& result, Sampler sampler, bool* exists) const override;
    void GetSurfacePointFromFloats(float x, float y, AzFramework::SurfaceData::SurfacePoint& result, Sampler sampler, bool* exists) const override;
    void QueryList(const AZStd::span<const AZ::Vector3>& positions, TerrainDataMask mask,
        AzFramework::Terrain::SurfacePointListFillCallback callback, Sampler sampler) const override;
    void QueryListOfVector2(const AZStd::span<const AZ::Vector2>& positions, TerrainDataMask mask,
        AzFramework::Terrain::SurfacePointListFillCallback callback, Sampler sampler) const override;
    void QueryRegion(const AzFramework::Terrain::TerrainQueryRegion& region, TerrainDataMask mask,
        AzFramework::Terrain::SurfacePointRegionFillCallback callback, Sampler sampler) const override;
    AzFramework::EntityContextId GetTerrainRaycastEntityContextId() const override { return AzFramework::EntityContextId::CreateNull(); }
    AzFramework::RenderGeometry::RayResult GetClosestIntersection(const AzFramework::RenderGeometry::RayRequest&) const override { return {}; }
    // These are finished when they return.
    AZStd::shared_ptr<AzFramework::Terrain::TerrainJobContext> QueryListAsync(const AZStd::span<const AZ::Vector3>& positions,
        TerrainDataMask mask, AzFramework::Terrain::SurfacePointListFillCallback callback, Sampler sampler,
        AZStd::shared_ptr<AzFramework::Terrain::QueryAsyncParams> parameters) const override;
    AZStd::shared_ptr<AzFramework::Terrain::TerrainJobContext> QueryListOfVector2Async(const AZStd::span<const AZ::Vector2>& positions,
        TerrainDataMask mask, AzFramework::Terrain::SurfacePointListFillCallback callback, Sampler sampler,
        AZStd::shared_ptr<AzFramework::Terrain::QueryAsyncParams> parameters) const override;
    AZStd::shared_ptr<AzFramework::Terrain::TerrainJobContext> QueryRegionAsync(const AzFramework::Terrain::TerrainQueryRegion& region,
        TerrainDataMask mask, AzFramework::Terrain::SurfacePointRegionFillCallback callback, Sampler sampler,
        AZStd::shared_ptr<AzFramework::Terrain::QueryAsyncParams> parameters) const override;

    // Terrain::TerrainAreaMaterialRequests
    const AZ::Aabb& GetTerrainSurfaceMaterialRegion() const override { return m_area; }
    const AZStd::vector<Terrain::TerrainSurfaceMaterialMapping>& GetSurfaceMaterialMappings() const override { return m_layers; }
    const Terrain::TerrainSurfaceMaterialMapping& GetDefaultMaterial() const override { return m_defaultLayer; }

    AZ::RPI::Scene& m_scene;
    Terrain::TerrainFeatureProcessor* m_processor = nullptr;

    int32_t m_regionSize = 0;
    float m_spacing = 1.0f;
    float m_inverseSpacing = 1.0f;
    uint32_t m_flags = 0;
    AzFramework::Terrain::FloatRange m_heights;
    AZ::Aabb m_area = AZ::Aabb::CreateNull(); // around all regions
    AZStd::unordered_map<uint64_t, Region> m_regions;

    AZStd::vector<uint64_t> m_layerIds;
    AZStd::vector<Terrain::TerrainSurfaceMaterialMapping> m_layers;
    AZStd::vector<size_t> m_layerChanges; // the state of each material when the renderer last read it
    bool m_readLayersAgain = false;
    Terrain::TerrainSurfaceMaterialMapping m_defaultLayer;
};
