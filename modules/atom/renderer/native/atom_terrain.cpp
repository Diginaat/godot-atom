#include "atom_terrain.h"

#include <Atom/RPI.Public/FeatureProcessorFactory.h>

#include <AzCore/Component/ComponentApplicationBus.h>
#include <AzCore/Jobs/JobCompletion.h>
#include <AzCore/Jobs/JobFunction.h>
#include <AzCore/Serialization/SerializeContext.h>

#include <TerrainRenderer/TerrainFeatureProcessor.h>

#include <algorithm>
#include <cmath>

using namespace AZ;
using AzFramework::SurfaceData::SurfacePoint;
using AzFramework::SurfaceData::SurfaceTagWeight;
using AzFramework::SurfaceData::SurfaceTagWeightList;
using AzFramework::Terrain::TerrainDataNotificationBus;
using AzFramework::Terrain::TerrainDataRequestBus;
using AzFramework::Terrain::TerrainQueryRegion;
using Terrain::TerrainAreaMaterialNotificationBus;
using Terrain::TerrainAreaMaterialRequestBus;
using Terrain::TerrainFeatureProcessor;
using Terrain::TerrainMacroMaterialNotificationBus;
using Terrain::TerrainMacroMaterialRequestBus;

namespace
{
    const EntityId kTerrainId(1);
    constexpr uint8_t kGround[4] = { 0, 0, 0, 0 };
    constexpr size_t kRowsPerJob = 32;
    constexpr uint32_t kMinRegionSize = 16;
    constexpr uint32_t kMaxRegionSize = 2048;

    // Rounds down, also below zero.
    int32_t Divide(int32_t value, int32_t size)
    {
        return value >= 0 ? value / size : -((size - 1 - value) / size);
    }

    uint64_t GetKey(int32_t x, int32_t z)
    {
        return (uint64_t(uint32_t(x)) << 32) | uint32_t(z);
    }

    SurfaceData::SurfaceTag GetTag(size_t layer)
    {
        return SurfaceData::SurfaceTag(Crc32(uint32_t(layer) + 1));
    }

    bool IsPositive(float value)
    {
        return std::isfinite(value) && value > 0.0f;
    }
} // namespace

struct HostTerrain::ColorLayer final
    : private TerrainMacroMaterialRequestBus::Handler
{
    ColorLayer(uint64_t key, const Aabb& bounds, const Image& color, const Image& normal)
    {
        m_data.m_entityId = EntityId(key + 1);
        m_data.m_bounds = bounds;
        m_data.m_normalFactor = 1.0f;
        m_data.m_colorImage = color;
        m_data.m_normalImage = normal;
        TerrainMacroMaterialRequestBus::Handler::BusConnect(m_data.m_entityId);
        TerrainMacroMaterialNotificationBus::Broadcast(
            &TerrainMacroMaterialNotificationBus::Events::OnTerrainMacroMaterialCreated, m_data.m_entityId, m_data);
    }

    ~ColorLayer()
    {
        TerrainMacroMaterialRequestBus::Handler::BusDisconnect();
        TerrainMacroMaterialNotificationBus::Broadcast(
            &TerrainMacroMaterialNotificationBus::Events::OnTerrainMacroMaterialDestroyed, m_data.m_entityId);
    }

    void Set(const Image& color, const Image& normal)
    {
        if (color == m_data.m_colorImage && normal == m_data.m_normalImage)
        {
            return;
        }
        m_data.m_colorImage = color;
        m_data.m_normalImage = normal;
        TerrainMacroMaterialNotificationBus::Broadcast(
            &TerrainMacroMaterialNotificationBus::Events::OnTerrainMacroMaterialChanged, m_data.m_entityId, m_data);
    }

private:
    Terrain::MacroMaterialData GetTerrainMacroMaterialData() override
    {
        return m_data;
    }

    Terrain::MacroMaterialData m_data;
};

AZStd::unique_ptr<HostTerrain> HostTerrain::Create(RPI::Scene& scene)
{
    if (TerrainDataRequestBus::HasHandlers())
    {
        return nullptr;
    }
    SerializeContext* types = nullptr;
    ComponentApplicationBus::BroadcastResult(types, &ComponentApplicationBus::Events::GetSerializeContext);
    if (types && !types->FindClassData(azrtti_typeid<TerrainFeatureProcessor>()))
    {
        // The module of O3DE's gem does this, which is not used here.
        TerrainFeatureProcessor::Reflect(types);
        RPI::FeatureProcessorFactory::Get()->RegisterFeatureProcessor<TerrainFeatureProcessor>();
    }
    AZStd::unique_ptr<HostTerrain> terrain(new HostTerrain(scene));
    return terrain->m_processor ? AZStd::move(terrain) : nullptr;
}

HostTerrain::HostTerrain(RPI::Scene& scene)
    : m_scene(scene)
{
    // Before the renderer asks for them.
    TerrainDataRequestBus::Handler::BusConnect();
    TerrainAreaMaterialRequestBus::Handler::BusConnect(kTerrainId);
    m_processor = scene.EnableFeatureProcessor<TerrainFeatureProcessor>();
}

HostTerrain::~HostTerrain()
{
    m_regions.clear();
    if (m_processor)
    {
        m_scene.DisableFeatureProcessor<TerrainFeatureProcessor>();
    }
    TerrainAreaMaterialRequestBus::Handler::BusDisconnect();
    TerrainDataRequestBus::Handler::BusDisconnect();
}

bool HostTerrain::IsValid(const SpeedAtomSceneTerrain& description)
{
    const uint32_t size = description.region_size;
    return size >= kMinRegionSize && size <= kMaxRegionSize && (size & (size - 1)) == 0 && IsPositive(description.spacing) &&
        std::isfinite(description.min_height) && std::isfinite(description.max_height) && description.max_height > description.min_height &&
        IsPositive(description.distance) && IsPositive(description.detail_distance) && IsPositive(description.layer_distance) &&
        std::isfinite(description.layer_fade) && description.layer_fade >= 0.0f && IsPositive(description.layer_scale) &&
        description.layer_count <= SPEED_ATOM_SCENE_MAX_TERRAIN_LAYERS && (description.layer_count == 0 || description.layers != nullptr);
}

bool HostTerrain::IsSameGrid(const SpeedAtomSceneTerrain& description) const
{
    return m_regionSize == int32_t(description.region_size) && m_spacing == description.spacing;
}

void HostTerrain::Set(const SpeedAtomSceneTerrain& description)
{
    const bool readsPoints = !IsSameGrid(description) || m_heights.m_min != description.min_height || m_heights.m_max != description.max_height;
    if (!IsSameGrid(description))
    {
        m_regions.clear();
        m_regionSize = int32_t(description.region_size);
        m_spacing = description.spacing;
        m_inverseSpacing = 1.0f / m_spacing;
        UpdateArea();
    }
    m_heights = { description.min_height, description.max_height };
    m_layerIds.assign(description.layers, description.layers + description.layer_count);

    Terrain::MeshConfiguration mesh;
    mesh.m_renderDistance = AZStd::max(description.distance, description.detail_distance);
    mesh.m_firstLodDistance = description.detail_distance;
    mesh.m_clodDistance = description.detail_distance / 8.0f;
    m_processor->SetMeshConfiguration(mesh);

    Terrain::DetailMaterialConfiguration detail;
    detail.m_renderDistance = description.layer_distance;
    detail.m_fadeDistance = AZStd::min(description.layer_fade, description.layer_distance);
    detail.m_scale = description.layer_scale;
    detail.m_useHeightBasedBlending = (description.flags & SPEED_ATOM_TERRAIN_HEIGHT_BLENDING) != 0;
    detail.m_blendWithMacroMaterials = (description.flags & SPEED_ATOM_TERRAIN_TINT) != 0;
    m_processor->SetDetailMaterialConfiguration(detail);
    m_readLayersAgain = m_readLayersAgain || ((m_flags ^ description.flags) & SPEED_ATOM_TERRAIN_TINT) != 0;
    m_flags = description.flags;
    m_processor->SetVisible((m_flags & SPEED_ATOM_TERRAIN_HIDDEN) == 0);
    if (readsPoints)
    {
        Notify(m_area, Mask::Settings | Mask::HeightData | Mask::SurfaceData);
    }
}

bool HostTerrain::SetRegion(int32_t x, int32_t z, const SpeedAtomSceneTerrainRegion& region, const Image& color, const Image& normal)
{
    const uint64_t key = GetKey(x, z);
    const size_t count = size_t(m_regionSize) * size_t(m_regionSize);
    const auto found = m_regions.find(key);
    const bool isNew = found == m_regions.end();
    const uint32_t size = uint32_t(m_regionSize);
    if (size == 0 || (isNew && (region.heights == nullptr || region.layers == nullptr)) || region.first_x > size || region.first_z > size ||
        region.count_x > size - region.first_x || region.count_z > size - region.first_z)
    {
        return false;
    }
    Region& target = m_regions[key];
    Mask changed = Mask::None;
    if (region.heights != nullptr)
    {
        target.heights.assign(region.heights, region.heights + count);
        changed |= Mask::HeightData;
    }
    if (region.layers != nullptr)
    {
        target.layers.assign(region.layers, region.layers + count * 4);
        changed |= Mask::HeightData | Mask::SurfaceData; // the holes belong to the heights
    }
    const int32_t startX = x * m_regionSize;
    const int32_t startZ = z * m_regionSize;
    if (!color && !normal)
    {
        target.color.reset();
    }
    else if (target.color)
    {
        target.color->Set(color, normal);
    }
    else
    {
        target.color = AZStd::make_unique<ColorLayer>(key, GetBounds(startX, startZ, startX + m_regionSize, startZ + m_regionSize), color, normal);
    }
    if (isNew)
    {
        UpdateArea();
    }
    if (changed != Mask::None && (isNew || (region.count_x > 0 && region.count_z > 0)))
    {
        const int32_t firstX = startX + (isNew ? 0 : int32_t(region.first_x));
        const int32_t firstZ = startZ + (isNew ? 0 : int32_t(region.first_z));
        const int32_t lastX = isNew ? startX + m_regionSize : firstX + int32_t(region.count_x) - 1;
        const int32_t lastZ = isNew ? startZ + m_regionSize : firstZ + int32_t(region.count_z) - 1;
        // The normals of the points around them change too.
        Notify(GetBounds(firstX - 1, firstZ - 1, lastX + 1, lastZ + 1), changed);
    }
    return true;
}

void HostTerrain::RemoveRegion(int32_t x, int32_t z)
{
    if (m_regions.erase(GetKey(x, z)) > 0)
    {
        UpdateArea();
        const int32_t startX = x * m_regionSize;
        const int32_t startZ = z * m_regionSize;
        Notify(GetBounds(startX - 1, startZ - 1, startX + m_regionSize + 1, startZ + m_regionSize + 1), Mask::HeightData | Mask::SurfaceData);
    }
}

void HostTerrain::UpdateLayers(const AZStd::vector<Material>& materials)
{
    using Events = TerrainAreaMaterialNotificationBus::Events;
    while (m_layers.size() > materials.size())
    {
        TerrainAreaMaterialNotificationBus::Broadcast(
            &Events::OnTerrainSurfaceMaterialMappingDestroyed, kTerrainId, m_layers.back().m_surfaceTag);
        m_layers.pop_back();
        m_layerChanges.pop_back();
    }
    for (size_t i = 0; i < materials.size(); ++i)
    {
        const size_t change = materials[i]->GetCurrentChangeId();
        if (i == m_layers.size())
        {
            Terrain::TerrainSurfaceMaterialMapping layer;
            layer.m_materialInstance = materials[i];
            layer.m_surfaceTag = GetTag(i);
            m_layers.push_back(layer);
            m_layerChanges.push_back(change);
            TerrainAreaMaterialNotificationBus::Broadcast(
                &Events::OnTerrainSurfaceMaterialMappingCreated, kTerrainId, layer.m_surfaceTag, layer.m_materialInstance);
        }
        else if (m_readLayersAgain || m_layers[i].m_materialInstance != materials[i] || m_layerChanges[i] != change)
        {
            m_layers[i].m_materialInstance = materials[i];
            m_layerChanges[i] = change;
            TerrainAreaMaterialNotificationBus::Broadcast(
                &Events::OnTerrainSurfaceMaterialMappingMaterialChanged, kTerrainId, m_layers[i].m_surfaceTag, materials[i]);
        }
    }
    m_readLayersAgain = false;
}

const HostTerrain::Region* HostTerrain::FindRegion(int32_t x, int32_t z) const
{
    const auto found = m_regions.find(GetKey(x, z));
    return found == m_regions.end() ? nullptr : &found->second;
}

HostTerrain::Point HostTerrain::GetPoint(int32_t x, int32_t z) const
{
    if (m_regionSize == 0)
    {
        return {};
    }
    const int32_t regionX = Divide(x, m_regionSize);
    const int32_t regionZ = Divide(z, m_regionSize);
    int32_t localX = x - regionX * m_regionSize;
    int32_t localZ = z - regionZ * m_regionSize;
    const Region* region = FindRegion(regionX, regionZ);
    // The last triangles of a region without a neighbor end here.
    if (!region && localX == 0 && (region = FindRegion(regionX - 1, regionZ)) != nullptr)
    {
        localX = m_regionSize - 1;
    }
    if (!region && localZ == 0 && (region = FindRegion(regionX, regionZ - 1)) != nullptr)
    {
        localZ = m_regionSize - 1;
    }
    if (!region && localX == 0 && localZ == 0 && (region = FindRegion(regionX - 1, regionZ - 1)) != nullptr)
    {
        localX = localZ = m_regionSize - 1;
    }
    if (!region)
    {
        return {};
    }
    const size_t index = size_t(localZ) * size_t(m_regionSize) + size_t(localX);
    const uint8_t* layers = &region->layers[index * 4];
    const float height = region->heights[index];
    if ((layers[3] & SPEED_ATOM_TERRAIN_HOLE) != 0 || !std::isfinite(height))
    {
        return {};
    }
    return { height, layers };
}

HostTerrain::Point HostTerrain::GetPoint(float worldX, float worldY) const
{
    // The y axis of Atom's world is the -z axis of the host.
    return GetPoint(int32_t(std::lround(worldX * m_inverseSpacing)), int32_t(std::lround(-worldY * m_inverseSpacing)));
}

Aabb HostTerrain::GetBounds(int32_t firstX, int32_t firstZ, int32_t lastX, int32_t lastZ) const
{
    return Aabb::CreateFromMinMax(Vector3(float(firstX) * m_spacing, float(-lastZ) * m_spacing, m_heights.m_min),
        Vector3(float(lastX) * m_spacing, float(-firstZ) * m_spacing, m_heights.m_max));
}

void HostTerrain::UpdateArea()
{
    const Aabb previous = m_area;
    m_area = Aabb::CreateNull();
    for (const auto& [key, region] : m_regions)
    {
        const int32_t startX = int32_t(uint32_t(key >> 32)) * m_regionSize;
        const int32_t startZ = int32_t(uint32_t(key)) * m_regionSize;
        m_area.AddAabb(GetBounds(startX, startZ, startX + m_regionSize, startZ + m_regionSize));
    }
    if (m_area != previous)
    {
        // Creates the area for the first time too.
        TerrainAreaMaterialNotificationBus::Broadcast(
            &TerrainAreaMaterialNotificationBus::Events::OnTerrainSurfaceMaterialMappingRegionCreated, kTerrainId, m_area);
    }
}

void HostTerrain::Notify(const Aabb& bounds, Mask changed)
{
    TerrainDataNotificationBus::Broadcast(&TerrainDataNotificationBus::Events::OnTerrainDataChanged, bounds, changed);
}

void HostTerrain::FillPoint(const Point& point, SurfacePoint& result) const
{
    result.m_position.SetZ(point.height);
    result.m_surfaceTags.clear();
    if (!point.layers)
    {
        return;
    }
    const float second = float(point.layers[2]) / 255.0f;
    if (point.layers[2] < 255)
    {
        result.m_surfaceTags.push_back(SurfaceTagWeight(GetTag(point.layers[0]), 1.0f - second));
    }
    if (point.layers[2] > 0)
    {
        result.m_surfaceTags.push_back(SurfaceTagWeight(GetTag(point.layers[1]), second));
    }
}

bool HostTerrain::TerrainAreaExistsInBounds(const Aabb& bounds) const
{
    if (m_regionSize == 0 || !bounds.IsValid())
    {
        return false;
    }
    const float size = float(m_regionSize) * m_spacing;
    const int32_t firstX = int32_t(std::floor(bounds.GetMin().GetX() / size));
    const int32_t lastX = int32_t(std::floor(bounds.GetMax().GetX() / size));
    const int32_t firstZ = int32_t(std::floor(-bounds.GetMax().GetY() / size));
    const int32_t lastZ = int32_t(std::floor(-bounds.GetMin().GetY() / size));
    if (uint64_t(lastX - firstX + 1) * uint64_t(lastZ - firstZ + 1) > m_regions.size())
    {
        return AZStd::any_of(m_regions.begin(), m_regions.end(), [&](const auto& entry)
        {
            const int32_t x = int32_t(uint32_t(entry.first >> 32));
            const int32_t z = int32_t(uint32_t(entry.first));
            return x >= firstX && x <= lastX && z >= firstZ && z <= lastZ;
        });
    }
    for (int32_t z = firstZ; z <= lastZ; ++z)
    {
        for (int32_t x = firstX; x <= lastX; ++x)
        {
            if (FindRegion(x, z))
            {
                return true;
            }
        }
    }
    return false;
}

float HostTerrain::GetHeightFromFloats(float x, float y, Sampler, bool* exists) const
{
    const Point point = GetPoint(x, y);
    if (exists)
    {
        *exists = point.layers != nullptr;
    }
    return point.height;
}

float HostTerrain::GetHeight(const Vector3& position, Sampler sampler, bool* exists) const
{
    return GetHeightFromFloats(position.GetX(), position.GetY(), sampler, exists);
}

float HostTerrain::GetHeightFromVector2(const Vector2& position, Sampler sampler, bool* exists) const
{
    return GetHeightFromFloats(position.GetX(), position.GetY(), sampler, exists);
}

bool HostTerrain::GetIsHoleFromFloats(float x, float y, Sampler) const
{
    return GetPoint(x, y).layers == nullptr;
}

bool HostTerrain::GetIsHole(const Vector3& position, Sampler sampler) const
{
    return GetIsHoleFromFloats(position.GetX(), position.GetY(), sampler);
}

bool HostTerrain::GetIsHoleFromVector2(const Vector2& position, Sampler sampler) const
{
    return GetIsHoleFromFloats(position.GetX(), position.GetY(), sampler);
}

Vector3 HostTerrain::GetNormalFromFloats(float x, float y, Sampler, bool* exists) const
{
    const Point center = GetPoint(x, y);
    if (exists)
    {
        *exists = center.layers != nullptr;
    }
    if (!center.layers)
    {
        return Vector3::CreateAxisZ();
    }
    const auto height = [&](float offsetX, float offsetY)
    {
        const Point point = GetPoint(x + offsetX * m_spacing, y + offsetY * m_spacing);
        return point.layers ? point.height : center.height;
    };
    return Vector3(height(-1.0f, 0.0f) - height(1.0f, 0.0f), height(0.0f, -1.0f) - height(0.0f, 1.0f), 2.0f * m_spacing).GetNormalized();
}

Vector3 HostTerrain::GetNormal(const Vector3& position, Sampler sampler, bool* exists) const
{
    return GetNormalFromFloats(position.GetX(), position.GetY(), sampler, exists);
}

Vector3 HostTerrain::GetNormalFromVector2(const Vector2& position, Sampler sampler, bool* exists) const
{
    return GetNormalFromFloats(position.GetX(), position.GetY(), sampler, exists);
}

void HostTerrain::GetSurfaceWeightsFromFloats(float x, float y, SurfaceTagWeightList& weights, Sampler, bool* exists) const
{
    const Point point = GetPoint(x, y);
    if (exists)
    {
        *exists = point.layers != nullptr;
    }
    SurfacePoint result;
    FillPoint(point, result);
    weights = result.m_surfaceTags;
}

void HostTerrain::GetSurfaceWeights(const Vector3& position, SurfaceTagWeightList& weights, Sampler sampler, bool* exists) const
{
    GetSurfaceWeightsFromFloats(position.GetX(), position.GetY(), weights, sampler, exists);
}

void HostTerrain::GetSurfaceWeightsFromVector2(const Vector2& position, SurfaceTagWeightList& weights, Sampler sampler, bool* exists) const
{
    GetSurfaceWeightsFromFloats(position.GetX(), position.GetY(), weights, sampler, exists);
}

SurfaceTagWeight HostTerrain::GetMaxSurfaceWeightFromFloats(float x, float y, Sampler sampler, bool* exists) const
{
    SurfaceTagWeightList weights;
    GetSurfaceWeightsFromFloats(x, y, weights, sampler, exists);
    SurfaceTagWeight result;
    for (const SurfaceTagWeight& weight : weights)
    {
        result = weight.m_weight > result.m_weight ? weight : result;
    }
    return result;
}

SurfaceTagWeight HostTerrain::GetMaxSurfaceWeight(const Vector3& position, Sampler sampler, bool* exists) const
{
    return GetMaxSurfaceWeightFromFloats(position.GetX(), position.GetY(), sampler, exists);
}

SurfaceTagWeight HostTerrain::GetMaxSurfaceWeightFromVector2(const Vector2& position, Sampler sampler, bool* exists) const
{
    return GetMaxSurfaceWeightFromFloats(position.GetX(), position.GetY(), sampler, exists);
}

void HostTerrain::GetSurfacePointFromFloats(float x, float y, SurfacePoint& result, Sampler sampler, bool* exists) const
{
    result.m_position = Vector3(x, y, 0.0f);
    result.m_normal = GetNormalFromFloats(x, y, sampler, exists);
    FillPoint(GetPoint(x, y), result);
}

void HostTerrain::GetSurfacePoint(const Vector3& position, SurfacePoint& result, Sampler sampler, bool* exists) const
{
    GetSurfacePointFromFloats(position.GetX(), position.GetY(), result, sampler, exists);
}

void HostTerrain::GetSurfacePointFromVector2(const Vector2& position, SurfacePoint& result, Sampler sampler, bool* exists) const
{
    GetSurfacePointFromFloats(position.GetX(), position.GetY(), result, sampler, exists);
}

void HostTerrain::QueryList(const AZStd::span<const Vector3>& positions, TerrainDataMask,
    AzFramework::Terrain::SurfacePointListFillCallback callback, Sampler sampler) const
{
    SurfacePoint point;
    for (const Vector3& position : positions)
    {
        bool exists = false;
        GetSurfacePoint(position, point, sampler, &exists);
        callback(point, exists);
    }
}

void HostTerrain::QueryListOfVector2(const AZStd::span<const Vector2>& positions, TerrainDataMask,
    AzFramework::Terrain::SurfacePointListFillCallback callback, Sampler sampler) const
{
    SurfacePoint point;
    for (const Vector2& position : positions)
    {
        bool exists = false;
        GetSurfacePointFromVector2(position, point, sampler, &exists);
        callback(point, exists);
    }
}

void HostTerrain::QueryRows(const TerrainQueryRegion& region, size_t firstRow, size_t lastRow,
    const AzFramework::Terrain::SurfacePointRegionFillCallback& callback) const
{
    SurfacePoint result;
    result.m_normal = Vector3::CreateAxisZ(); // the renderer calculates its own
    for (size_t row = firstRow; row < lastRow; ++row)
    {
        const float y = region.m_startPoint.GetY() + float(row) * region.m_stepSize.GetY();
        for (size_t column = 0; column < region.m_numPointsX; ++column)
        {
            const float x = region.m_startPoint.GetX() + float(column) * region.m_stepSize.GetX();
            const Point point = GetPoint(x, y);
            result.m_position.Set(x, y, 0.0f);
            FillPoint(point, result);
            callback(column, row, result, point.layers != nullptr);
        }
    }
}

void HostTerrain::QueryRegion(const TerrainQueryRegion& region, TerrainDataMask,
    AzFramework::Terrain::SurfacePointRegionFillCallback callback, Sampler) const
{
    QueryRows(region, 0, region.m_numPointsY, callback);
}

AZStd::shared_ptr<AzFramework::Terrain::TerrainJobContext> HostTerrain::QueryRegionAsync(const TerrainQueryRegion& region, TerrainDataMask,
    AzFramework::Terrain::SurfacePointRegionFillCallback callback, Sampler,
    AZStd::shared_ptr<AzFramework::Terrain::QueryAsyncParams> parameters) const
{
    JobCompletion completion;
    for (size_t row = 0; row < region.m_numPointsY; row += kRowsPerJob)
    {
        const size_t end = AZStd::min(row + kRowsPerJob, region.m_numPointsY);
        Job* job = CreateJobFunction([this, &region, &callback, row, end]() { QueryRows(region, row, end, callback); }, true, nullptr);
        job->SetDependent(&completion);
        job->Start();
    }
    completion.StartAndWaitForCompletion();
    if (parameters && parameters->m_completionCallback)
    {
        parameters->m_completionCallback(nullptr);
    }
    return nullptr;
}

AZStd::shared_ptr<AzFramework::Terrain::TerrainJobContext> HostTerrain::QueryListAsync(const AZStd::span<const Vector3>& positions,
    TerrainDataMask mask, AzFramework::Terrain::SurfacePointListFillCallback callback, Sampler sampler,
    AZStd::shared_ptr<AzFramework::Terrain::QueryAsyncParams> parameters) const
{
    QueryList(positions, mask, callback, sampler);
    if (parameters && parameters->m_completionCallback)
    {
        parameters->m_completionCallback(nullptr);
    }
    return nullptr;
}

AZStd::shared_ptr<AzFramework::Terrain::TerrainJobContext> HostTerrain::QueryListOfVector2Async(const AZStd::span<const Vector2>& positions,
    TerrainDataMask mask, AzFramework::Terrain::SurfacePointListFillCallback callback, Sampler sampler,
    AZStd::shared_ptr<AzFramework::Terrain::QueryAsyncParams> parameters) const
{
    QueryListOfVector2(positions, mask, callback, sampler);
    if (parameters && parameters->m_completionCallback)
    {
        parameters->m_completionCallback(nullptr);
    }
    return nullptr;
}
