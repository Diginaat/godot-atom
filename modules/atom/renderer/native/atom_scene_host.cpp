// Implements speed_atom_scene.h on top of Atom's feature processors. See speed_atom_scene_host.h.
#include "atom_scene_host.h"

#include <Atom/Feature/CoreLights/PhotometricValue.h>
#include <Atom/Feature/CoreLights/ShadowConstants.h>
#include <Atom/Feature/PostProcess/PostProcessFeatureProcessorInterface.h>
#include <Atom/RHI.Reflect/ImageSubresource.h>
#include <Atom/RHI/RHISystemInterface.h>
#include <Atom/RPI.Public/Buffer/BufferSystemInterface.h>
#include <Atom/RPI.Public/ColorManagement/TransformColor.h>
#include <Atom/RPI.Reflect/Model/MorphTargetDelta.h>
#include <Atom/RPI.Public/Image/AttachmentImage.h>
#include <Atom/RPI.Public/Image/ImageSystemInterface.h>
#include <Atom/RPI.Public/Image/StreamingImagePool.h>
#include <Atom/RPI.Reflect/Asset/AssetUtils.h>
#include <Atom/RPI.Reflect/Buffer/BufferAssetCreator.h>
#include <Atom/RPI.Reflect/Image/ImageMipChainAssetCreator.h>
#include <Atom/RPI.Reflect/Image/StreamingImageAssetCreator.h>
#include <Atom/RPI.Reflect/Material/MaterialAssetCreator.h>
#include <Atom/RPI.Reflect/Material/MaterialTypeAsset.h>
#include <Atom/RPI.Reflect/Model/ModelAssetCreator.h>
#include <Atom/RPI.Reflect/Model/ModelLodAssetCreator.h>
#include <Atom/RPI.Reflect/Shader/ShaderAssetCreator.h>
#include <Atom/RHI.Reflect/DX12/ShaderStageFunction.h>

#include <AzCore/Jobs/JobCompletion.h>
#include <AzCore/Jobs/JobFunction.h>
#include <AzCore/std/parallel/mutex.h>
#include <AzCore/std/sort.h>
#include <AzCore/Math/Color.h>
#include <AzCore/Math/Matrix3x3.h>
#include <AzCore/Math/Transform.h>

#include <RHI/CommandQueue.h>
#include <RHI/CommandQueueContext.h>
#include <RHI/Device.h>
#include <RHI/Image.h>
#include <RHI/ImagePool.h>

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <numeric>

using namespace AZ;

namespace AZ::RPI
{
    // The class with this name in O3DE is a part of its tools.
    class ShaderVariantAssetCreator final
        : public AssetCreator<ShaderVariantAsset>
    {
    public:
        bool Create(const RHI::Ptr<DX12::ShaderStageFunction>& vertex, const RHI::Ptr<DX12::ShaderStageFunction>& fragment,
            const ShaderVariantId& variantId, Data::Asset<ShaderVariantAsset>& result)
        {
            BeginCommon(Uuid::CreateRandom());
            m_asset->m_stableId = RootShaderVariantStableId;
            m_asset->m_shaderVariantId = variantId;
            m_asset->m_functionsByStage[static_cast<size_t>(RHI::ShaderStage::Vertex)] = vertex;
            m_asset->m_functionsByStage[static_cast<size_t>(RHI::ShaderStage::Fragment)] = fragment;
            if (!m_asset->FinalizeAfterLoad())
            {
                return false;
            }
            m_asset->SetReady();
            return EndCommon(result);
        }
    };
} // namespace AZ::RPI

namespace
{
    // Every host material starts as a copy of this StandardPBR material without textures.
    constexpr const char* kBaseMaterialPath = "materials/basic_grey.azmaterial";
    // And every material with a shader of the host as a copy of this one.
    constexpr const char* kHostShaderMaterialPath = "materials/hostshader.azmaterial";
    constexpr const char* kEnhancedHostShaderMaterialPath = "materials/hostshaderenhanced.azmaterial";
    constexpr const char* kEnhancedHostShaderPrefix = "hostshaderenhanced_";
    constexpr uint32_t kMaxHostValues = 1024 * 1024;
    constexpr uint32_t kMaxSharedHostValues = 64 * 1024 * 1024; // also has the values of single instances
    constexpr uint32_t kMaxShaderData = (1u << 24) - 1;
    constexpr uint32_t kMaxHostTextures = 256;

    constexpr uint32_t kMinSkySize = 32; // leaves a texel in the roughest mip
    constexpr uint32_t kMaxSkySize = 4096;
    constexpr uint32_t kMaxCopyImageHeight = 16384; // the limit of D3D12

    constexpr uint32_t kMaxTextureSize = 16384;
    constexpr uint32_t kMaxTextureSize3D = 2048;
    constexpr uint32_t kMaxSurfaces = 256;
    // Limits the memory for the shadows of point and spot lights to 124 MB.
    constexpr size_t kMaxShadowedPoints = 10; // six faces of 512x512 each
    constexpr size_t kMaxShadowedSpots = 16; // 1024x1024 each
    // Lights with a shadow keep it until another one is this much more important, so that shadows do not flicker.
    constexpr float kShadowKeepFactor = 1.25f;
    constexpr float kMinLightRadius = 0.01f;
    constexpr float kMinLightRange = 0.01f;

    char g_lastError[256] = "";

    SpeedAtomStatus Fail(SpeedAtomStatus status, const char* format, ...)
    {
        va_list args;
        va_start(args, format);
        std::vsnprintf(g_lastError, sizeof(g_lastError), format, args);
        va_end(args);
        return status;
    }

    bool AllFinite(const float* values, size_t count)
    {
        for (size_t i = 0; i < count; ++i)
        {
            if (!std::isfinite(values[i]))
            {
                return false;
            }
        }
        return true;
    }

    // Godot (x, y, z), Y up -> Atom (x, -z, y), Z up. This is a rotation, so handedness is preserved.
    Vector3 ToAtom(float x, float y, float z)
    {
        return Vector3(x, -z, y);
    }

    // Atom calculates its light with the primaries of ACEScg.
    Vector3 ToLightColor(const float color[3])
    {
        return RPI::TransformColor(Color(color[0], color[1], color[2], 1.0f), RPI::ColorSpaceId::LinearSRGB, RPI::ColorSpaceId::ACEScg)
            .GetAsVector3();
    }

    RHI::Format ToFormat(uint32_t format)
    {
        switch (format)
        {
        case SPEED_ATOM_TEXTURE_RGBA8: return RHI::Format::R8G8B8A8_UNORM;
        case SPEED_ATOM_TEXTURE_RGBA8_SRGB: return RHI::Format::R8G8B8A8_UNORM_SRGB;
        case SPEED_ATOM_TEXTURE_R8: return RHI::Format::R8_UNORM;
        case SPEED_ATOM_TEXTURE_NORMAL_GR8_SNORM: return RHI::Format::R8G8_SNORM;
        case SPEED_ATOM_TEXTURE_BC1: return RHI::Format::BC1_UNORM;
        case SPEED_ATOM_TEXTURE_BC1_SRGB: return RHI::Format::BC1_UNORM_SRGB;
        case SPEED_ATOM_TEXTURE_BC3: return RHI::Format::BC3_UNORM;
        case SPEED_ATOM_TEXTURE_BC3_SRGB: return RHI::Format::BC3_UNORM_SRGB;
        case SPEED_ATOM_TEXTURE_BC7: return RHI::Format::BC7_UNORM;
        case SPEED_ATOM_TEXTURE_BC7_SRGB: return RHI::Format::BC7_UNORM_SRGB;
        case SPEED_ATOM_TEXTURE_RGBA16F: return RHI::Format::R16G16B16A16_FLOAT;
        case SPEED_ATOM_TEXTURE_R32F: return RHI::Format::R32_FLOAT;
        case SPEED_ATOM_TEXTURE_RGBA32F: return RHI::Format::R32G32B32A32_FLOAT;
        case SPEED_ATOM_TEXTURE_RG8: return RHI::Format::R8G8_UNORM;
        case SPEED_ATOM_TEXTURE_BC2: return RHI::Format::BC2_UNORM;
        case SPEED_ATOM_TEXTURE_BC2_SRGB: return RHI::Format::BC2_UNORM_SRGB;
        case SPEED_ATOM_TEXTURE_BC4: return RHI::Format::BC4_UNORM;
        case SPEED_ATOM_TEXTURE_BC5: return RHI::Format::BC5_UNORM;
        case SPEED_ATOM_TEXTURE_BC6H_UF: return RHI::Format::BC6H_UF16;
        case SPEED_ATOM_TEXTURE_BC6H_SF: return RHI::Format::BC6H_SF16;
        case SPEED_ATOM_TEXTURE_R16F: return RHI::Format::R16_FLOAT;
        case SPEED_ATOM_TEXTURE_RG16F: return RHI::Format::R16G16_FLOAT;
        case SPEED_ATOM_TEXTURE_RG32F: return RHI::Format::R32G32_FLOAT;
        case SPEED_ATOM_TEXTURE_R16: return RHI::Format::R16_UNORM;
        case SPEED_ATOM_TEXTURE_RG16: return RHI::Format::R16G16_UNORM;
        case SPEED_ATOM_TEXTURE_RGBA16: return RHI::Format::R16G16B16A16_UNORM;
        default: return RHI::Format::Unknown;
        }
    }

    // data holds, for every mip, all layers of that mip. The size must match exactly.
    Data::Asset<RPI::StreamingImageAsset> CreateImageAsset(const RHI::ImageDescriptor& descriptor, const void* data, size_t dataSize, bool isArray = false)
    {
        RPI::ImageMipChainAssetCreator mipCreator;
        mipCreator.Begin(Uuid::CreateRandom(), descriptor.m_mipLevels, descriptor.m_arraySize);
        const auto* source = static_cast<const uint8_t*>(data);
        size_t offset = 0;
        for (uint16_t mip = 0; mip < descriptor.m_mipLevels; ++mip)
        {
            const RHI::DeviceImageSubresourceLayout layout = RHI::GetImageSubresourceLayout(descriptor, RHI::ImageSubresource(mip, 0));
            mipCreator.BeginMip(layout);
            const size_t layerSize = size_t(layout.m_bytesPerImage) * layout.m_size.m_depth; // an image per depth slice
            for (uint16_t layer = 0; layer < descriptor.m_arraySize; ++layer)
            {
                if (dataSize - offset < layerSize)
                {
                    return {};
                }
                mipCreator.AddSubImage(source + offset, layerSize);
                offset += layerSize;
            }
            mipCreator.EndMip();
        }
        Data::Asset<RPI::ImageMipChainAsset> mipChain;
        if (offset != dataSize || !mipCreator.End(mipChain))
        {
            return {};
        }

        RPI::StreamingImageAssetCreator creator;
        creator.Begin(Uuid::CreateRandom());
        creator.SetImageDescriptor(descriptor);
        if (descriptor.m_isCubemap)
        {
            creator.SetImageViewDescriptor(RHI::ImageViewDescriptor::CreateCubemap());
        }
        else if (isArray)
        {
            RHI::ImageViewDescriptor view;
            view.m_isArray = 1; // also with a single layer
            creator.SetImageViewDescriptor(view);
        }
        creator.AddMipChainAsset(*mipChain.Get());
        creator.SetFlags(RPI::StreamingImageFlags::NotStreamable);
        creator.SetPoolAssetId(RPI::ImageSystemInterface::Get()->GetSystemStreamingPool()->GetAssetId());
        Data::Asset<RPI::StreamingImageAsset> asset;
        creator.End(asset);
        return asset;
    }

    Data::Asset<RPI::StreamingImageAsset> CreateColorCube(const float color[3])
    {
        constexpr uint32_t size = 4;
        AZStd::vector<float> pixels;
        pixels.reserve(6 * size * size * 4);
        for (uint32_t i = 0; i < 6 * size * size; ++i)
        {
            pixels.insert(pixels.end(), { color[0], color[1], color[2], 1.0f });
        }
        const RHI::ImageDescriptor descriptor =
            RHI::ImageDescriptor::CreateCubemap(RHI::ImageBindFlags::ShaderRead, size, RHI::Format::R32G32B32A32_FLOAT);
        return CreateImageAsset(descriptor, pixels.data(), pixels.size() * sizeof(float));
    }

    RPI::BufferAssetView CreateVertexBuffer(const void* data, uint32_t count, uint32_t stride, RHI::Format format)
    {
        RHI::BufferDescriptor descriptor;
        descriptor.m_bindFlags = RHI::BufferBindFlags::InputAssembly | RHI::BufferBindFlags::ShaderRead;
        descriptor.m_byteCount = static_cast<uint64_t>(count) * stride;
        descriptor.m_alignment = stride;
        const RHI::BufferViewDescriptor view = RHI::BufferViewDescriptor::CreateTyped(0, count, format);

        RPI::BufferAssetCreator creator;
        creator.Begin(Uuid::CreateRandom());
        creator.SetUseCommonPool(RPI::CommonBufferPoolType::StaticInputAssembly);
        creator.SetBuffer(data, descriptor.m_byteCount, descriptor);
        creator.SetBufferViewDescriptor(view);
        Data::Asset<RPI::BufferAsset> asset;
        creator.End(asset);
        return RPI::BufferAssetView{ asset, view };
    }

    // All lists of one surface in a single buffer. Every buffer is a separate GPU allocation of at least 64 KB, so one buffer
    // per list is slow to create and wastes memory for small meshes.
    class SurfaceBuffer
    {
    public:
        // Returns the number of the list for GetView.
        size_t Add(const void* data, uint32_t count, uint32_t stride, RHI::Format format)
        {
            // Views start at a multiple of their element size, and raw views (used for skinning) at a multiple of 16 bytes.
            const size_t alignment = std::lcm<size_t, size_t>(stride, 16);
            const size_t offset = (m_bytes.size() + alignment - 1) / alignment * alignment;
            const size_t size = size_t(count) * stride;
            m_bytes.resize(offset + size, uint8_t(0));
            std::memcpy(m_bytes.data() + offset, data, size);
            m_views.push_back(RHI::BufferViewDescriptor::CreateTyped(static_cast<uint32_t>(offset / stride), count, format));
            return m_views.size() - 1;
        }

        // Call this once, after the last Add.
        void Create()
        {
            constexpr size_t elementSize = sizeof(uint32_t);
            m_asset = CreateVertexBuffer(m_bytes.data(), static_cast<uint32_t>(m_bytes.size() / elementSize), elementSize, RHI::Format::R32_UINT)
                          .GetBufferAsset();
        }

        RPI::BufferAssetView GetView(size_t list) const
        {
            return RPI::BufferAssetView{ m_asset, m_views[list] };
        }

    private:
        AZStd::vector<uint8_t> m_bytes;
        AZStd::vector<RHI::BufferViewDescriptor> m_views;
        Data::Asset<RPI::BufferAsset> m_asset;
    };

    // Any unit vector perpendicular to the normal; used where the host has no tangents.
    Vector3 PerpendicularTo(const Vector3& normal)
    {
        const Vector3 axis = std::fabs(normal.GetX()) < 0.9f ? Vector3::CreateAxisX() : Vector3::CreateAxisY();
        return axis.Cross(normal).GetNormalizedSafe();
    }

    // The CPU form of one surface in Atom's vertex layout.
    struct MorphSurface
    {
        AZStd::vector<uint32_t> indices;
        AZStd::vector<float> positions, normals, tangents, bitangents, uvs, uvs2, colors, weights;
        AZStd::vector<uint32_t> bones; // two 16 bit indices each
        Aabb bounds = Aabb::CreateNull();

        // With deformable, a surface without bones follows the identity matrix that every pose starts with.
        MorphSurface(const SpeedAtomSceneSurface& source, bool deformable)
        {
            const uint32_t count = source.vertex_count;
            indices.resize(source.index_count);
            for (uint32_t i = 0; i < source.index_count; i += 3)
            {
                // Atom's front faces are counter-clockwise, the host's are clockwise.
                indices[i] = source.indices[i];
                indices[i + 1] = source.indices[i + 2];
                indices[i + 2] = source.indices[i + 1];
            }
            positions.assign(source.positions, source.positions + size_t(count) * 3);
            normals.resize(size_t(count) * 3);
            tangents.resize(size_t(count) * 4);
            bitangents.resize(size_t(count) * 3);
            for (uint32_t i = 0; i < count; ++i)
            {
                bounds.AddPoint(Vector3::CreateFromFloat3(&positions[size_t(i) * 3]));
                const Vector3 normal = source.normals ? Vector3::CreateFromFloat3(source.normals + size_t(i) * 3) : Vector3::CreateAxisY();
                Vector3 tangent;
                float sign = 1.0f;
                if (source.tangents)
                {
                    tangent = Vector3::CreateFromFloat3(source.tangents + size_t(i) * 4);
                    sign = source.tangents[size_t(i) * 4 + 3] < 0.0f ? -1.0f : 1.0f;
                }
                else
                {
                    tangent = PerpendicularTo(normal);
                }
                const Vector3 bitangent = normal.Cross(tangent) * sign;
                normal.StoreToFloat3(&normals[size_t(i) * 3]);
                tangent.StoreToFloat3(&tangents[size_t(i) * 4]);
                tangents[size_t(i) * 4 + 3] = sign;
                bitangent.StoreToFloat3(&bitangents[size_t(i) * 3]);
            }
            if (source.uvs)
            {
                uvs.assign(source.uvs, source.uvs + size_t(count) * 2);
            }
            else
            {
                uvs.resize(size_t(count) * 2, 0.0f);
            }
            if (source.uvs2)
            {
                uvs2.assign(source.uvs2, source.uvs2 + size_t(count) * 2);
            }
            if (source.colors)
            {
                colors.assign(source.colors, source.colors + size_t(count) * 4);
            }
            if (deformable && source.bones_per_vertex > 0)
            {
                const size_t influences = size_t(count) * source.bones_per_vertex;
                weights.assign(source.weights, source.weights + influences);
                bones.reserve(influences / 2);
                for (size_t i = 0; i < influences; i += 2)
                {
                    // Atom reads the first index from the high bits.
                    bones.push_back(((source.bones[i] + 1) << 16) | (source.bones[i + 1] + 1));
                }
            }
            else if (deformable)
            {
                bones.resize(count, 0);
                weights.resize(size_t(count) * 2, 0.0f);
                for (size_t i = 0; i < weights.size(); i += 2)
                {
                    weights[i] = 1.0f;
                }
            }
        }
    };

    void AddSurface(RPI::ModelLodAssetCreator& lod, const MorphSurface& surface, uint32_t slot)
    {
        const auto count = static_cast<uint32_t>(surface.positions.size() / 3);
        SurfaceBuffer buffer;
        AZStd::vector<AZStd::pair<RHI::ShaderSemantic, size_t>> streams;
        const auto addStream = [&](const RHI::ShaderSemantic& semantic, const AZStd::vector<float>& data, RHI::Format format)
        {
            const auto stride = static_cast<uint32_t>(data.size() / count * sizeof(float));
            streams.emplace_back(semantic, buffer.Add(data.data(), count, stride, format));
        };
        const size_t indices = buffer.Add(
            surface.indices.data(), static_cast<uint32_t>(surface.indices.size()), sizeof(uint32_t), RHI::Format::R32_UINT);
        addStream(RHI::ShaderSemantic(Name("POSITION")), surface.positions, RHI::Format::R32G32B32_FLOAT);
        addStream(RHI::ShaderSemantic(Name("NORMAL")), surface.normals, RHI::Format::R32G32B32_FLOAT);
        addStream(RHI::ShaderSemantic(Name("TANGENT")), surface.tangents, RHI::Format::R32G32B32A32_FLOAT);
        addStream(RHI::ShaderSemantic(Name("BITANGENT")), surface.bitangents, RHI::Format::R32G32B32_FLOAT);
        addStream(RHI::ShaderSemantic(Name("UV"), 0), surface.uvs, RHI::Format::R32G32_FLOAT);
        if (!surface.uvs2.empty())
        {
            addStream(RHI::ShaderSemantic(Name("UV"), 1), surface.uvs2, RHI::Format::R32G32_FLOAT);
        }
        if (!surface.colors.empty())
        {
            addStream(RHI::ShaderSemantic(Name("COLOR")), surface.colors, RHI::Format::R32G32B32A32_FLOAT);
        }
        if (!surface.bones.empty())
        {
            // Read by the skinning shader only, which expects one element per influence instead of per vertex.
            streams.emplace_back(RHI::ShaderSemantic(Name("SKIN_JOINTINDICES")), buffer.Add(
                surface.bones.data(), static_cast<uint32_t>(surface.bones.size()), sizeof(uint32_t), RHI::Format::R32_UINT));
            streams.emplace_back(RHI::ShaderSemantic(Name("SKIN_WEIGHTS")), buffer.Add(
                surface.weights.data(), static_cast<uint32_t>(surface.weights.size()), sizeof(float), RHI::Format::R32_FLOAT));
        }
        buffer.Create();

        lod.BeginMesh();
        lod.SetMeshAabb(surface.bounds);
        lod.SetMeshMaterialSlot(slot);
        lod.SetMeshIndexBuffer(buffer.GetView(indices));
        for (const auto& [semantic, list] : streams)
        {
            lod.AddMeshStreamBuffer(semantic, Name(), buffer.GetView(list));
        }
        lod.EndMesh();
    }

    // Adds a mesh that shares the vertices of another one but has its own triangles.
    void AddMeshWithIndices(RPI::ModelLodAssetCreator& lod, const RPI::ModelLodAsset::Mesh& vertices, const RPI::BufferAssetView& indices,
        uint32_t slot)
    {
        lod.BeginMesh();
        lod.SetMeshAabb(vertices.GetAabb());
        lod.SetMeshMaterialSlot(slot);
        lod.SetMeshIndexBuffer(indices);
        for (const RPI::ModelLodAsset::Mesh::StreamBufferInfo& stream : vertices.GetStreamBufferInfoList())
        {
            lod.AddMeshStreamBuffer(stream);
        }
        lod.EndMesh();
    }

    RPI::BufferAssetView CreateIndexBuffer(const AZStd::vector<uint32_t>& indices)
    {
        return CreateVertexBuffer(indices.data(), static_cast<uint32_t>(indices.size()), sizeof(uint32_t), RHI::Format::R32_UINT);
    }

    template<typename T>
    T Quantize(float value, float limit)
    {
        constexpr float steps = static_cast<float>(std::numeric_limits<T>::max());
        return static_cast<T>(AZStd::clamp((value / limit + 1.0f) * 0.5f, 0.0f, 1.0f) * steps + 0.5f);
    }

    // Adds the changes of one blend shape to one surface in the format of Atom's morph target shader, for the mesh and for its
    // mirrored copy. The target has no vertices when the shape does not change the surface.
    RPI::MorphTargetMetaAsset::MorphTarget AddShape(const SpeedAtomSceneSurface& source, const MorphSurface& surface, uint32_t surfaceIndex,
        uint32_t shape, AZStd::vector<RPI::PackedCompressedMorphTargetDelta>& deltas,
        AZStd::vector<RPI::PackedCompressedMorphTargetDelta>& mirroredDeltas)
    {
        const float* values = source.shapes + size_t(shape) * source.vertex_count * 9;
        float limit = 1.0e-6f;
        for (uint32_t i = 0; i < source.vertex_count; ++i)
        {
            for (uint32_t axis = 0; axis < 3; ++axis)
            {
                limit = AZStd::max(limit, std::fabs(values[size_t(i) * 9 + axis]));
            }
        }
        RPI::MorphTargetMetaAsset::MorphTarget target;
        target.m_meshIndex = surfaceIndex;
        target.m_startIndex = static_cast<uint32_t>(deltas.size());
        target.m_minPositionDelta = -limit;
        target.m_maxPositionDelta = limit;
        for (uint32_t i = 0; i < source.vertex_count; ++i)
        {
            const float* value = values + size_t(i) * 9;
            if (AZStd::all_of(value, value + 9, [](float v) { return v == 0.0f; }))
            {
                continue;
            }
            Vector3 position = Vector3::CreateFromFloat3(value);
            Vector3 normal = Vector3::CreateFromFloat3(value + 3);
            Vector3 tangent = Vector3::CreateFromFloat3(value + 6);
            const Vector3 baseNormal = Vector3::CreateFromFloat3(&surface.normals[size_t(i) * 3]);
            const Vector3 baseTangent = Vector3::CreateFromFloat3(&surface.tangents[size_t(i) * 4]);
            Vector3 bitangent = (baseNormal + normal).Cross(baseTangent + tangent) * surface.tangents[size_t(i) * 4 + 3] -
                Vector3::CreateFromFloat3(&surface.bitangents[size_t(i) * 3]);
            for (auto* list : { &deltas, &mirroredDeltas })
            {
                constexpr float frameLimit = RPI::MorphTargetDeltaConstants::s_tangentSpaceDeltaMax;
                RPI::CompressedMorphTargetDelta delta;
                delta.m_morphedVertexIndex = i;
                delta.m_positionX = Quantize<uint16_t>(position.GetX(), limit);
                delta.m_positionY = Quantize<uint16_t>(position.GetY(), limit);
                delta.m_positionZ = Quantize<uint16_t>(position.GetZ(), limit);
                delta.m_normalX = Quantize<uint8_t>(normal.GetX(), frameLimit);
                delta.m_normalY = Quantize<uint8_t>(normal.GetY(), frameLimit);
                delta.m_normalZ = Quantize<uint8_t>(normal.GetZ(), frameLimit);
                delta.m_tangentX = Quantize<uint8_t>(tangent.GetX(), frameLimit);
                delta.m_tangentY = Quantize<uint8_t>(tangent.GetY(), frameLimit);
                delta.m_tangentZ = Quantize<uint8_t>(tangent.GetZ(), frameLimit);
                delta.m_bitangentX = Quantize<uint8_t>(bitangent.GetX(), frameLimit);
                delta.m_bitangentY = Quantize<uint8_t>(bitangent.GetY(), frameLimit);
                delta.m_bitangentZ = Quantize<uint8_t>(bitangent.GetZ(), frameLimit);
                list->push_back(RPI::PackMorphTargetDelta(delta));
                for (Vector3* mirrored : { &position, &normal, &tangent, &bitangent })
                {
                    mirrored->SetX(-mirrored->GetX());
                }
            }
        }
        target.m_numVertices = static_cast<uint32_t>(deltas.size()) - target.m_startIndex;
        return target;
    }

    RPI::BufferAssetView CreateShapeBuffer(const AZStd::vector<RPI::PackedCompressedMorphTargetDelta>& deltas)
    {
        constexpr auto stride = static_cast<uint32_t>(sizeof(RPI::PackedCompressedMorphTargetDelta));
        RHI::BufferDescriptor descriptor;
        descriptor.m_bindFlags = RHI::BufferBindFlags::InputAssembly | RHI::BufferBindFlags::ShaderRead;
        descriptor.m_byteCount = deltas.size() * stride;
        descriptor.m_alignment = stride;
        const auto view = RHI::BufferViewDescriptor::CreateStructured(0, static_cast<uint32_t>(deltas.size()), stride);

        RPI::BufferAssetCreator creator;
        creator.Begin(Uuid::CreateRandom());
        creator.SetUseCommonPool(RPI::CommonBufferPoolType::StaticInputAssembly);
        creator.SetBuffer(deltas.data(), descriptor.m_byteCount, descriptor);
        creator.SetBufferViewDescriptor(view);
        Data::Asset<RPI::BufferAsset> asset;
        creator.End(asset);
        return RPI::BufferAssetView{ asset, view };
    }

    using LodAssets = AZStd::vector<Data::Asset<RPI::ModelLodAsset>>;

    // A level of detail of a whole mesh.
    struct MeshLevel
    {
        float error = 0.0f;
        AZStd::vector<uint32_t> lods; // for each surface: 0 = the full surface, otherwise 1 + the place in its lods
        uint64_t indexCount = 0;
    };

    // Atom switches all surfaces together, but each surface has lods with its own errors. This makes a level for each error, in which
    // every surface uses the simplest lod that is good enough. The first level is the full mesh. Of too many levels, the ones that save
    // the least are left out.
    AZStd::vector<MeshLevel> MergeLods(const SpeedAtomSceneSurface* surfaces, uint32_t surfaceCount)
    {
        AZStd::vector<float> errors;
        for (uint32_t s = 0; s < surfaceCount; ++s)
        {
            for (uint32_t i = 0; i < surfaces[s].lod_count; ++i)
            {
                errors.push_back(surfaces[s].lods[i].error);
            }
        }
        AZStd::sort(errors.begin(), errors.end());
        errors.erase(AZStd::unique(errors.begin(), errors.end()), errors.end());

        AZStd::vector<MeshLevel> levels(errors.size() + 1);
        for (size_t level = 0; level < levels.size(); ++level)
        {
            MeshLevel& target = levels[level];
            target.error = level > 0 ? errors[level - 1] : 0.0f;
            target.lods.resize(surfaceCount, 0);
            for (uint32_t s = 0; s < surfaceCount; ++s)
            {
                const SpeedAtomSceneSurface& surface = surfaces[s];
                uint32_t& lod = target.lods[s];
                while (level > 0 && lod < surface.lod_count && surface.lods[lod].error <= target.error)
                {
                    ++lod;
                }
                target.indexCount += lod > 0 ? surface.lods[lod - 1].index_count : surface.index_count;
            }
        }
        while (levels.size() > SPEED_ATOM_SCENE_MAX_LODS + 1)
        {
            // Without a level, the one before it is used up to the next one. The distance to an object is proportional to the error.
            size_t least = 1;
            double leastCost = 0.0;
            for (size_t i = 1; i + 1 < levels.size(); ++i)
            {
                const double more = double(levels[i - 1].indexCount) - double(levels[i].indexCount);
                const double cost = more * std::log((levels[i + 1].error + 1e-6) / (levels[i].error + 1e-6));
                if (i == 1 || cost < leastCost)
                {
                    least = i;
                    leastCost = cost;
                }
            }
            levels.erase(levels.begin() + least);
        }
        return levels;
    }

    Data::Asset<RPI::ModelAsset> FinishModel(const LodAssets& lods, uint32_t surfaceCount, const Data::Asset<RPI::MaterialAsset>& material)
    {
        RPI::ModelAssetCreator creator;
        creator.Begin(Uuid::CreateRandom());
        creator.SetName("SpeedHostMesh");
        for (uint32_t i = 0; i < surfaceCount; ++i)
        {
            RPI::ModelMaterialSlot slot;
            slot.m_stableId = i;
            slot.m_defaultMaterialAsset = material;
            creator.AddMaterialSlot(slot);
        }
        for (Data::Asset<RPI::ModelLodAsset> lod : lods)
        {
            creator.AddLodAsset(AZStd::move(lod));
        }
        Data::Asset<RPI::ModelAsset> model;
        creator.End(model);
        return model;
    }

    // A copy of the model mirrored along local X, for instances with a negative determinant: Atom would
    // otherwise draw their back faces.
    Data::Asset<RPI::ModelAsset> MirrorModel(const RPI::ModelAsset& source, const Data::Asset<RPI::MaterialAsset>& material)
    {
        RPI::ModelLodAssetCreator lod;
        lod.Begin(Uuid::CreateRandom());
        uint32_t slot = 0;
        for (const RPI::ModelLodAsset::Mesh& mesh : source.GetLodAssets()[0]->GetMeshes())
        {
            const auto indexSpan = mesh.GetIndexBufferTyped<uint32_t>();
            AZStd::vector<uint32_t> indices(indexSpan.begin(), indexSpan.end());
            for (size_t i = 0; i + 2 < indices.size(); i += 3)
            {
                AZStd::swap(indices[i + 1], indices[i + 2]);
            }
            const Aabb& bounds = mesh.GetAabb();
            lod.BeginMesh();
            lod.SetMeshAabb(Aabb::CreateFromMinMax(
                Vector3(-bounds.GetMax().GetX(), bounds.GetMin().GetY(), bounds.GetMin().GetZ()),
                Vector3(-bounds.GetMin().GetX(), bounds.GetMax().GetY(), bounds.GetMax().GetZ())));
            lod.SetMeshMaterialSlot(slot++);
            SurfaceBuffer buffer;
            const size_t indexList =
                buffer.Add(indices.data(), static_cast<uint32_t>(indices.size()), sizeof(uint32_t), RHI::Format::R32_UINT);
            AZStd::vector<size_t> streamLists;
            for (const RPI::ModelLodAsset::Mesh::StreamBufferInfo& stream : mesh.GetStreamBufferInfoList())
            {
                const RHI::BufferViewDescriptor& view = stream.m_bufferAssetView.GetBufferViewDescriptor();
                const auto bytes = stream.m_bufferAssetView.GetBufferAsset()->GetBuffer();
                AZStd::vector<float> data(size_t(view.m_elementCount) * view.m_elementSize / sizeof(float));
                std::memcpy(data.data(), bytes.data() + size_t(view.m_elementOffset) * view.m_elementSize, data.size() * sizeof(float));
                const Name& semantic = stream.m_semantic.m_name;
                const size_t stride = view.m_elementSize / sizeof(float);
                if (semantic == Name("POSITION") || semantic == Name("NORMAL") || semantic == Name("TANGENT") || semantic == Name("BITANGENT"))
                {
                    for (size_t i = 0; i < data.size(); i += stride)
                    {
                        data[i] = -data[i];
                    }
                }
                if (semantic == Name("TANGENT"))
                {
                    for (size_t i = 3; i < data.size(); i += stride)
                    {
                        data[i] = -data[i]; // mirroring flips the handedness of the tangent frame
                    }
                }
                streamLists.push_back(buffer.Add(data.data(), view.m_elementCount, view.m_elementSize, view.m_elementFormat));
            }
            buffer.Create();
            lod.SetMeshIndexBuffer(buffer.GetView(indexList));
            for (size_t i = 0; i < streamLists.size(); ++i)
            {
                const RPI::ModelLodAsset::Mesh::StreamBufferInfo& stream = mesh.GetStreamBufferInfoList()[i];
                lod.AddMeshStreamBuffer(stream.m_semantic, stream.m_customName, buffer.GetView(streamLists[i]));
            }
            lod.EndMesh();
        }
        LodAssets lods(1);
        if (!lod.End(lods[0]))
        {
            return {};
        }
        for (size_t level = 1; level < source.GetLodAssets().size(); ++level)
        {
            RPI::ModelLodAssetCreator simple;
            simple.Begin(Uuid::CreateRandom());
            uint32_t surface = 0;
            for (const RPI::ModelLodAsset::Mesh& mesh : source.GetLodAssets()[level]->GetMeshes())
            {
                const auto indexSpan = mesh.GetIndexBufferTyped<uint32_t>();
                AZStd::vector<uint32_t> indices(indexSpan.begin(), indexSpan.end());
                for (size_t i = 0; i + 2 < indices.size(); i += 3)
                {
                    AZStd::swap(indices[i + 1], indices[i + 2]);
                }
                AddMeshWithIndices(simple, lods[0]->GetMeshes()[surface], CreateIndexBuffer(indices), surface);
                ++surface;
            }
            Data::Asset<RPI::ModelLodAsset> asset;
            if (!simple.End(asset))
            {
                return {};
            }
            lods.push_back(AZStd::move(asset));
        }
        return FinishModel(lods, slot, material);
    }

    template<typename T>
    void SetProperty(RPI::Material& material, const char* name, const T& value)
    {
        const RPI::MaterialPropertyIndex index = material.FindPropertyIndex(Name(name));
        if (index.IsValid())
        {
            material.SetPropertyValue<T>(index, value);
        }
        else
        {
            std::printf("SPEED_ATOM_SCENE material property not found: %s\n", name);
        }
    }

    void SetEnumProperty(RPI::Material& material, const char* name, const char* value)
    {
        const RPI::MaterialPropertyIndex index = material.FindPropertyIndex(Name(name));
        if (!index.IsValid())
        {
            std::printf("SPEED_ATOM_SCENE material property not found: %s\n", name);
            return;
        }
        const uint32_t number = material.GetMaterialPropertiesLayout()->GetPropertyDescriptor(index)->GetEnumValue(Name(value));
        material.SetPropertyValue<uint32_t>(index, number);
    }
} // namespace

bool SceneHost::Init(RPI::Scene& scene, const AZStd::shared_ptr<Assets>& assets, std::string& error)
{
    m_scene = &scene;
    m_meshFp = scene.GetFeatureProcessor<MeshFp>();
    m_transformFp = scene.GetFeatureProcessor<Render::TransformServiceFeatureProcessorInterface>();
    m_directionalFp = scene.GetFeatureProcessor<DirectionalFp>();
    m_pointFp = scene.GetFeatureProcessor<PointFp>();
    m_decalFp = scene.GetFeatureProcessor<DecalFp>();
    m_diskFp = scene.GetFeatureProcessor<DiskFp>();
    m_quadFp = scene.GetFeatureProcessor<QuadFp>();
    m_iblFp = scene.GetFeatureProcessor<Render::ImageBasedLightFeatureProcessorInterface>();
    m_skyFp = scene.GetFeatureProcessor<Render::SkyBoxFeatureProcessorInterface>();
    m_skinFp = static_cast<SkinFp*>(scene.GetFeatureProcessor(RPI::FeatureProcessorId{ "AZ::Render::SkinnedMeshFeatureProcessor" }));
    m_displayMapperFp = scene.GetFeatureProcessor<Render::DisplayMapperFeatureProcessorInterface>();
    m_reflectionsFp = scene.GetFeatureProcessor<Render::SpecularReflectionsFeatureProcessorInterface>();
    m_probeFp = scene.GetFeatureProcessor<ProbeFp>();
    m_fogFp = scene.GetFeatureProcessor<Render::VolumetricFogFeatureProcessorInterface>();
    m_atmosphereFp = scene.GetFeatureProcessor<Render::SkyAtmosphereFeatureProcessorInterface>();
    auto* postFp = scene.GetFeatureProcessor<Render::PostProcessFeatureProcessorInterface>();
    // The producer keeps its settings under the same id.
    m_postSettings = postFp ? postFp->GetOrCreateSettingsInterface(EntityId(1)) : nullptr;
    if (!m_meshFp || !m_transformFp || !m_skinFp || !m_directionalFp || !m_pointFp || !m_diskFp || !m_quadFp || !m_iblFp || !m_skyFp || !m_displayMapperFp || !m_reflectionsFp ||
        !m_probeFp || !m_fogFp || !m_atmosphereFp || !m_postSettings)
    {
        error = "a feature processor needed by the host scene is not available";
        return false;
    }
    m_assets = assets;
    m_assets->hosts.push_back(this);
    if (!m_assets->defaultMaterial)
    {
        m_assets->defaultMaterial = RPI::Material::Create(m_assets->baseMaterial);
        if (!m_assets->defaultMaterial)
        {
            error = "cannot create the default material";
            return false;
        }
        // Matches the material Godot uses for surfaces without one.
        SpeedAtomSceneMaterial desc = {};
        desc.base_color[0] = desc.base_color[1] = desc.base_color[2] = 0.6f;
        desc.base_color[3] = 1.0f;
        desc.metallic = 0.2f;
        desc.roughness = 0.8f;
        desc.specular = 0.5f;
        desc.uv_scale[0] = desc.uv_scale[1] = 1.0f;
        ApplyMaterialProperties(*m_assets->defaultMaterial, desc);
        m_assets->pendingCompile.push_back(m_assets->defaultMaterial);
    }
    return true;
}

AZStd::shared_ptr<SceneHost::Assets> SceneHost::CreateAssets(std::string& error)
{
    auto assets = AZStd::make_shared<Assets>();
    assets->baseMaterial = RPI::AssetUtils::LoadAssetByProductPath<RPI::MaterialAsset>(kBaseMaterialPath, RPI::AssetUtils::TraceLevel::Error);
    if (!assets->baseMaterial.IsReady())
    {
        error = std::string("base material not found or not loadable: ") + kBaseMaterialPath;
        return nullptr;
    }
    assets->hostShaderMaterial = RPI::AssetUtils::LoadAssetByProductPath<RPI::MaterialAsset>(kHostShaderMaterialPath, RPI::AssetUtils::TraceLevel::Error);
    if (!assets->hostShaderMaterial.IsReady())
    {
        error = std::string("material not found or not loadable: ") + kHostShaderMaterialPath;
        return nullptr;
    }
    assets->enhancedHostShaderMaterial =
        RPI::AssetUtils::LoadAssetByProductPath<RPI::MaterialAsset>(kEnhancedHostShaderMaterialPath, RPI::AssetUtils::TraceLevel::Error);
    if (!assets->enhancedHostShaderMaterial.IsReady())
    {
        error = std::string("material not found or not loadable: ") + kEnhancedHostShaderMaterialPath;
        return nullptr;
    }
    return assets;
}

void SceneHost::Assets::CountFlags(uint32_t flags, bool added)
{
    const auto count = [flags, added](uint32_t& number, uint32_t mask)
    {
        if ((flags & mask) != 0)
        {
            number += added ? 1 : -1;
        }
    };
    count(screenReaders, SPEED_ATOM_MATERIAL_READS_SCREEN);
    count(enhancedMaterials, SPEED_ATOM_MATERIAL_ENHANCED);
    count(subsurfaceMaterials, SPEED_ATOM_MATERIAL_SUBSURFACE);
}

bool SceneHost::HasEnhancedMaterials() const
{
    return m_assets && m_assets->enhancedMaterials > 0;
}

bool SceneHost::HasSubsurfaceMaterials() const
{
    return m_assets && m_assets->subsurfaceMaterials > 0;
}

bool SceneHost::ReadsScreen() const
{
    return m_assets && m_assets->screenReaders > 0;
}

template<typename Function>
void SceneHost::ForEachInstance(Function&& function)
{
    for (auto& [id, entry] : m_instances)
    {
        function(entry);
    }
    for (auto& [id, group] : m_copies)
    {
        for (InstanceEntry& entry : group.copies)
        {
            function(entry);
        }
    }
}

void SceneHost::Shutdown()
{
    m_terrain.reset();
    ForEachInstance([this](InstanceEntry& entry) { ReleaseInstanceMesh(entry); });
    for (auto& [id, entry] : m_lights)
    {
        ReleaseLight(entry);
    }
    for (PointFp::LightHandle& light : m_freeShadowedPoints)
    {
        m_pointFp->ReleaseLight(light);
    }
    for (DiskFp::LightHandle& light : m_freeShadowedDisks)
    {
        m_diskFp->ReleaseLight(light);
    }
    for (auto& [id, entry] : m_probes)
    {
        if (!entry.handle.IsNull())
        {
            m_probeFp->RemoveReflectionProbe(entry.handle);
        }
    }
    for (auto& [id, entry] : m_decals)
    {
        m_decalFp->ReleaseDecal(entry.handle);
    }
    if (m_assets)
    {
        AZStd::erase(m_assets->hosts, this);
    }
    *this = SceneHost();
}

SpeedAtomStatus SceneHost::SetTerrain(const SpeedAtomSceneTerrain* terrain)
{
    if (terrain == nullptr)
    {
        m_terrain.reset();
        return SPEED_ATOM_OK;
    }
    if (!HostTerrain::IsValid(*terrain))
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid terrain description");
    }
    if (!m_terrain)
    {
        m_terrain = HostTerrain::Create(*m_scene);
        if (!m_terrain)
        {
            return Fail(SPEED_ATOM_INVALID_ARGUMENT, "another world already has a terrain, or files of Atom are missing");
        }
    }
    m_terrain->Set(*terrain);
    return SPEED_ATOM_OK;
}

SpeedAtomStatus SceneHost::SetTerrainRegion(int32_t x, int32_t z, const SpeedAtomSceneTerrainRegion* region)
{
    if (!m_terrain)
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "there is no terrain");
    }
    if (region == nullptr)
    {
        m_terrain->RemoveRegion(x, z);
        return SPEED_ATOM_OK;
    }
    const Data::Instance<RPI::Image> color = region->color_texture != 0 ? FindTexture(region->color_texture) : nullptr;
    const Data::Instance<RPI::Image> normal = region->normal_texture != 0 ? FindTexture(region->normal_texture) : nullptr;
    return m_terrain->SetRegion(x, z, *region, color, normal) ? SPEED_ATOM_OK : Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid terrain region");
}

void SceneHost::UpdateTerrain()
{
    if (!m_terrain)
    {
        return;
    }
    AZStd::vector<HostTerrain::Material> materials;
    materials.reserve(m_terrain->GetLayers().size());
    for (const uint64_t id : m_terrain->GetLayers())
    {
        materials.push_back(id != 0 ? FindMaterial(id) : m_assets->defaultMaterial);
    }
    m_terrain->UpdateLayers(materials);
}

void SceneHost::CompileMaterials()
{
    // A material can be compiled once per frame; whatever is refused now is retried for the next frame.
    AZStd::erase_if(m_assets->pendingCompile, [](const Data::Instance<RPI::Material>& material)
    {
        return !material->NeedsCompile() || material->Compile();
    });
}

bool SceneHost::UsesAutoExposure() const
{
    return m_environments[m_environment].autoExposureSpeed > 0.0f;
}

void SceneHost::UpdateAutoExposure()
{
    EnvironmentEntry& environment = m_environments[m_environment];
    // Without auto exposure Atom moves back to no correction, which must not take time either.
    constexpr float immediately = 1.0e6f;
    const bool jump = environment.autoExposureJumpFrames > 0 || environment.autoExposureSpeed == 0.0f;
    if (environment.autoExposureJumpFrames > 0)
    {
        --environment.autoExposureJumpFrames;
    }
    auto* exposureControl = m_postSettings->GetOrCreateExposureControlSettingsInterface();
    const float speed = jump ? immediately : environment.autoExposureSpeed;
    if (exposureControl->GetEyeAdaptationSpeedUp() != speed)
    {
        exposureControl->SetEyeAdaptationSpeedUp(speed);
        exposureControl->SetEyeAdaptationSpeedDown(speed);
        m_postSettings->OnConfigChanged();
    }
}

void SceneHost::StartPendingSkins()
{
    if (!m_hasPendingSkins)
    {
        return;
    }
    m_hasPendingSkins = false;
    for (auto& [id, entry] : m_instances)
    {
        if (!entry.skin || !entry.skin->output || entry.skin->handle.IsValid())
        {
            continue;
        }
        const AZStd::vector<float> matrices = PoseMatrices(entry);
        RPI::CommonBufferDescriptor buffer;
        buffer.m_poolType = RPI::CommonBufferPoolType::ReadOnly;
        buffer.m_bufferName = "SpeedHostPose";
        buffer.m_bufferData = matrices.data();
        buffer.m_byteCount = matrices.size() * sizeof(float);
        buffer.m_elementSize = 12 * sizeof(float);

        SkinFp::SkinnedMeshHandleDescriptor descriptor;
        descriptor.m_inputBuffers = entry.skin->inputs;
        descriptor.m_instance = entry.skin->output;
        // Entries never move inside the map, and the skin is always released before the mesh.
        descriptor.m_meshHandle = AZStd::shared_ptr<MeshFp::MeshHandle>(&entry.handle, [](MeshFp::MeshHandle*) {});
        descriptor.m_boneTransforms = RPI::BufferSystemInterface::Get()->CreateBufferFromCommonPool(buffer);
        if (descriptor.m_boneTransforms)
        {
            entry.skin->handle = m_skinFp->AcquireSkinnedMesh(descriptor);
        }
        ApplyShapeWeights(*entry.skin);
        // Atom finds the skinning shaders in a render pipeline. Without one, try again next frame.
        m_hasPendingSkins = m_hasPendingSkins || !entry.skin->handle.IsValid();
    }
}

void SceneHost::SetShadowCamera(const ::Camera::Configuration& configuration, const Transform& transform)
{
    for (auto& [id, entry] : m_lights)
    {
        if (entry.type == SPEED_ATOM_LIGHT_DIRECTIONAL)
        {
            m_directionalFp->SetCameraConfiguration(entry.directional, configuration);
            m_directionalFp->SetCameraTransform(entry.directional, transform);
        }
    }
}

SpeedAtomStatus SceneHost::SetTexture(uint64_t id, const SpeedAtomSceneTexture& texture)
{
    const RHI::Format format = ToFormat(texture.format);
    if (format == RHI::Format::Unknown || texture.format > SPEED_ATOM_TEXTURE_RGBA32F || !texture.data || texture.width == 0 || texture.height == 0 ||
        texture.width > kMaxTextureSize || texture.height > kMaxTextureSize)
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid texture description");
    }
    uint32_t fullChain = 1;
    const bool is3D = texture.kind == SPEED_ATOM_TEXTURE_KIND_3D;
    const bool isArray = texture.kind == SPEED_ATOM_TEXTURE_KIND_ARRAY;
    const bool isCube = texture.kind == SPEED_ATOM_TEXTURE_KIND_CUBE;
    for (uint32_t size = AZStd::max(AZStd::max(texture.width, texture.height), is3D ? texture.depth : 1u); size > 1; size >>= 1)
    {
        ++fullChain;
    }
    const bool isBlockFormat = texture.format >= SPEED_ATOM_TEXTURE_BC1 && texture.format <= SPEED_ATOM_TEXTURE_BC7_SRGB;
    if (texture.mip_count == 0 || texture.mip_count > fullChain || (isBlockFormat && (texture.width % 4 != 0 || texture.height % 4 != 0)))
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid texture size or mip count (%ux%u, %u mips)", texture.width, texture.height, texture.mip_count);
    }
    if (texture.kind > SPEED_ATOM_TEXTURE_KIND_CUBE || texture.reserved != 0 || texture.depth > kMaxTextureSize3D ||
        (texture.depth != 0) != (is3D || isArray) || (isCube && texture.width != texture.height) ||
        (is3D && (isBlockFormat || texture.width > kMaxTextureSize3D || texture.height > kMaxTextureSize3D)))
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid texture of kind %u (%ux%ux%u)", texture.kind, texture.width, texture.height,
            texture.depth);
    }
    RHI::ImageDescriptor descriptor = is3D
        ? RHI::ImageDescriptor::Create3D(RHI::ImageBindFlags::ShaderRead, texture.width, texture.height, texture.depth, format)
        : (isCube ? RHI::ImageDescriptor::CreateCubemap(RHI::ImageBindFlags::ShaderRead, texture.width, format)
                  : RHI::ImageDescriptor::Create2D(RHI::ImageBindFlags::ShaderRead, texture.width, texture.height, format));
    if (isArray)
    {
        descriptor.m_arraySize = static_cast<uint16_t>(texture.depth);
    }
    descriptor.m_mipLevels = static_cast<uint16_t>(texture.mip_count);
    const auto asset = CreateImageAsset(descriptor, texture.data, texture.data_size, isArray);
    Data::Instance<RPI::Image> image = asset.IsReady() ? RPI::StreamingImage::FindOrCreate(asset) : nullptr;
    if (!image)
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "cannot create a %ux%u texture of format %u from %llu bytes", texture.width, texture.height,
            texture.format, static_cast<unsigned long long>(texture.data_size));
    }
    m_assets->textures[id] = image;
    return SPEED_ATOM_OK;
}

SpeedAtomStatus SceneHost::SetHostTexture(uint64_t id, const SpeedAtomSceneHostTexture& texture)
{
    const RHI::Format format = ToFormat(texture.format);
    const bool is3D = texture.kind == SPEED_ATOM_TEXTURE_KIND_3D;
    const bool isArray = texture.kind == SPEED_ATOM_TEXTURE_KIND_ARRAY;
    const bool isCube = texture.kind == SPEED_ATOM_TEXTURE_KIND_CUBE;
    bool valid = format != RHI::Format::Unknown && texture.resource && texture.memory && texture.width > 0 && texture.height > 0 &&
        texture.width <= kMaxTextureSize && texture.height <= kMaxTextureSize && texture.mip_count > 0 &&
        texture.mip_count <= RHI::Limits::Image::MipCountMax && texture.kind <= SPEED_ATOM_TEXTURE_KIND_CUBE && texture.reserved == 0 &&
        texture.depth <= kMaxTextureSize3D && (texture.depth != 0) == (is3D || isArray) && (!isCube || texture.width == texture.height);
    DX12::ImagePool::HostImage hostImage;
    for (uint32_t i = 0; i < 4; ++i)
    {
        valid = valid && texture.channels[i] <= SPEED_ATOM_CHANNEL_ONE;
        hostImage.m_channels[i] = texture.channels[i];
    }
    if (!valid)
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid texture of the host (format %u, %ux%u, %u mips, kind %u)", texture.format, texture.width,
            texture.height, texture.mip_count, texture.kind);
    }
    hostImage.m_resource = static_cast<ID3D12Resource*>(texture.resource);
    hostImage.m_allocation = static_cast<D3D12MA::Allocation*>(texture.memory);

    RPI::CreateAttachmentImageRequest request;
    request.m_imageName = Name("SpeedHostTexture");
    request.m_imagePool = RPI::ImageSystemInterface::Get()->GetSystemAttachmentPool().get();
    request.m_imageDescriptor = is3D
        ? RHI::ImageDescriptor::Create3D(RHI::ImageBindFlags::ShaderRead, texture.width, texture.height, texture.depth, format)
        : (isCube ? RHI::ImageDescriptor::CreateCubemap(RHI::ImageBindFlags::ShaderRead, texture.width, format)
                  : RHI::ImageDescriptor::Create2D(RHI::ImageBindFlags::ShaderRead, texture.width, texture.height, format));
    if (isArray)
    {
        request.m_imageDescriptor.m_arraySize = static_cast<uint16_t>(texture.depth);
    }
    request.m_imageDescriptor.m_mipLevels = static_cast<uint16_t>(texture.mip_count);
    RHI::ImageViewDescriptor view = isCube ? RHI::ImageViewDescriptor::CreateCubemap() : RHI::ImageViewDescriptor{};
    view.m_isArray = isArray ? 1 : view.m_isArray; // also with a single layer
    request.m_imageViewDescriptor = &view;
    DX12::ImagePool::SetHostImage(&hostImage);
    const Data::Instance<RPI::AttachmentImage> image = RPI::AttachmentImage::Create(request);
    DX12::ImagePool::SetHostImage(nullptr);
    if (!image)
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "cannot use a texture of the host (format %u, %ux%u)", texture.format, texture.width, texture.height);
    }
    m_assets->textures[id] = image;
    return SPEED_ATOM_OK;
}

SpeedAtomStatus SceneHost::CreateSharedTexture(uint64_t id, uint32_t format, uint32_t width, uint32_t height, uint64_t& handle)
{
    if (format < SPEED_ATOM_TEXTURE_RGBA16F || format > SPEED_ATOM_TEXTURE_RGBA32F || width == 0 || height == 0 || width > kMaxTextureSize ||
        height > kMaxTextureSize)
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid shared texture (format %u, %ux%u)", format, width, height);
    }
    const RHI::Format imageFormat = ToFormat(format);
    SharedImage image = CreateSharedImage("SpeedHostTexture",
        RHI::ImageDescriptor::Create2D(RHI::ImageBindFlags::Color | RHI::ImageBindFlags::ShaderReadWrite, width, height, imageFormat),
        RHI::ImageViewDescriptor::Create(imageFormat, 0, 0));
    if (!image.image)
    {
        return Fail(SPEED_ATOM_SHARING_UNSUPPORTED, "cannot create a shared texture of %ux%u", width, height);
    }
    handle = image.handle.ForHost();
    m_assets->textures[id] = image.image;
    m_assets->newTextureHandle = AZStd::move(image.handle);
    return SPEED_ATOM_OK;
}

void SceneHost::RemoveTexture(uint64_t id)
{
    m_assets->textures.erase(id);
}

Data::Instance<RPI::Image> SceneHost::FindTexture(uint64_t id) const
{
    const auto found = m_assets->textures.find(id);
    return found != m_assets->textures.end() ? found->second : nullptr;
}

Data::Instance<RPI::Material> SceneHost::FindMaterial(uint64_t id) const
{
    const auto found = m_assets->materials.find(id);
    if (found == m_assets->materials.end())
    {
        m_assets->missingMaterials.insert(id);
        return m_assets->defaultMaterial;
    }
    return found->second.material;
}

static uint64_t GetSimilarityKey(const SpeedAtomSceneMaterial& desc)
{
    return (uint64_t(desc.opacity_mode) << 32) | desc.flags;
}

// Creating a material from its asset runs all scripts of Atom's material type. A copy only has to handle what is different.
Data::Instance<RPI::Material> SceneHost::CopySimilarMaterial(const SpeedAtomSceneMaterial& desc) const
{
    const auto ofShader = m_assets->similarMaterials.find(desc.shader);
    if (ofShader == m_assets->similarMaterials.end())
    {
        return nullptr;
    }
    const auto similar = ofShader->second.find(GetSimilarityKey(desc));
    const auto source = similar != ofShader->second.end() ? m_assets->materials.find(similar->second) : m_assets->materials.end();
    if (source == m_assets->materials.end() || source->second.shader != desc.shader || !source->second.type.empty() || source->second.flags != desc.flags ||
        source->second.opacityMode != desc.opacity_mode)
    {
        return nullptr;
    }
    return RPI::Material::CreateCopy(source->second.material);
}

// Which kinds of light reach a material.
static void ApplyLighting(RPI::Material& material, uint32_t flags)
{
    const bool lit = (flags & SPEED_ATOM_MATERIAL_UNSHADED) == 0;
    for (const char* name : { "general.enableDirectionalLights", "general.enablePunctualLights", "general.enableAreaLights" })
    {
        SetProperty<bool>(material, name, lit);
    }
    SetProperty<bool>(material, "general.enableIBL", lit && (flags & SPEED_ATOM_MATERIAL_NO_AMBIENT) == 0);
    SetProperty<bool>(material, "general.enableShadows", (flags & SPEED_ATOM_MATERIAL_NO_RECEIVED_SHADOWS) == 0);
}

void SceneHost::ApplyMaterialProperties(RPI::Material& material, const SpeedAtomSceneMaterial& desc)
{
    const auto setTexture = [&](const char* mapName, const char* useName, uint64_t id)
    {
        const Data::Instance<RPI::Image> image = FindTexture(id);
        SetProperty<Data::Instance<RPI::Image>>(material, mapName, image);
        if (useName)
        {
            SetProperty<bool>(material, useName, image != nullptr);
        }
        return image != nullptr;
    };
    const bool unshaded = (desc.flags & SPEED_ATOM_MATERIAL_UNSHADED) != 0;

    // The color of an unshaded surface is its emission, see below. Black does not reflect any light.
    SetProperty<Color>(material, "baseColor.color",
        unshaded ? Color(0.0f, 0.0f, 0.0f, 1.0f) : Color(desc.base_color[0], desc.base_color[1], desc.base_color[2], 1.0f));
    const bool hasBaseTexture = setTexture("baseColor.textureMap", "baseColor.useTexture", desc.base_color_texture);
    SetProperty<bool>(material, "vertexColor.enable", (desc.flags & SPEED_ATOM_MATERIAL_VERTEX_COLOR) != 0);

    SetProperty<float>(material, "metallic.factor", desc.metallic);
    setTexture("metallic.textureMap", "metallic.useTexture", desc.metallic_texture);
    SetProperty<float>(material, "roughness.factor", desc.roughness);
    SetProperty<float>(material, "roughness.lowerBound", 0.0f);
    SetProperty<float>(material, "roughness.upperBound", desc.roughness);
    setTexture("roughness.textureMap", "roughness.useTexture", desc.roughness_texture);
    SetProperty<float>(material, "specularF0.factor", desc.specular);
    SetProperty<float>(material, "normal.factor", desc.normal_strength);
    setTexture("normal.textureMap", "normal.useTexture", desc.normal_texture);
    SetProperty<float>(material, "occlusion.diffuseFactor", desc.occlusion_strength);
    setTexture("occlusion.diffuseTextureMap", "occlusion.diffuseUseTexture", desc.occlusion_texture);

    // An unshaded surface ignores all lights and emits its own colour.
    const float* emission = unshaded ? desc.base_color : desc.emission;
    const float strength = AZStd::max(emission[0], AZStd::max(emission[1], emission[2]));
    SetProperty<bool>(material, "emissive.enable", strength > 0.0f);
    if (strength > 0.0f)
    {
        // The property is an exposure value; 2^EV / 8 is the radiance.
        SetProperty<float>(material, "emissive.intensity", AZStd::clamp(std::log2(strength * 8.0f), -10.0f, 20.0f));
        SetProperty<Color>(material, "emissive.color", Color(emission[0] / strength, emission[1] / strength, emission[2] / strength, 1.0f));
    }
    setTexture("emissive.textureMap", "emissive.useTexture", unshaded ? desc.base_color_texture : desc.emission_texture);
    ApplyLighting(material, desc.flags);

    // Godot's alpha fades everything out. Without a source for it in the surface this is a pane of glass, which keeps its reflections.
    const bool fades = unshaded || desc.base_color_texture != 0 || (desc.flags & SPEED_ATOM_MATERIAL_VERTEX_COLOR) != 0;
    const bool blended = desc.opacity_mode == SPEED_ATOM_OPACITY_BLENDED || desc.opacity_mode == SPEED_ATOM_OPACITY_TINTED;
    SetProperty<float>(material, "opacity.alphaAffectsSpecular", blended && fades ? 1.0f : 0.0f);
    SetProperty<float>(material, "emissive.affectedByAlpha", blended ? 1.0f : 0.0f);

    SetProperty<bool>(material, "general.doubleSided", (desc.flags & SPEED_ATOM_MATERIAL_DOUBLE_SIDED) != 0);
    SetEnumProperty(material, "opacity.alphaSource", hasBaseTexture ? "Packed" : "None");
    switch (desc.opacity_mode)
    {
    case SPEED_ATOM_OPACITY_CUTOUT:
        SetEnumProperty(material, "opacity.mode", "Cutout");
        // A threshold above 1 cuts out everything. Atom only cuts out what is below the threshold, so do not clamp to 1.
        SetProperty<float>(material, "opacity.factor", 1.0f - AZStd::clamp(desc.alpha_threshold, 0.0f, 1.01f));
        break;
    case SPEED_ATOM_OPACITY_BLENDED:
    case SPEED_ATOM_OPACITY_TINTED:
        SetEnumProperty(material, "opacity.mode", desc.opacity_mode == SPEED_ATOM_OPACITY_TINTED ? "TintedTransparent" : "Blended");
        SetProperty<float>(material, "opacity.factor", AZStd::clamp(desc.base_color[3], 0.0f, 1.0f));
        break;
    default:
        SetEnumProperty(material, "opacity.mode", "Opaque");
        break;
    }

    SetProperty<Vector2>(material, "uv.center", Vector2(0.0f, 0.0f));
    SetProperty<float>(material, "uv.tileU", desc.uv_scale[0]);
    SetProperty<float>(material, "uv.tileV", desc.uv_scale[1]);
    SetProperty<float>(material, "uv.offsetU", desc.uv_offset[0]);
    SetProperty<float>(material, "uv.offsetV", desc.uv_offset[1]);
}

// Changes how the transparent pass adds the material to the image. The colors are already multiplied with the opacity.
static void SetBlending(RPI::Material& material, uint32_t flags)
{
    if ((flags & (SPEED_ATOM_MATERIAL_ADD | SPEED_ATOM_MATERIAL_SUBTRACT | SPEED_ATOM_MATERIAL_MULTIPLY | SPEED_ATOM_MATERIAL_NO_DEPTH_TEST)) == 0)
    {
        return;
    }
    const Name transparent("transparent");
    // Has to match TransparentBlending of TransparentFog.azsli.
    constexpr uint32_t mix = 0;
    constexpr uint32_t add = 1;
    constexpr uint32_t multiply = 2;
    const bool adds = (flags & (SPEED_ATOM_MATERIAL_ADD | SPEED_ATOM_MATERIAL_SUBTRACT)) != 0;
    const uint32_t blending = adds ? add : (flags & SPEED_ATOM_MATERIAL_MULTIPLY) != 0 ? multiply : mix;
    material.SetSystemShaderOption(Name("o_transparentBlending"), RPI::ShaderOptionValue{ blending });
    material.ForAllShaderItemsWriteable(
        [&](RPI::ShaderCollection::Item& item)
        {
            if (item.GetShaderAsset()->GetDrawListName() != transparent)
            {
                return true;
            }
            RHI::RenderStates& states = *item.GetRenderStatesOverlay();
            RHI::TargetBlendState& blend = states.m_blendState.m_targets[0];
            if (flags & (SPEED_ATOM_MATERIAL_ADD | SPEED_ATOM_MATERIAL_SUBTRACT))
            {
                blend.m_blendDest = RHI::BlendFactor::One;
                blend.m_blendOp = (flags & SPEED_ATOM_MATERIAL_ADD) ? RHI::BlendOp::Add : RHI::BlendOp::SubtractReverse;
                // The same alpha as in Godot.
                blend.m_blendAlphaSource = RHI::BlendFactor::AlphaSource;
                blend.m_blendAlphaDest = RHI::BlendFactor::One;
                blend.m_blendAlphaOp = blend.m_blendOp;
            }
            else if (flags & SPEED_ATOM_MATERIAL_MULTIPLY)
            {
                blend.m_blendSource = RHI::BlendFactor::ColorDest;
                blend.m_blendDest = RHI::BlendFactor::Zero;
                blend.m_blendAlphaSource = RHI::BlendFactor::AlphaDest;
                blend.m_blendAlphaDest = RHI::BlendFactor::Zero;
            }
            if (flags & SPEED_ATOM_MATERIAL_NO_DEPTH_TEST)
            {
                states.m_depthStencilState.m_depth.m_func = RHI::ComparisonFunc::Always;
            }
            return true;
        });
}

// Only for a material that is compiled: compiling lets Atom's own script set the culling when the property for two sides is new.
static void ShowOnlyBack(RPI::Material& material)
{
    material.ForAllShaderItemsWriteable(
        [](RPI::ShaderCollection::Item& item)
        {
            item.GetRenderStatesOverlay()->m_rasterState.m_cullMode = RHI::CullMode::Front;
            return true;
        });
}

bool SceneHost::HostBuffer::Set(const AZStd::vector<uint8_t>& bytes)
{
    if (buffer && bytes.size() == contents.size())
    {
        if (bytes != contents && !buffer->UpdateData(bytes.data(), bytes.size()))
        {
            return false;
        }
        contents = bytes;
        return true;
    }
    RPI::CommonBufferDescriptor descriptor;
    descriptor.m_poolType = RPI::CommonBufferPoolType::ReadOnly;
    descriptor.m_bufferName = "SpeedHostValues";
    descriptor.m_bufferData = bytes.data();
    descriptor.m_byteCount = bytes.size();
    descriptor.m_elementSize = sizeof(uint32_t);
    descriptor.m_elementFormat = RHI::Format::R32_UINT;
    buffer = RPI::BufferSystemInterface::Get()->CreateBufferFromCommonPool(descriptor);
    view = buffer ? buffer->GetRHIBuffer()->GetBufferView(RHI::BufferViewDescriptor::CreateRaw(0, static_cast<uint32_t>(bytes.size()))) : nullptr;
    contents = view ? bytes : AZStd::vector<uint8_t>();
    return view != nullptr;
}

uint32_t SceneHost::HostBuffer::GetIndex() const
{
    return view->GetDeviceBufferView(RHI::MultiDevice::DefaultDeviceIndex)->GetBindlessReadIndex();
}

static RHI::Ptr<DX12::ShaderStageFunction> CreateStage(RHI::ShaderStage stage, const SpeedAtomSceneShaderStage& source)
{
    if (source.code_size == 0)
    {
        return nullptr;
    }
    const auto* code = static_cast<const uint8_t*>(source.code);
    RHI::Ptr<DX12::ShaderStageFunction> function = DX12::ShaderStageFunction::Create(stage);
    function->SetByteCode(DX12::ShaderSubStage::Default, AZStd::vector<uint8_t>(code, code + source.code_size));
    DX12::ShaderStageFunction::SpecializationOffsets offsets;
    for (uint32_t i = 0; i < source.offset_count; ++i)
    {
        offsets[source.offsets[i * 2]] = source.offsets[i * 2 + 1];
    }
    function->SetSpecializationOffsets(DX12::ShaderSubStage::Default, offsets);
    function->Finalize();
    return function;
}

static AZStd::string GetShaderKey(const RPI::ShaderAsset& shader)
{
    AZStd::string name = shader.GetName().GetStringView();
    AZStd::to_lower(name.begin(), name.end());
    return name;
}

SpeedAtomStatus SceneHost::SetShader(uint64_t id, const SpeedAtomSceneShader* shaders, uint32_t shaderCount)
{
    if (!shaders || shaderCount == 0)
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "a shader without code");
    }
    const bool isEnhanced = shaders[0].name && AZStd::string_view(shaders[0].name).starts_with(kEnhancedHostShaderPrefix);
    const Data::Instance<RPI::Material> material = RPI::Material::Create(m_assets->GetHostShaderMaterial(isEnhanced));
    if (!material)
    {
        return Fail(SPEED_ATOM_INTERNAL, "cannot create a material");
    }
    HostShaders result;
    for (uint32_t i = 0; i < shaderCount; ++i)
    {
        const SpeedAtomSceneShader& source = shaders[i];
        if (source.struct_size != sizeof(source) || !source.name || !source.vertex.code || source.vertex.code_size == 0 ||
            (source.fragment.code_size != 0 && !source.fragment.code))
        {
            return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid shader description");
        }
        Data::Asset<RPI::ShaderAsset> original;
        material->ForAllShaderItems(
            [&](const Name&, const RPI::ShaderCollection::Item& item)
            {
                if (GetShaderKey(*item.GetShaderAsset()) == source.name)
                {
                    original = item.GetShaderAsset();
                }
                return !original;
            });
        if (!original)
        {
            return Fail(SPEED_ATOM_INVALID_ARGUMENT, "the material type has no shader %s", source.name);
        }
        Data::Asset<RPI::ShaderVariantAsset> variant;
        Data::Asset<RPI::ShaderAsset> shader;
        RPI::ShaderVariantAssetCreator variantCreator;
        RPI::ShaderAssetCreator shaderCreator;
        const bool created = variantCreator.Create(CreateStage(RHI::ShaderStage::Vertex, source.vertex),
            CreateStage(RHI::ShaderStage::Fragment, source.fragment), original->GetRootVariantAsset()->GetShaderVariantId(), variant);
        if (created)
        {
            shaderCreator.CloneWithRootVariant(Uuid::CreateRandom(), *original, variant);
        }
        if (!created || !shaderCreator.End(shader))
        {
            return Fail(SPEED_ATOM_INTERNAL, "cannot create the shader %s", source.name);
        }
        result[source.name] = shader;
    }
    m_assets->shaders[id] = AZStd::move(result);
    return SPEED_ATOM_OK;
}

void SceneHost::RemoveShader(uint64_t id)
{
    m_assets->shaders.erase(id);
    m_assets->similarMaterials.erase(id);
}

SpeedAtomStatus SceneHost::SetShaderGlobals(float time, const void* values, uint32_t valuesSize)
{
    if (!std::isfinite(time) || !values || valuesSize < 16 || valuesSize % 4 != 0 || valuesSize > kMaxSharedHostValues)
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid values for shaders");
    }
    const auto* bytes = static_cast<const uint8_t*>(values);
    if (!m_assets->shaderGlobals.Set(AZStd::vector<uint8_t>(bytes, bytes + valuesSize)))
    {
        return Fail(SPEED_ATOM_INTERNAL, "cannot create a buffer for the values of shaders");
    }
    static const Name timeName("m_hostTime");
    static const Name globalsName("m_hostGlobals");
    RHI::ShaderInputNameIndex timeIndex(timeName);
    RHI::ShaderInputNameIndex globalsIndex(globalsName);
    const Data::Instance<RPI::ShaderResourceGroup> srg = m_scene->GetShaderResourceGroup();
    if (!srg || !srg->SetConstant(timeIndex, Vector2(time, m_shaderTime)) || !srg->SetConstant(globalsIndex, m_assets->shaderGlobals.GetIndex()))
    {
        return Fail(SPEED_ATOM_INTERNAL, "the shaders have no place for the values of the host");
    }
    m_shaderTime = time;
    return SPEED_ATOM_OK;
}

SpeedAtomStatus SceneHost::SetCompilingInBackground(bool enabled)
{
    m_scene->SetCompilingInBackground(enabled);
    return SPEED_ATOM_OK;
}

// Fills in the values of a material with a shader of the host.
bool SceneHost::ApplyHostShader(MaterialEntry& entry, const SpeedAtomSceneMaterial& desc)
{
    const auto* values = static_cast<const uint8_t*>(desc.values);
    AZStd::vector<uint8_t> bytes(values, values + desc.values_size);
    AZStd::vector<Data::Instance<RPI::Image>> images;
    for (uint32_t i = 0; i < desc.texture_count; ++i)
    {
        Data::Instance<RPI::Image> image = FindTexture(desc.textures[i]);
        if (!image)
        {
            return false;
        }
        const uint32_t index = image->GetImageView()->GetDeviceImageView(RHI::MultiDevice::DefaultDeviceIndex)->GetBindlessReadIndex();
        const auto* indexBytes = reinterpret_cast<const uint8_t*>(&index);
        bytes.insert(bytes.end(), indexBytes, indexBytes + sizeof(index));
        images.push_back(AZStd::move(image));
    }
    bytes.resize(AZStd::max<size_t>((bytes.size() + 15) & ~size_t(15), 16));
    if (!entry.values.Set(bytes))
    {
        return false;
    }
    entry.images = AZStd::move(images);

    RPI::Material& material = *entry.material;
    SetProperty<uint32_t>(material, "host.buffer", entry.values.GetIndex());
    SetEnumProperty(material, "opacity.mode",
        desc.opacity_mode == SPEED_ATOM_OPACITY_CUTOUT ? "Cutout" : (desc.opacity_mode == SPEED_ATOM_OPACITY_BLENDED ? "Blended" : "Opaque"));
    SetProperty<bool>(material, "general.doubleSided", (desc.flags & SPEED_ATOM_MATERIAL_DOUBLE_SIDED) != 0);
    ApplyLighting(material, desc.flags);
    SetProperty<bool>(material, "opacity.writesDepth", (desc.flags & SPEED_ATOM_MATERIAL_WRITES_DEPTH) != 0);
    SetProperty<bool>(material, "features.clearCoat", (desc.flags & SPEED_ATOM_MATERIAL_CLEAR_COAT) != 0);
    if ((desc.flags & SPEED_ATOM_MATERIAL_ENHANCED) != 0)
    {
        SetProperty<bool>(material, "features.anisotropy", (desc.flags & SPEED_ATOM_MATERIAL_ANISOTROPY) != 0);
        SetProperty<bool>(material, "features.subsurface", (desc.flags & SPEED_ATOM_MATERIAL_SUBSURFACE) != 0);
        SetEnumProperty(material, "features.transmission",
            (desc.flags & SPEED_ATOM_MATERIAL_TRANSMITTANCE) != 0 ? "ThinObject"
                                                                  : ((desc.flags & SPEED_ATOM_MATERIAL_BACKLIGHT) != 0 ? "ThickObject" : "None"));
    }
    return true;
}

SpeedAtomStatus SceneHost::SetMaterial(uint64_t id, const SpeedAtomSceneMaterial& desc)
{
    const auto hostShaders = m_assets->shaders.find(desc.shader);
    if (desc.shader != 0 &&
        (hostShaders == m_assets->shaders.end() || desc.values_size > kMaxHostValues || desc.values_size % 16 != 0 || desc.texture_count > kMaxHostTextures ||
            (desc.values_size != 0 && !desc.values) || (desc.texture_count != 0 && !desc.textures)))
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid description of a material with a shader");
    }
    constexpr uint32_t blendFlags = SPEED_ATOM_MATERIAL_ADD | SPEED_ATOM_MATERIAL_SUBTRACT | SPEED_ATOM_MATERIAL_MULTIPLY;
    if (desc.opacity_mode == SPEED_ATOM_OPACITY_TINTED && (desc.shader != 0 || (desc.flags & blendFlags) != 0))
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "tinted glass cannot have a shader or another way of blending");
    }
    if (desc.opacity_mode > SPEED_ATOM_OPACITY_TINTED || !AllFinite(&desc.alpha_threshold, 1) || !AllFinite(desc.base_color, 4) ||
        !AllFinite(desc.emission, 3) || !AllFinite(&desc.metallic, 1) || !AllFinite(&desc.roughness, 1) || !AllFinite(&desc.specular, 1) ||
        !AllFinite(&desc.normal_strength, 1) || !AllFinite(&desc.occlusion_strength, 1) || !AllFinite(desc.uv_scale, 2) ||
        !AllFinite(desc.uv_offset, 2))
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid material description");
    }
    MaterialEntry& entry = m_assets->materials[id];
    const bool isNew = !entry.material;
    const bool replace = !entry.material || entry.flags != desc.flags || entry.opacityMode != desc.opacity_mode || entry.shader != desc.shader ||
        !entry.type.empty() ||
        entry.material->GetSortKeyOffset() != desc.render_priority;
    bool isCopy = false;
    if (replace)
    {
        Data::Instance<RPI::Material> copy = CopySimilarMaterial(desc);
        isCopy = copy != nullptr;
        entry.material = isCopy ? copy : RPI::Material::Create(
            desc.shader != 0 ? m_assets->GetHostShaderMaterial((desc.flags & SPEED_ATOM_MATERIAL_ENHANCED) != 0) : m_assets->baseMaterial);
        if (!entry.material)
        {
            RemoveMaterial(id);
            return Fail(SPEED_ATOM_INTERNAL, "cannot create a material");
        }
        entry.material->SetPsoHandlingOverride(RPI::MaterialPropertyPsoHandling::Allowed);
        if (desc.shader != 0 && !isCopy)
        {
            entry.material->ForAllShaderItemsWriteable(
                [&](RPI::ShaderCollection::Item& item)
                {
                    const auto shader = hostShaders->second.find(GetShaderKey(*item.GetShaderAsset()));
                    if (shader != hostShaders->second.end())
                    {
                        item.SetShaderAsset(shader->second);
                    }
                    return true;
                });
        }
        if (!isCopy) // else it already has it
        {
            SetBlending(*entry.material, desc.flags);
        }
        entry.material->SetSortKeyOffset(desc.render_priority);
        m_assets->CountFlags(entry.flags, false);
        m_assets->CountFlags(desc.flags, true);
        entry.flags = desc.flags;
        entry.opacityMode = desc.opacity_mode;
        entry.shader = desc.shader;
        entry.type.clear();
        entry.values = {};
        entry.images.clear();
    }
    if (desc.shader == 0)
    {
        ApplyMaterialProperties(*entry.material, desc);
    }
    else if (!ApplyHostShader(entry, desc))
    {
        return Fail(SPEED_ATOM_INTERNAL, "cannot store the values of a material with a shader");
    }
    if (replace && !isCopy)
    {
        entry.material->Compile(); // so that the next materials can be copies
        if ((desc.flags & SPEED_ATOM_MATERIAL_BACK_ONLY) != 0)
        {
            ShowOnlyBack(*entry.material);
        }
        // A copy does not take its place, as one that still has to be compiled cannot be copied.
        m_assets->similarMaterials[desc.shader][GetSimilarityKey(desc)] = id;
    }
    FinishMaterial(id, entry, isNew, replace, desc.opacity_mode == SPEED_ATOM_OPACITY_CUTOUT);
    return SPEED_ATOM_OK;
}

void SceneHost::FinishMaterial(uint64_t id, const MaterialEntry& entry, bool isNew, bool replaced, bool isCutout)
{
    if (entry.material->NeedsCompile() &&
        (replaced || AZStd::find(m_assets->pendingCompile.begin(), m_assets->pendingCompile.end(), entry.material) == m_assets->pendingCompile.end()))
    {
        m_assets->pendingCompile.push_back(entry.material);
    }
    const bool isUsed = m_assets->missingMaterials.erase(id) > 0 || !isNew;
    if (isUsed && (replaced || isCutout))
    {
        for (SceneHost* host : m_assets->hosts)
        {
            host->UpdateMaterialUsers(id, replaced);
        }
    }
}

Data::Asset<RPI::MaterialAsset> SceneHost::GetTypedMaterial(const char* type)
{
    const auto found = m_assets->typedMaterials.find(type);
    if (found != m_assets->typedMaterials.end())
    {
        return found->second;
    }
    const auto typeAsset = RPI::AssetUtils::LoadAssetByProductPath<RPI::MaterialTypeAsset>(type, RPI::AssetUtils::TraceLevel::Error);
    Data::Asset<RPI::MaterialAsset> result;
    if (typeAsset.IsReady())
    {
        RPI::MaterialAssetCreator creator;
        creator.Begin(Uuid::CreateRandom(), typeAsset);
        creator.End(result);
    }
    if (result.IsReady()) // else the next try can report the error again
    {
        m_assets->typedMaterials[type] = result;
    }
    return result;
}

void SceneHost::SetTypedProperties(RPI::Material& material, const SpeedAtomSceneTypedMaterial& desc)
{
    const RHI::ConstPtr<RPI::MaterialPropertiesLayout> layout = material.GetMaterialPropertiesLayout();
    const AZStd::vector<RPI::MaterialPropertyValue>& defaults = material.GetAsset()->GetPropertyValues();
    AZStd::vector<bool> isGiven(layout->GetPropertyCount(), false);
    for (uint32_t i = 0; i < desc.property_count; ++i)
    {
        const SpeedAtomSceneProperty& source = desc.properties[i];
        const RPI::MaterialPropertyIndex index = material.FindPropertyIndex(Name(source.name));
        if (!index.IsValid())
        {
            std::printf("SPEED_ATOM_SCENE %s has no property %s\n", desc.type, source.name);
            continue;
        }
        const RPI::MaterialPropertyDescriptor& property = *layout->GetPropertyDescriptor(index);
        const float* value = source.value;
        isGiven[index.GetIndex()] = true;
        switch (property.GetDataType())
        {
        case RPI::MaterialPropertyDataType::Bool:
            material.SetPropertyValue<bool>(index, value[0] != 0.0f);
            break;
        case RPI::MaterialPropertyDataType::Int:
            material.SetPropertyValue<int32_t>(index, static_cast<int32_t>(value[0]));
            break;
        case RPI::MaterialPropertyDataType::UInt:
            material.SetPropertyValue<uint32_t>(index, static_cast<uint32_t>(AZStd::max(value[0], 0.0f)));
            break;
        case RPI::MaterialPropertyDataType::Float:
            material.SetPropertyValue<float>(index, value[0]);
            break;
        case RPI::MaterialPropertyDataType::Vector2:
            material.SetPropertyValue<Vector2>(index, Vector2(value[0], value[1]));
            break;
        case RPI::MaterialPropertyDataType::Vector3:
            material.SetPropertyValue<Vector3>(index, Vector3(value[0], value[1], value[2]));
            break;
        case RPI::MaterialPropertyDataType::Vector4:
            material.SetPropertyValue<Vector4>(index, Vector4(value[0], value[1], value[2], value[3]));
            break;
        case RPI::MaterialPropertyDataType::Color:
            material.SetPropertyValue<Color>(index, Color(value[0], value[1], value[2], value[3]));
            break;
        case RPI::MaterialPropertyDataType::Image:
            material.SetPropertyValue<Data::Instance<RPI::Image>>(index, FindTexture(source.texture));
            break;
        case RPI::MaterialPropertyDataType::Enum:
        {
            const uint32_t choice = source.choice ? property.GetEnumValue(Name(source.choice)) : RPI::MaterialPropertyDescriptor::InvalidEnumValue;
            if (choice != RPI::MaterialPropertyDescriptor::InvalidEnumValue)
            {
                material.SetPropertyValue<uint32_t>(index, choice);
                break;
            }
            std::printf("SPEED_ATOM_SCENE %s has no choice %s\n", source.name, source.choice ? source.choice : "without a name");
            isGiven[index.GetIndex()] = false;
            break;
        }
        default:
            isGiven[index.GetIndex()] = false;
            break;
        }
    }
    for (size_t i = 0; i < isGiven.size(); ++i)
    {
        if (!isGiven[i])
        {
            material.SetPropertyValue(RPI::MaterialPropertyIndex{ i }, defaults[i]);
        }
    }
}

SpeedAtomStatus SceneHost::SetTypedMaterial(uint64_t id, const SpeedAtomSceneTypedMaterial& desc)
{
    if (!desc.type || (desc.property_count != 0 && !desc.properties))
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid description of a material with a type");
    }
    AZStd::string_view opacity;
    uint32_t flags = 0;
    for (uint32_t i = 0; i < desc.property_count; ++i)
    {
        const SpeedAtomSceneProperty& property = desc.properties[i];
        if (!property.name || !AllFinite(property.value, 4))
        {
            return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid property %u of a material with a type", i);
        }
        const AZStd::string_view name = property.name;
        if (name == "opacity.mode" && property.choice)
        {
            opacity = property.choice;
        }
        else if (name == "subsurfaceScattering.enableSubsurfaceScattering" && property.value[0] != 0.0f)
        {
            flags |= SPEED_ATOM_MATERIAL_SUBSURFACE;
        }
    }
    const uint32_t opacityMode = opacity == "Cutout" ? SPEED_ATOM_OPACITY_CUTOUT
        : opacity == "Blended"                       ? SPEED_ATOM_OPACITY_BLENDED
        : opacity == "TintedTransparent"             ? SPEED_ATOM_OPACITY_TINTED
                                                     : SPEED_ATOM_OPACITY_OPAQUE;
    const Data::Asset<RPI::MaterialAsset> asset = GetTypedMaterial(desc.type);
    if (!asset.IsReady())
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "material type not found or not loadable: %s", desc.type);
    }

    MaterialEntry& entry = m_assets->materials[id];
    const bool isNew = !entry.material;
    const bool replace = isNew || entry.type != desc.type || entry.opacityMode != opacityMode || entry.material->GetSortKeyOffset() != desc.render_priority;
    if (replace)
    {
        const Data::Instance<RPI::Material> material = RPI::Material::Create(asset);
        if (!material)
        {
            RemoveMaterial(id);
            return Fail(SPEED_ATOM_INTERNAL, "cannot create a material");
        }
        const uint32_t oldFlags = entry.flags;
        entry = {};
        entry.flags = oldFlags;
        entry.material = material;
        entry.type = desc.type;
        entry.opacityMode = opacityMode;
        material->SetPsoHandlingOverride(RPI::MaterialPropertyPsoHandling::Allowed);
        material->SetSortKeyOffset(desc.render_priority);
    }
    // The types with more than the standard lighting are drawn by a pass of their own, which is off when nothing needs it.
    static const Name enhancedPass("forwardWithSubsurfaceOutput");
    entry.material->ForAllShaderItems(
        [&](const Name&, const RPI::ShaderCollection::Item& item)
        {
            if (item.GetShaderAsset()->GetDrawListName() == enhancedPass)
            {
                flags |= SPEED_ATOM_MATERIAL_ANISOTROPY;
            }
            return true;
        });
    m_assets->CountFlags(entry.flags, false);
    m_assets->CountFlags(flags, true);
    entry.flags = flags;
    SetTypedProperties(*entry.material, desc);
    FinishMaterial(id, entry, isNew, replace, opacityMode == SPEED_ATOM_OPACITY_CUTOUT);
    return SPEED_ATOM_OK;
}

void SceneHost::UpdateMaterialUsers(uint64_t material, bool replaced)
{
    const auto needsUpdate = [&](const InstanceEntry& instance)
    {
        // Without shadows, or with shadows that are never cached, a new opacity changes nothing here. The materials of plants often
        // change in every frame.
        constexpr uint32_t withoutCache = SPEED_ATOM_INSTANCE_ANIMATED | SPEED_ATOM_INSTANCE_NO_SHADOW;
        return (replaced || !(instance.flags & withoutCache)) &&
            AZStd::find(instance.materials.begin(), instance.materials.end(), material) != instance.materials.end();
    };
    const auto update = [&](InstanceEntry& instance)
    {
        if (replaced)
        {
            m_meshFp->SetCustomMaterials(instance.handle, MakeMaterialMap(instance));
        }
        ApplyTransform(instance); // counts as moved, so that cached shadows show the new opacity
    };
    for (auto& [id, instance] : m_instances)
    {
        if (needsUpdate(instance))
        {
            update(instance);
        }
    }
    for (auto& [id, group] : m_copies)
    {
        // All copies have the same materials and flags.
        if (!group.copies.empty() && needsUpdate(group.copies.front()))
        {
            AZStd::for_each(group.copies.begin(), group.copies.end(), update);
        }
    }
}

void SceneHost::RemoveMaterial(uint64_t id)
{
    const auto found = m_assets->materials.find(id);
    if (found == m_assets->materials.end())
    {
        return;
    }
    m_assets->CountFlags(found->second.flags, false);
    m_assets->materials.erase(found);
}

SpeedAtomStatus SceneHost::SetMesh(uint64_t id, const SpeedAtomSceneSurface* surfaces, uint32_t surfaceCount)
{
    if (!surfaces || surfaceCount == 0 || surfaceCount > kMaxSurfaces)
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "a mesh needs 1 to %u surfaces", kMaxSurfaces);
    }
    uint32_t boneLimit = 0;
    for (uint32_t s = 0; s < surfaceCount; ++s)
    {
        const SpeedAtomSceneSurface& surface = surfaces[s];
        if (surface.struct_size != sizeof(SpeedAtomSceneSurface) || surface.shape_count > SPEED_ATOM_SCENE_MAX_SHAPES ||
            surface.shape_count != surfaces[0].shape_count || (surface.shape_count > 0 && !surface.shapes) || surface.bones_per_vertex > 8 || surface.bones_per_vertex % 2 != 0 || (surface.bones_per_vertex > 0 && (!surface.bones || !surface.weights)) || surface.lod_count > SPEED_ATOM_SCENE_MAX_LODS || (surface.lod_count > 0 && !surface.lods) || !surface.positions || !surface.indices ||
            surface.vertex_count == 0 || surface.index_count == 0 || surface.index_count % 3 != 0 ||
            !AllFinite(surface.positions, size_t(surface.vertex_count) * 3))
        {
            return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid description of surface %u", s);
        }
        for (uint32_t i = 0; i < surface.index_count; ++i)
        {
            if (surface.indices[i] >= surface.vertex_count)
            {
                return Fail(SPEED_ATOM_INVALID_ARGUMENT, "index out of range in surface %u", s);
            }
        }
        const size_t influences = size_t(surface.vertex_count) * surface.bones_per_vertex;
        for (size_t i = 0; i < influences; ++i)
        {
            boneLimit = AZStd::max(boneLimit, AZStd::min(surface.bones[i], SPEED_ATOM_SCENE_MAX_BONES) + 1);
        }
        if (boneLimit > SPEED_ATOM_SCENE_MAX_BONES || (influences > 0 && !AllFinite(surface.weights, influences)))
        {
            return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid bones in surface %u", s);
        }
        if (surface.shape_count > 0 && !AllFinite(surface.shapes, size_t(surface.shape_count) * surface.vertex_count * 9))
        {
            return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid blend shapes in surface %u", s);
        }
        float previousError = 0.0f;
        for (uint32_t level = 0; level < surface.lod_count; ++level)
        {
            const SpeedAtomSceneLod& lod = surface.lods[level];
            if (lod.struct_size != sizeof(SpeedAtomSceneLod) || lod.reserved != 0 || !lod.indices || lod.index_count == 0 ||
                lod.index_count % 3 != 0 || !AllFinite(&lod.error, 1) || lod.error < previousError)
            {
                return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid lod %u of surface %u", level, s);
            }
            previousError = lod.error;
            for (uint32_t i = 0; i < lod.index_count; ++i)
            {
                if (lod.indices[i] >= surface.vertex_count)
                {
                    return Fail(SPEED_ATOM_INVALID_ARGUMENT, "index out of range in lod %u of surface %u", level, s);
                }
            }
        }
    }

    MeshEntry entry;
    entry.boneLimit = boneLimit;
    entry.shapeCount = surfaces[0].shape_count;
    entry.deformable = boneLimit > 0 || entry.shapeCount > 0;
    AZStd::vector<RPI::PackedCompressedMorphTargetDelta> shapeDeltas, mirroredShapeDeltas;
    RPI::ModelLodAssetCreator lod;
    lod.Begin(Uuid::CreateRandom());
    for (uint32_t s = 0; s < surfaceCount; ++s)
    {
        const MorphSurface data(surfaces[s], entry.deformable);
        AddSurface(lod, data, s);
        for (uint32_t shape = 0; shape < entry.shapeCount; ++shape)
        {
            const auto target = AddShape(surfaces[s], data, s, shape, shapeDeltas, mirroredShapeDeltas);
            if (target.m_numVertices > 0)
            {
                entry.shapes.push_back(target);
                entry.shapeIndices.push_back(shape);
            }
        }
    }
    if (!shapeDeltas.empty())
    {
        entry.shapeDeltas = CreateShapeBuffer(shapeDeltas);
        entry.mirroredShapeDeltas = CreateShapeBuffer(mirroredShapeDeltas);
    }
    LodAssets lods(1);
    if (!lod.End(lods[0]))
    {
        return Fail(SPEED_ATOM_INTERNAL, "cannot create a mesh");
    }
    const AZStd::vector<MeshLevel> levels = MergeLods(surfaces, surfaceCount);
    for (size_t level = 1; level < levels.size(); ++level)
    {
        RPI::ModelLodAssetCreator simple;
        simple.Begin(Uuid::CreateRandom());
        for (uint32_t s = 0; s < surfaceCount; ++s)
        {
            RPI::BufferAssetView indexView = lods[level - 1]->GetMeshes()[s].GetIndexBufferAssetView();
            const uint32_t used = levels[level].lods[s];
            if (used != levels[level - 1].lods[s])
            {
                const SpeedAtomSceneLod& source = surfaces[s].lods[used - 1];
                AZStd::vector<uint32_t> indices(source.indices, source.indices + source.index_count);
                for (size_t i = 0; i < indices.size(); i += 3)
                {
                    AZStd::swap(indices[i + 1], indices[i + 2]); // see MorphSurface
                }
                indexView = CreateIndexBuffer(indices);
            }
            AddMeshWithIndices(simple, lods[0]->GetMeshes()[s], indexView, s);
        }
        Data::Asset<RPI::ModelLodAsset> asset;
        if (!simple.End(asset))
        {
            return Fail(SPEED_ATOM_INTERNAL, "cannot create a lod");
        }
        lods.push_back(AZStd::move(asset));
        entry.lodErrors[level] = levels[level].error;
    }
    entry.model = FinishModel(lods, surfaceCount, m_assets->baseMaterial);
    if (!entry.model.IsReady())
    {
        return Fail(SPEED_ATOM_INTERNAL, "cannot create a mesh");
    }
    entry.surfaceCount = surfaceCount;
    entry.version = m_assets->nextMeshVersion++;
    const bool isNew = m_assets->meshes.find(id) == m_assets->meshes.end();
    m_assets->meshes[id] = entry;

    if (isNew)
    {
        return SPEED_ATOM_OK; // no instance can use it yet
    }
    for (SceneHost* host : m_assets->hosts)
    {
        if (const SpeedAtomStatus status = host->UpdateMeshUsers(id); status != SPEED_ATOM_OK)
        {
            return status;
        }
    }
    return SPEED_ATOM_OK;
}

SpeedAtomStatus SceneHost::UpdateMeshUsers(uint64_t mesh)
{
    SpeedAtomStatus status = SPEED_ATOM_OK;
    ForEachInstance([&](InstanceEntry& instance)
    {
        if (instance.mesh == mesh && status == SPEED_ATOM_OK)
        {
            status = RefreshInstance(instance);
        }
    });
    return status;
}

void SceneHost::RemoveMesh(uint64_t id)
{
    m_assets->meshes.erase(id);
}

Render::CustomMaterialMap SceneHost::MakeMaterialMap(const InstanceEntry& entry) const
{
    Render::CustomMaterialMap map;
    map[Render::DefaultCustomMaterialId] = Render::CustomMaterialInfo{ m_assets->defaultMaterial, {} };
    for (uint32_t i = 0; i < entry.materials.size(); ++i)
    {
        map[Render::CustomMaterialId(Render::DefaultCustomMaterialLodIndex, i)] = Render::CustomMaterialInfo{ FindMaterial(entry.materials[i]), {} };
    }
    return map;
}

void SceneHost::ReleaseInstanceMesh(InstanceEntry& entry)
{
    if (entry.skin)
    {
        if (entry.skin->handle.IsValid())
        {
            m_skinFp->ReleaseSkinnedMesh(entry.skin->handle);
        }
        entry.skin->output = nullptr;
        entry.skin->inputs = nullptr;
    }
    if (entry.handle.IsValid())
    {
        m_meshFp->ReleaseMesh(entry.handle);
    }
}

// The model that draws the skinned vertices of one instance. All its lods use the same vertices, so they are computed and
// stored once.
Data::Asset<RPI::ModelAsset> SceneHost::CreateSkinnedModel(Skin& skin, MeshEntry& mesh, bool mirrored)
{
    const Data::Asset<RPI::ModelAsset>& source = mirrored ? mesh.mirrored : mesh.model;
    AZStd::intrusive_ptr<Render::SkinnedMeshInputBuffers>& inputs = mirrored ? mesh.mirroredSkinInputs : mesh.skinInputs;
    if (!inputs)
    {
        const Data::Asset<RPI::ModelAsset> full = FinishModel(LodAssets{ source->GetLodAssets()[0] }, mesh.surfaceCount, m_assets->baseMaterial);
        if (!full.IsReady())
        {
            return {};
        }
        inputs = aznew Render::SkinnedMeshInputBuffers;
        inputs->CreateFromModelAsset(full);
        for (const RPI::MorphTargetMetaAsset::MorphTarget& shape : mesh.shapes)
        {
            // Hosts allow weights outside 0..1. The range only sets the precision, which stays far below a millimeter.
            inputs->AddMorphTarget(0, shape, mirrored ? &mesh.mirroredShapeDeltas : &mesh.shapeDeltas, "SpeedHostShape", -8.0f, 8.0f);
        }
        inputs->Finalize();
    }
    skin.inputs = inputs;
    skin.boneLimit = mesh.boneLimit;
    skin.targetShapes = mesh.shapeIndices;
    skin.targetWeights.assign(skin.targetShapes.size(), 0.0f); // set by ApplyPose
    skin.output = inputs->CreateSkinnedMeshInstance();
    if (!skin.output || !skin.output->m_model)
    {
        skin.output = nullptr;
        return {};
    }
    LodAssets lods{ skin.output->m_model->GetModelAsset()->GetLodAssets()[0] };
    for (size_t level = 1; level < source->GetLodAssets().size(); ++level)
    {
        RPI::ModelLodAssetCreator lod;
        lod.Begin(Uuid::CreateRandom());
        for (uint32_t s = 0; s < mesh.surfaceCount; ++s)
        {
            AddMeshWithIndices(lod, lods[0]->GetMeshes()[s], source->GetLodAssets()[level]->GetMeshes()[s].GetIndexBufferAssetView(), s);
        }
        Data::Asset<RPI::ModelLodAsset> asset;
        if (!lod.End(asset))
        {
            return {};
        }
        lods.push_back(AZStd::move(asset));
    }
    return FinishModel(lods, mesh.surfaceCount, m_assets->baseMaterial);
}

bool SceneHost::HasSizeOf(const Skin& skin, const SpeedAtomScenePose& pose)
{
    return skin.matrices.size() == (size_t(pose.bone_count) + 1) * 12 && skin.shapeWeights.size() == pose.shape_count;
}

void SceneHost::SetPose(Skin& skin, const SpeedAtomScenePose& pose)
{
    static constexpr float identity[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
    skin.matrices.assign(AZStd::begin(identity), AZStd::end(identity));
    skin.matrices.insert(skin.matrices.end(), pose.matrices, pose.matrices + size_t(pose.bone_count) * 12);
    skin.shapeWeights.assign(pose.shape_weights, pose.shape_weights + pose.shape_count);
    skin.bounds = Aabb::CreateFromMinMax(Vector3::CreateFromFloat3(pose.bounds_min), Vector3::CreateFromFloat3(pose.bounds_max));
}

// The matrices for the model in use: the mirrored one needs the same movement seen in a mirror along X.
AZStd::vector<float> SceneHost::PoseMatrices(const InstanceEntry& entry) const
{
    AZStd::vector<float> matrices = entry.skin->matrices;
    if (entry.mirrored)
    {
        for (size_t i = 0; i < matrices.size(); i += 12)
        {
            for (const size_t element : { 1, 2, 3, 4, 8 })
            {
                matrices[i + element] = -matrices[i + element];
            }
        }
    }
    // Bones that the skeleton does not have stay in place.
    for (size_t i = matrices.size(); i < (size_t(entry.skin->boneLimit) + 1) * 12; ++i)
    {
        matrices.push_back(i % 12 == 0 || i % 12 == 5 || i % 12 == 10 ? 1.0f : 0.0f);
    }
    return matrices;
}

void SceneHost::ApplyShapeWeights(Skin& skin)
{
    if (skin.handle.IsValid() && !skin.targetWeights.empty())
    {
        m_skinFp->SetMorphTargetWeights(skin.handle, 0, skin.targetWeights);
    }
}

void SceneHost::ApplyPose(InstanceEntry& entry){
    if (!entry.skin || !entry.skin->output)
    {
        return;
    }
    for (size_t i = 0; i < entry.skin->targetWeights.size(); ++i)
    {
        const uint32_t shape = entry.skin->targetShapes[i];
        entry.skin->targetWeights[i] = shape < entry.skin->shapeWeights.size() ? entry.skin->shapeWeights[shape] : 0.0f;
    }
    if (entry.skin->handle.IsValid())
    {
        m_skinFp->SetSkinningMatrices(entry.skin->handle, PoseMatrices(entry));
        ApplyShapeWeights(*entry.skin);
    }
    Aabb bounds = entry.skin->bounds;
    if (entry.mirrored)
    {
        bounds = Aabb::CreateFromMinMax(Vector3(-bounds.GetMax().GetX(), bounds.GetMin().GetY(), bounds.GetMin().GetZ()),
            Vector3(-bounds.GetMin().GetX(), bounds.GetMax().GetY(), bounds.GetMax().GetZ()));
    }
    m_meshFp->SetLocalAabb(entry.handle, bounds);
}

static bool NeedsMirroredMesh(const float transform[12], uint32_t flags)
{
    const Vector3 x(transform[0], transform[4], transform[8]);
    const Vector3 y(transform[1], transform[5], transform[9]);
    const Vector3 z(transform[2], transform[6], transform[10]);
    return (flags & SPEED_ATOM_INSTANCE_GPU_COPIES) == 0 && x.Cross(y).Dot(z) < 0.0f;
}

// True when RefreshInstance would only apply the transform.
bool SceneHost::HasMatchingMesh(const InstanceEntry& entry) const
{
    const auto mesh = m_assets->meshes.find(entry.mesh);
    return entry.handle.IsValid() && mesh != m_assets->meshes.end() && entry.meshVersion == mesh->second.version &&
        entry.mirrored == NeedsMirroredMesh(entry.transform, entry.flags);
}

// Makes the Atom mesh match the entry's mesh and transform.
SpeedAtomStatus SceneHost::RefreshInstance(InstanceEntry& entry)
{
    const bool gpuCopies = (entry.flags & SPEED_ATOM_INSTANCE_GPU_COPIES) != 0;
    const bool mirrored = NeedsMirroredMesh(entry.transform, entry.flags);

    const auto mesh = m_assets->meshes.find(entry.mesh);
    if (mesh != m_assets->meshes.end() && (!entry.handle.IsValid() || entry.meshVersion != mesh->second.version || entry.mirrored != mirrored))
    {
        if (mirrored && !mesh->second.mirrored.IsReady())
        {
            mesh->second.mirrored = MirrorModel(*mesh->second.model, m_assets->baseMaterial);
            if (!mesh->second.mirrored.IsReady())
            {
                return Fail(SPEED_ATOM_INTERNAL, "cannot create a mirrored mesh");
            }
        }
        ReleaseInstanceMesh(entry);
        const bool skinned = entry.skin && mesh->second.deformable;
        Data::Asset<RPI::ModelAsset> model = mirrored ? mesh->second.mirrored : mesh->second.model;
        if (skinned)
        {
            model = CreateSkinnedModel(*entry.skin, mesh->second, mirrored);
            if (!model.IsReady())
            {
                return Fail(SPEED_ATOM_OUT_OF_MEMORY, "no space for the vertices of a deformed mesh");
            }
            m_hasPendingSkins = true;
        }
        Render::MeshHandleDescriptor descriptor(model, MakeMaterialMap(entry));
        descriptor.m_isRayTracingEnabled = false;
        descriptor.m_isAlwaysDynamic = skinned || gpuCopies;
        descriptor.m_hasHostCopies = gpuCopies;
        descriptor.m_isSkinnedMesh = skinned;
        if (entry.flags & SPEED_ATOM_INSTANCE_NO_SHADOW)
        {
            descriptor.m_hiddenViewUsages = RPI::View::UsageShadow;
        }
        else if (entry.flags & SPEED_ATOM_INSTANCE_SHADOW_ONLY)
        {
            descriptor.m_hiddenViewUsages = RPI::View::UsageFlags(RPI::View::UsageCamera | RPI::View::UsageReflectiveCubeMap);
        }
        descriptor.m_layers = entry.layers;
        descriptor.m_rangeEnd = entry.rangeEnd;
        entry.handle = m_meshFp->AcquireMesh(descriptor);
        if (entry.flags & SPEED_ATOM_INSTANCE_ANIMATED)
        {
            // Not in the descriptor, as that also makes it draw motion vectors.
            m_meshFp->SetIsAlwaysDynamic(entry.handle, true);
        }
        m_meshFp->SetLightingChannelMask(entry.handle, entry.layers);
        m_transformFp->SetHostInstanceDataForId(m_meshFp->GetObjectId(entry.handle), entry.shaderData);
        ApplyLods(entry, mesh->second);
        entry.meshVersion = mesh->second.version;
        entry.mirrored = mirrored;
        ApplyPose(entry);
        ApplyGpuCopies(entry);
    }
    if (!entry.handle.IsValid())
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "the instance uses an unknown mesh");
    }
    ApplyTransform(entry);
    return SPEED_ATOM_OK;
}

void SceneHost::ApplyLods(const InstanceEntry& entry, const MeshEntry& mesh)
{
    RPI::Cullable::LodConfiguration configuration = m_meshFp->GetMeshLodConfiguration(entry.handle);
    configuration.m_lodType = RPI::Cullable::LodType::GeometricError;
    for (size_t level = 0; level < mesh.lodErrors.size(); ++level)
    {
        configuration.m_geometricErrors[level] = mesh.lodErrors[level] * entry.lodBias;
    }
    m_meshFp->SetMeshLodConfiguration(entry.handle, configuration);
}

void SceneHost::ApplyGpuCopies(InstanceEntry& entry)
{
    if (entry.flags & SPEED_ATOM_INSTANCE_GPU_COPIES)
    {
        m_meshFp->SetHostCopies(entry.handle, entry.firstCopy, entry.copyCount);
        if (entry.copyCount > 0)
        {
            m_meshFp->SetLocalAabb(entry.handle, entry.copyBounds);
        }
    }
}

void SceneHost::ApplyTransform(InstanceEntry& entry)
{
    const float* m = entry.transform;
    Vector3 x = ToAtom(m[0], m[4], m[8]);
    const Vector3 y = ToAtom(m[1], m[5], m[9]);
    const Vector3 z = ToAtom(m[2], m[6], m[10]);
    const Vector3 scale(x.GetLength(), y.GetLength(), z.GetLength());
    entry.drawable = scale.GetMinElement() > 1e-6f;
    m_meshFp->SetVisible(entry.handle, entry.drawable && entry.visible);
    if (!entry.drawable)
    {
        return;
    }
    if (entry.mirrored)
    {
        x = -x; // the mirrored model already contains the flip
    }
    const Matrix3x3 rotation = Matrix3x3::CreateFromColumns(x / scale.GetX(), y / scale.GetY(), z / scale.GetZ()).GetOrthogonalized();
    m_meshFp->SetTransform(entry.handle,
        Transform::CreateFromQuaternionAndTranslation(Quaternion::CreateFromMatrix3x3(rotation).GetNormalized(), ToAtom(m[3], m[7], m[11])),
        scale);
}

static SpeedAtomStatus CheckPose(const SpeedAtomScenePose& pose)
{
    if (pose.struct_size != sizeof(pose) || pose.bone_count > SPEED_ATOM_SCENE_MAX_BONES ||
        pose.shape_count > SPEED_ATOM_SCENE_MAX_SHAPES || (pose.bone_count > 0 && !pose.matrices) ||
        (pose.shape_count > 0 && !pose.shape_weights) || !AllFinite(pose.matrices, size_t(pose.bone_count) * 12) ||
        !AllFinite(pose.shape_weights, pose.shape_count) || !AllFinite(pose.bounds_min, 3) || !AllFinite(pose.bounds_max, 3) ||
        pose.bounds_min[0] > pose.bounds_max[0] || pose.bounds_min[1] > pose.bounds_max[1] || pose.bounds_min[2] > pose.bounds_max[2])
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid pose");
    }
    return SPEED_ATOM_OK;
}

SpeedAtomStatus SceneHost::CheckInstance(const SpeedAtomSceneInstance& object) const
{
    if (object.material_count > kMaxSurfaces || (object.material_count > 0 && !object.materials) || !AllFinite(object.transform, 12) ||
        !AllFinite(&object.lod_bias, 1) || object.lod_bias <= 0.0f || object.shader_data > kMaxShaderData ||
        !AllFinite(&object.range_end, 1) || object.range_end < 0.0f)
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid instance description");
    }
    if (m_assets->meshes.find(object.mesh) == m_assets->meshes.end())
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "the instance uses an unknown mesh");
    }
    return object.pose ? CheckPose(*object.pose) : SPEED_ATOM_OK;
}

// The mesh must exist. After a failure the entry may have no Atom mesh and has to be removed.
SpeedAtomStatus SceneHost::UpdateInstance(
    InstanceEntry& entry, const SpeedAtomSceneInstance& object, const AZStd::vector<uint64_t>& materials, const float transform[12])
{
    const uint64_t mesh = object.mesh;
    const float lodBias = object.lod_bias;
    if (entry.layers != object.layers || entry.flags != object.flags || entry.rangeEnd != object.range_end)
    {
        // Atom reads these when it creates the mesh.
        ReleaseInstanceMesh(entry);
        entry.layers = object.layers;
        entry.flags = object.flags;
        entry.rangeEnd = object.range_end;
    }
    if (entry.shaderData != object.shader_data)
    {
        entry.shaderData = object.shader_data;
        if (entry.handle.IsValid())
        {
            m_transformFp->SetHostInstanceDataForId(m_meshFp->GetObjectId(entry.handle), entry.shaderData);
        }
    }
    const bool materialsChanged = materials != entry.materials;
    const bool biasChanged = entry.lodBias != lodBias;
    if (entry.handle.IsValid() && entry.mesh == mesh && entry.meshVersion == m_assets->meshes[mesh].version && !materialsChanged && !biasChanged &&
        std::memcmp(entry.transform, transform, sizeof(entry.transform)) == 0)
    {
        return SPEED_ATOM_OK;
    }
    if (entry.mesh != mesh)
    {
        entry.mesh = mesh;
        entry.meshVersion = 0;
    }
    if (materialsChanged)
    {
        entry.materials = materials;
    }
    std::memcpy(entry.transform, transform, sizeof(entry.transform));
    entry.lodBias = lodBias;

    const uint64_t oldVersion = entry.meshVersion;
    const bool oldMirrored = entry.mirrored;
    if (const SpeedAtomStatus status = RefreshInstance(entry); status != SPEED_ATOM_OK)
    {
        return status;
    }
    if (materialsChanged && oldVersion == entry.meshVersion && oldMirrored == entry.mirrored)
    {
        m_meshFp->SetCustomMaterials(entry.handle, MakeMaterialMap(entry));
    }
    if (biasChanged)
    {
        ApplyLods(entry, m_assets->meshes[entry.mesh]);
    }
    return SPEED_ATOM_OK;
}

SpeedAtomStatus SceneHost::SetInstance(uint64_t id, const SpeedAtomSceneInstance& object)
{
    if (const SpeedAtomStatus status = CheckInstance(object); status != SPEED_ATOM_OK)
    {
        return status;
    }
    if (m_copies.find(id) != m_copies.end())
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "the id is used by copies");
    }
    const AZStd::vector<uint64_t> materials(object.materials, object.materials + object.material_count);
    InstanceEntry& entry = m_instances[id];
    const bool sameSkin = entry.skin ? object.pose && HasSizeOf(*entry.skin, *object.pose) : !object.pose;
    if (!sameSkin)
    {
        ReleaseInstanceMesh(entry);
        entry.skin.reset();
    }
    if (object.pose)
    {
        if (!entry.skin)
        {
            entry.skin = AZStd::make_unique<Skin>();
        }
        SetPose(*entry.skin, *object.pose);
    }
    const SpeedAtomStatus status = UpdateInstance(entry, object, materials, object.transform);
    if (status != SPEED_ATOM_OK)
    {
        RemoveInstance(id);
        return status;
    }
    ApplyPose(entry);
    return SPEED_ATOM_OK;
}

SpeedAtomStatus SceneHost::SetInstancePose(uint64_t id, const SpeedAtomScenePose& pose)
{
    const auto found = m_instances.find(id);
    if (found == m_instances.end() || !found->second.skin || !HasSizeOf(*found->second.skin, pose))
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "unknown instance, or another number of bones or blend shapes");
    }
    if (const SpeedAtomStatus status = CheckPose(pose); status != SPEED_ATOM_OK)
    {
        return status;
    }
    SetPose(*found->second.skin, pose);
    ApplyPose(found->second);
    return SPEED_ATOM_OK;
}

SpeedAtomStatus SceneHost::SetCopies(uint64_t id, const SpeedAtomSceneCopies& copies)
{
    const SpeedAtomSceneInstance& object = copies.object;
    if (object.struct_size != sizeof(object) || copies.count > SPEED_ATOM_SCENE_MAX_COPIES ||
        (copies.count > 0 && (!copies.transforms || copies.stride < 12)))
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid description of copies");
    }
    if (const SpeedAtomStatus status = CheckInstance(object); status != SPEED_ATOM_OK)
    {
        return status;
    }
    if (m_instances.find(id) != m_instances.end())
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "the id is used by a single instance");
    }

    CopiesEntry& group = m_copies[id];
    // Those that are there already, unless the mesh was replaced in the meantime.
    const bool sameMesh = !group.copies.empty() && group.copies.front().mesh == object.mesh &&
        group.copies.front().meshVersion == m_assets->meshes[object.mesh].version;
    const uint32_t first = sameMesh ? AZStd::min(AZStd::min(copies.unchanged, copies.count), uint32_t(group.copies.size())) : 0;
    for (size_t i = copies.count; i < group.copies.size(); ++i)
    {
        m_meshFp->ReleaseMesh(group.copies[i].handle);
    }
    group.copies.resize(copies.count);

    const AZStd::vector<uint64_t> materials(object.materials, object.materials + object.material_count);
    for (uint32_t i = first; i < copies.count; ++i)
    {
        const float* local = copies.transforms + size_t(i) * copies.stride;
        float world[12];
        for (int row = 0; row < 3; ++row)
        {
            const float* parent = object.transform + row * 4;
            for (int column = 0; column < 4; ++column)
            {
                world[row * 4 + column] = parent[0] * local[column] + parent[1] * local[4 + column] + parent[2] * local[8 + column] +
                    (column == 3 ? parent[3] : 0.0f);
            }
        }
        if (!AllFinite(world, 12))
        {
            std::memset(world, 0, sizeof(world));
        }
        InstanceEntry& entry = group.copies[i];
        entry.visible = group.visible;
        if (const SpeedAtomStatus status = UpdateInstance(entry, object, materials, world); status != SPEED_ATOM_OK)
        {
            RemoveInstance(id);
            return status;
        }
    }
    return SPEED_ATOM_OK;
}

SpeedAtomStatus SceneHost::SetGpuCopies(uint64_t id, const SpeedAtomSceneGpuCopies& copies)
{
    const auto found = m_instances.find(id);
    const uint64_t limit = m_copyImage.image
        ? uint64_t(m_copyImage.image->GetDescriptor().m_size.m_height) * SPEED_ATOM_SCENE_COPY_IMAGE_WIDTH / SPEED_ATOM_SCENE_COPY_TEXELS
        : 0;
    if (found == m_instances.end() || !(found->second.flags & SPEED_ATOM_INSTANCE_GPU_COPIES) ||
        uint64_t(copies.first) + copies.count > limit || !AllFinite(copies.bounds_min, 3) || !AllFinite(copies.bounds_max, 3) ||
        copies.bounds_min[0] > copies.bounds_max[0] || copies.bounds_min[1] > copies.bounds_max[1] || copies.bounds_min[2] > copies.bounds_max[2])
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid range or bounds, or the instance cannot have copies on the GPU");
    }
    InstanceEntry& entry = found->second;
    entry.firstCopy = copies.first;
    entry.copyCount = copies.count;
    entry.copyBounds = Aabb::CreateFromMinMax(Vector3::CreateFromFloat3(copies.bounds_min), Vector3::CreateFromFloat3(copies.bounds_max));
    ApplyGpuCopies(entry);
    return SPEED_ATOM_OK;
}

SpeedAtomStatus SceneHost::SetInstanceVisible(uint64_t id, bool visible)
{
    const auto apply = [&](InstanceEntry& entry)
    {
        entry.visible = visible;
        m_meshFp->SetVisible(entry.handle, visible && entry.drawable);
    };
    if (const auto found = m_instances.find(id); found != m_instances.end())
    {
        apply(found->second);
        return SPEED_ATOM_OK;
    }
    if (const auto found = m_copies.find(id); found != m_copies.end())
    {
        found->second.visible = visible;
        AZStd::for_each(found->second.copies.begin(), found->second.copies.end(), apply);
        return SPEED_ATOM_OK;
    }
    return Fail(SPEED_ATOM_INVALID_ARGUMENT, "unknown instance");
}

SpeedAtomStatus SceneHost::SetInstanceTransform(uint64_t id, const float transform[12])
{
    const auto found = m_instances.find(id);
    if (found == m_instances.end() || !AllFinite(transform, 12))
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "unknown instance or invalid transform");
    }
    if (std::memcmp(found->second.transform, transform, sizeof(found->second.transform)) == 0)
    {
        return SPEED_ATOM_OK;
    }
    std::memcpy(found->second.transform, transform, sizeof(found->second.transform));
    return RefreshInstance(found->second);
}

SpeedAtomStatus SceneHost::SetInstanceTransforms(uint32_t count, const uint64_t* ids, const float* transforms)
{
    AZStd::atomic<bool> failed{ false };
    AZStd::mutex othersMutex;
    AZStd::vector<InstanceEntry*> others; // need another mesh first, which only one thread can do
    const auto move = [&](uint32_t begin, uint32_t end)
    {
        for (uint32_t i = begin; i < end; ++i)
        {
            const float* transform = transforms + size_t(i) * 12;
            const auto found = m_instances.find(ids[i]);
            if (found == m_instances.end() || !AllFinite(transform, 12))
            {
                failed = true;
                continue;
            }
            InstanceEntry& entry = found->second;
            if (std::memcmp(entry.transform, transform, sizeof(entry.transform)) == 0)
            {
                continue;
            }
            std::memcpy(entry.transform, transform, sizeof(entry.transform));
            if (HasMatchingMesh(entry))
            {
                ApplyTransform(entry);
            }
            else
            {
                AZStd::scoped_lock lock(othersMutex);
                others.push_back(&entry);
            }
        }
    };

    constexpr uint32_t ObjectsPerJob = 128;
    if (count <= ObjectsPerJob)
    {
        move(0, count);
    }
    else
    {
        JobCompletion completion;
        for (uint32_t begin = 0; begin < count; begin += ObjectsPerJob)
        {
            const uint32_t end = AZStd::min(begin + ObjectsPerJob, count);
            Job* job = CreateJobFunction([&move, begin, end]() { move(begin, end); }, true);
            job->SetDependent(&completion);
            job->Start();
        }
        completion.StartAndAssistUntilComplete();
    }

    SpeedAtomStatus status = SPEED_ATOM_OK;
    for (InstanceEntry* entry : others)
    {
        const SpeedAtomStatus result = RefreshInstance(*entry);
        status = result != SPEED_ATOM_OK ? result : status;
    }
    return failed ? Fail(SPEED_ATOM_INVALID_ARGUMENT, "unknown instance or invalid transform") : status;
}

void SceneHost::RemoveInstance(uint64_t id)
{
    const auto found = m_instances.find(id);
    if (found != m_instances.end())
    {
        ReleaseInstanceMesh(found->second);
        m_instances.erase(found);
    }
    if (const auto group = m_copies.find(id); group != m_copies.end())
    {
        for (InstanceEntry& entry : group->second.copies)
        {
            if (entry.handle.IsValid())
            {
                m_meshFp->ReleaseMesh(entry.handle);
            }
        }
        m_copies.erase(group);
    }
}

void SceneHost::ReleaseLight(LightEntry& entry)
{
    if (entry.directional.IsValid())
    {
        if (m_shadowedSun == entry.directional)
        {
            m_shadowedSun.Reset();
        }
        m_directionalFp->ReleaseLight(entry.directional);
    }
    ReleaseLocalLight(entry);
    if (entry.quad.IsValid())
    {
        m_quadFp->ReleaseLight(entry.quad);
    }
}

// Keeps the shadow with the sun that has it, and else gives it to one that asks for it. Atom drops the shadow of every sun
// when it is disabled for any of them.
void SceneHost::UpdateShadowedSun()
{
    DirectionalFp::LightHandle* candidate = nullptr;
    for (auto& [id, entry] : m_lights)
    {
        if (entry.directional.IsValid() && entry.shadow)
        {
            if (entry.directional == m_shadowedSun)
            {
                return;
            }
            candidate = &entry.directional;
        }
    }
    if (candidate)
    {
        m_directionalFp->SetShadowEnabled(*candidate, true);
        m_shadowedSun = DirectionalFp::LightHandle(candidate->GetIndex());
    }
    else if (m_shadowedSun.IsValid())
    {
        m_directionalFp->SetShadowEnabled(m_shadowedSun, false);
        m_shadowedSun.Reset();
    }
}

// Sends a point or spot light to Atom.
void SceneHost::ApplyLocalLight(LightEntry& entry)
{
    const SpeedAtomSceneLight& light = entry.light;
    const Color intensity(light.intensity[0], light.intensity[1], light.intensity[2], 1.0f);
    const Vector3 position = ToAtom(light.position[0], light.position[1], light.position[2]);
    const float radius = AZStd::max(light.radius, kMinLightRadius);
    const float range = AZStd::max(light.range, kMinLightRange);
    if (entry.point.IsValid())
    {
        m_pointFp->SetAttenuationRadius(entry.point, range);
        m_pointFp->SetPosition(entry.point, position); // after the range, as only this updates the depth of the shadow
        m_pointFp->SetRgbIntensity(entry.point, Render::PhotometricColor<Render::PhotometricUnit::Candela>(intensity));
        m_pointFp->SetBulbRadius(entry.point, radius);
        m_pointFp->SetLightingChannelMask(entry.point, light.layers);
        m_pointFp->SetAffectsGIFactor(entry.point, light.fog_energy);
    }
    else if (entry.disk.IsValid())
    {
        m_diskFp->SetPosition(entry.disk, position);
        m_diskFp->SetDirection(entry.disk, ToAtom(light.direction[0], light.direction[1], light.direction[2]).GetNormalizedSafe());
        m_diskFp->SetRgbIntensity(entry.disk, Render::PhotometricColor<Render::PhotometricUnit::Candela>(intensity));
        m_diskFp->SetAttenuationRadius(entry.disk, range);
        m_diskFp->SetDiskRadius(entry.disk, radius);
        m_diskFp->SetLightingChannelMask(entry.disk, light.layers);
        m_diskFp->SetAffectsGIFactor(entry.disk, light.fog_energy);
        m_diskFp->SetConeAngles(entry.disk, light.cone_inner, light.cone_outer);
    }
}

// Gives the Atom light of an entry back: to the free ones when it has a shadow, else to Atom.
void SceneHost::ReleaseLocalLight(LightEntry& entry)
{
    if (entry.shadow && (entry.point.IsValid() || entry.disk.IsValid()))
    {
        // Dark and without reach, so that it costs almost nothing.
        entry.light.intensity[0] = entry.light.intensity[1] = entry.light.intensity[2] = 0.0f;
        entry.light.range = kMinLightRange;
        ApplyLocalLight(entry);
        if (entry.point.IsValid())
        {
            m_freeShadowedPoints.push_back(AZStd::move(entry.point));
        }
        else
        {
            m_freeShadowedDisks.push_back(AZStd::move(entry.disk));
        }
    }
    else if (entry.point.IsValid())
    {
        m_pointFp->ReleaseLight(entry.point);
    }
    else if (entry.disk.IsValid())
    {
        m_diskFp->ReleaseLight(entry.disk);
    }
    entry.point.Reset();
    entry.disk.Reset();
    entry.shadow = false;
}

void SceneHost::SetLocalShadow(LightEntry& entry, bool shadow)
{
    if (entry.shadow == shadow)
    {
        return;
    }
    const SpeedAtomSceneLight light = entry.light;
    ReleaseLocalLight(entry);
    entry.light = light;
    entry.shadow = shadow;
    // Shadows are cached: only drawn again when the light or an object in its reach changed.
    if (light.type == SPEED_ATOM_LIGHT_POINT)
    {
        if (shadow && !m_freeShadowedPoints.empty())
        {
            entry.point = AZStd::move(m_freeShadowedPoints.back());
            m_freeShadowedPoints.pop_back();
        }
        else
        {
            entry.point = m_pointFp->AcquireLight();
            if (shadow)
            {
                m_pointFp->SetShadowsEnabled(entry.point, true);
                m_pointFp->SetShadowmapMaxResolution(entry.point, Render::ShadowmapSize::Size512);
                m_pointFp->SetShadowFilterMethod(entry.point, Render::ShadowFilterMethod::Pcf);
                m_pointFp->SetFilteringSampleCount(entry.point, 16);
                m_pointFp->SetUseCachedShadows(entry.point, true);
            }
        }
    }
    else if (shadow && !m_freeShadowedDisks.empty())
    {
        entry.disk = AZStd::move(m_freeShadowedDisks.back());
        m_freeShadowedDisks.pop_back();
    }
    else
    {
        entry.disk = m_diskFp->AcquireLight();
        if (shadow)
        {
            m_diskFp->SetConeAngles(entry.disk, light.cone_inner, light.cone_outer); // only a disk with a cone can have a shadow
            m_diskFp->SetShadowsEnabled(entry.disk, true);
            m_diskFp->SetShadowmapMaxResolution(entry.disk, Render::ShadowmapSize::Size1024);
            m_diskFp->SetShadowFilterMethod(entry.disk, Render::ShadowFilterMethod::Pcf);
            m_diskFp->SetFilteringSampleCount(entry.disk, 16);
            m_diskFp->SetUseCachedShadows(entry.disk, true);
        }
    }
    ApplyLocalLight(entry);
}

void SceneHost::SelectShadowedLights(const Vector3& cameraPosition)
{
    struct Candidate
    {
        LightEntry* entry;
        float importance;
    };
    AZStd::vector<Candidate> points;
    AZStd::vector<Candidate> spots;
    for (auto& [id, entry] : m_lights)
    {
        if (entry.type != SPEED_ATOM_LIGHT_POINT && entry.type != SPEED_ATOM_LIGHT_SPOT)
        {
            continue;
        }
        if ((entry.light.flags & SPEED_ATOM_LIGHT_SHADOW) == 0)
        {
            SetLocalShadow(entry, false);
            continue;
        }
        // About the size on the screen. Lights behind the camera count too, else turning around would change the selection.
        const Vector3 position = ToAtom(entry.light.position[0], entry.light.position[1], entry.light.position[2]);
        const float importance = entry.light.range / AZStd::max(cameraPosition.GetDistance(position), 0.01f);
        (entry.type == SPEED_ATOM_LIGHT_POINT ? points : spots).push_back({ &entry, entry.shadow ? importance * kShadowKeepFactor : importance });
    }
    const auto select = [this](AZStd::vector<Candidate>& candidates, size_t limit)
    {
        if (candidates.size() > limit)
        {
            AZStd::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b)
            {
                return a.importance > b.importance;
            });
        }
        // First take shadows away, so that the others can have them.
        for (size_t i = limit; i < candidates.size(); ++i)
        {
            SetLocalShadow(*candidates[i].entry, false);
        }
        for (size_t i = 0; i < AZStd::min(limit, candidates.size()); ++i)
        {
            SetLocalShadow(*candidates[i].entry, true);
        }
    };
    select(points, kMaxShadowedPoints);
    select(spots, kMaxShadowedSpots);
}

SpeedAtomStatus SceneHost::SetLight(uint64_t id, const SpeedAtomSceneLight& light)
{
    if (light.type > SPEED_ATOM_LIGHT_AREA || light.cascade_count > 4 || !AllFinite(light.up, 3) || !AllFinite(light.size, 2) ||
        !AllFinite(light.cascade_ends, 4) || !AllFinite(&light.angular_diameter, 1) || !AllFinite(&light.shadow_bias, 1) ||
        !AllFinite(&light.shadow_normal_bias, 1) || !AllFinite(light.intensity, 3) || !AllFinite(light.position, 3) ||
        !AllFinite(light.direction, 3) || !AllFinite(&light.range, 1) || !AllFinite(&light.radius, 1) || !AllFinite(&light.cone_inner, 1) ||
        !AllFinite(&light.cone_outer, 1) || !AllFinite(&light.shadow_distance, 1) || !AllFinite(&light.fog_energy, 1) || light.fog_energy < 0.0f ||
        !AllFinite(&light.contact_shadow_length, 1) || !AllFinite(&light.contact_shadow_thickness, 1))
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid light description");
    }
    const Vector3 direction = ToAtom(light.direction[0], light.direction[1], light.direction[2]).GetNormalizedSafe();
    if (light.type != SPEED_ATOM_LIGHT_POINT && direction.IsZero())
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "a light needs a direction");
    }

    LightEntry& entry = m_lights[id];
    if (entry.type != light.type)
    {
        ReleaseLight(entry);
        entry = LightEntry();
        entry.type = light.type;
    }
    const Color intensity(light.intensity[0], light.intensity[1], light.intensity[2], 1.0f);
    const Vector3 position = ToAtom(light.position[0], light.position[1], light.position[2]);
    const float range = AZStd::max(light.range, kMinLightRange);
    entry.light = light;

    switch (light.type)
    {
    case SPEED_ATOM_LIGHT_DIRECTIONAL:
        if (!entry.directional.IsValid())
        {
            entry.directional = m_directionalFp->AcquireLight();
            m_directionalFp->SetShadowmapSize(entry.directional, Render::ShadowmapSize::Size2048);
            m_directionalFp->SetShadowFilterMethod(entry.directional, Render::ShadowFilterMethod::Pcf);
            m_directionalFp->SetFilteringSampleCount(entry.directional, 32);
            m_directionalFp->SetShadowReceiverPlaneBiasEnabled(entry.directional, true);
        }
        if (const uint32_t cascades = AZStd::max(light.cascade_count, 1u); entry.cascadeCount != cascades)
        {
            entry.cascadeCount = cascades;
            m_directionalFp->SetCascadeCount(entry.directional, static_cast<uint16_t>(cascades));
        }
        for (uint32_t i = 0; i < entry.cascadeCount; ++i)
        {
            m_directionalFp->SetCascadeFarDepth(entry.directional, static_cast<uint16_t>(i), light.cascade_ends[i]);
        }
        m_directionalFp->SetCascadeBlendingEnabled(entry.directional, (light.flags & SPEED_ATOM_LIGHT_BLEND_CASCADES) != 0);
        m_directionalFp->SetShadowBias(entry.directional, 0.0015f * light.shadow_bias);
        m_directionalFp->SetNormalShadowBias(entry.directional, 2.5f * light.shadow_normal_bias);
        m_directionalFp->SetContactShadow(entry.directional, light.contact_shadow_length, light.contact_shadow_thickness);
        m_directionalFp->SetAngularDiameter(entry.directional, light.angular_diameter);
        m_directionalFp->SetLightingChannelMask(entry.directional, light.layers);
        m_directionalFp->SetAffectsGIFactor(entry.directional, light.fog_energy);
        m_directionalFp->SetDirection(entry.directional, direction);
        m_directionalFp->SetRgbIntensity(entry.directional, Render::PhotometricColor<Render::PhotometricUnit::Lux>(intensity));
        m_directionalFp->SetShadowFarClipDistance(entry.directional, AZStd::max(light.shadow_distance, 1.0f));
        entry.shadow = (light.flags & SPEED_ATOM_LIGHT_SHADOW) != 0;
        UpdateShadowedSun();
        break;
    case SPEED_ATOM_LIGHT_POINT:
        if (!entry.point.IsValid())
        {
            entry.point = m_pointFp->AcquireLight();
        }
        ApplyLocalLight(entry);
        break;
    case SPEED_ATOM_LIGHT_AREA:
        {
            if (!entry.quad.IsValid())
            {
                entry.quad = m_quadFp->AcquireLight();
            }
            const Vector3 up = ToAtom(light.up[0], light.up[1], light.up[2]).GetNormalizedSafe();
            Render::QuadLightData quad;
            position.StoreToFloat3(quad.m_position.data());
            quad.m_invAttenuationRadiusSquared = 1.0f / (range * range);
            up.Cross(direction).StoreToFloat3(quad.m_leftDir.data()); // left x up is the direction of the light
            up.StoreToFloat3(quad.m_upDir.data());
            quad.m_halfWidth = AZStd::max(light.size[0], kMinLightRadius) * 0.5f;
            quad.m_halfHeight = AZStd::max(light.size[1], kMinLightRadius) * 0.5f;
            quad.m_lightingChannelMask = light.layers;
            quad.m_affectsGIFactor = light.fog_energy;
            m_quadFp->SetQuadData(entry.quad, quad);
            m_quadFp->SetRgbIntensity(entry.quad, Render::PhotometricColor<Render::PhotometricUnit::Nit>(intensity));
        }
        break;
    default:
        if (!entry.disk.IsValid())
        {
            entry.disk = m_diskFp->AcquireLight();
        }
        ApplyLocalLight(entry);
        break;
    }
    return SPEED_ATOM_OK;
}

void SceneHost::RemoveLight(uint64_t id)
{
    const auto found = m_lights.find(id);
    if (found != m_lights.end())
    {
        ReleaseLight(found->second);
        m_lights.erase(found);
        UpdateShadowedSun();
    }
}

SpeedAtomStatus SceneHost::SetDecal(uint64_t id, const SpeedAtomSceneDecal& decal)
{
    const float fades[] = { decal.color_mix, decal.emission, decal.upper_fade, decal.lower_fade, decal.normal_fade, decal.max_distance };
    const float* size = decal.half_size;
    if (!m_decalFp || !AllFinite(decal.position, 3) || !AllFinite(decal.axes, 9) || !AllFinite(size, 3) || !AllFinite(decal.color, 4) ||
        !AllFinite(fades, AZ_ARRAY_SIZE(fades)) || size[0] <= 0.0f || size[1] <= 0.0f || size[2] <= 0.0f || decal.order > 255)
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid decal description");
    }
    const auto found = m_decals.find(id);
    DecalEntry entry = found != m_decals.end() ? found->second : DecalEntry{ m_decalFp->AcquireDecal(), {} };
    if (!entry.handle.IsValid())
    {
        return Fail(SPEED_ATOM_INTERNAL, "there are too many decals");
    }

    Render::DecalData data;
    const uint64_t textures[] = { decal.color_texture, decal.normal_texture, decal.orm_texture, decal.emission_texture };
    uint32_t* indices[] = { &data.m_hostAlbedoTexture, &data.m_hostNormalTexture, &data.m_hostOrmTexture, &data.m_hostEmissionTexture };
    for (size_t i = 0; i < entry.images.size(); ++i)
    {
        entry.images[i] = textures[i] != 0 ? FindTexture(textures[i]) : nullptr;
        if (entry.images[i])
        {
            *indices[i] = entry.images[i]->GetImageView()->GetDeviceImageView(RHI::MultiDevice::DefaultDeviceIndex)->GetBindlessReadIndex();
        }
    }

    const Vector3 position = ToAtom(decal.position[0], decal.position[1], decal.position[2]);
    position.StoreToFloat3(data.m_position.data());
    // The same axes as for reflection probes: Atom's Y is the host's -Z and its Z is the host's Y.
    const float* axes = decal.axes;
    Quaternion::CreateFromMatrix3x3(Matrix3x3::CreateFromColumns(
        ToAtom(axes[0], axes[1], axes[2]), -ToAtom(axes[6], axes[7], axes[8]), ToAtom(axes[3], axes[4], axes[5])).GetOrthogonalized())
        .GetNormalized().StoreToFloat4(data.m_quaternion.data());
    data.m_halfSize = { { size[0], size[2], size[1] } };
    data.m_decalColor = { { decal.color[0], decal.color[1], decal.color[2] } };
    data.m_opacity = decal.color[3];
    data.m_sortKey = static_cast<uint8_t>(decal.order);
    data.m_textureArrayIndex = Render::DecalData::HostTextures;
    data.m_maxDrawDistance = AZStd::max(decal.max_distance, 0.0f);
    data.m_hostUpperFade = decal.upper_fade;
    data.m_hostLowerFade = decal.lower_fade;
    data.m_hostNormalFade = decal.normal_fade;
    data.m_hostEmission = decal.emission;
    data.m_hostAlbedoMix = decal.color_mix;
    data.m_hostLayers = decal.layers;
    m_decalFp->SetDecalData(entry.handle, data);
    m_decalFp->SetDecalPosition(entry.handle, position); // Only this updates the bounds, with which objects know that they have decals.
    m_decals[id] = AZStd::move(entry);
    return SPEED_ATOM_OK;
}

void SceneHost::RemoveDecal(uint64_t id)
{
    const auto found = m_decals.find(id);
    if (found != m_decals.end())
    {
        m_decalFp->ReleaseDecal(found->second.handle);
        m_decals.erase(found);
    }
}

SceneHost::SharedHandle& SceneHost::SharedHandle::operator=(SharedHandle&& other) noexcept
{
    AZStd::swap(value, other.value);
    return *this;
}

SceneHost::SharedHandle::~SharedHandle()
{
    if (value)
    {
        CloseHandle(value);
    }
}

SceneHost::SharedImage SceneHost::CreateSharedCubemap(const char* name, uint32_t size, uint16_t mips)
{
    RHI::ImageDescriptor descriptor = RHI::ImageDescriptor::CreateCubemap(
        RHI::ImageBindFlags::Color | RHI::ImageBindFlags::ShaderReadWrite, size, RHI::Format::R16G16B16A16_FLOAT);
    descriptor.m_mipLevels = mips;
    return CreateSharedImage(name, descriptor, RHI::ImageViewDescriptor::CreateCubemap());
}

SceneHost::SharedImage SceneHost::CreateSharedImage(
    const char* name, const RHI::ImageDescriptor& descriptor, const RHI::ImageViewDescriptor& view)
{
    RPI::CreateAttachmentImageRequest request;
    request.m_imageName = Name(name);
    request.m_imagePool = RPI::ImageSystemInterface::Get()->GetSystemAttachmentPool().get();
    request.m_imageDescriptor = descriptor;
    request.m_imageDescriptor.m_isShareable = true;
    request.m_imageViewDescriptor = &view;
    const Data::Instance<RPI::AttachmentImage> image = RPI::AttachmentImage::Create(request);
    SharedImage result;
    if (image)
    {
        auto& device = static_cast<DX12::Device&>(*RHI::RHISystemInterface::Get()->GetDevice());
        auto* native = static_cast<DX12::Image*>(image->GetRHIImage()->GetDeviceImage(0).get())->GetMemoryView().GetMemory();
        HANDLE shared = nullptr;
        if (native && device.CreateSharedHandle(native, shared) == RHI::ResultCode::Success && shared)
        {
            result.handle.value = shared;
            result.image = image;
        }
    }
    return result;
}

SpeedAtomStatus SceneHost::CreateSky(SpeedAtomSceneSkyImages& images)
{
    for (const uint32_t size : { images.background_size, images.specular_size, images.diffuse_size })
    {
        if (size < kMinSkySize || size > kMaxSkySize)
        {
            return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid size of a sky image");
        }
    }
    auto sky = AZStd::make_unique<Sky>();
    sky->background = CreateSharedCubemap("SpeedSkyBackground", images.background_size, 1);
    sky->specular = CreateSharedCubemap("SpeedSkySpecular", images.specular_size, SPEED_ATOM_SKY_ROUGHEST_MIP + 1);
    sky->diffuse = CreateSharedCubemap("SpeedSkyDiffuse", images.diffuse_size, 1);
    if (!sky->background.image || !sky->specular.image || !sky->diffuse.image)
    {
        return Fail(SPEED_ATOM_SHARING_UNSUPPORTED, "cannot create shared sky images");
    }
    images.background_handle = sky->background.handle.ForHost();
    images.specular_handle = sky->specular.handle.ForHost();
    images.diffuse_handle = sky->diffuse.handle.ForHost();
    m_environments[m_environment].sky = AZStd::move(sky);
    return SPEED_ATOM_OK;
}

SpeedAtomStatus SceneHost::CreateProbeImage(uint64_t id, uint32_t size, uint64_t& handle)
{
    if (size < kMinSkySize || size > kMaxSkySize)
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid size of a reflection probe image");
    }
    SharedImage image = CreateSharedCubemap("SpeedReflectionProbe", size, SPEED_ATOM_SKY_ROUGHEST_MIP + 1);
    if (!image.image)
    {
        return Fail(SPEED_ATOM_SHARING_UNSUPPORTED, "cannot create a shared reflection probe image");
    }
    handle = image.handle.ForHost();
    RemoveProbe(id); // It shows the previous image.
    m_probes[id].image = AZStd::move(image);
    return SPEED_ATOM_OK;
}

SpeedAtomStatus SceneHost::SetProbe(uint64_t id, const SpeedAtomSceneReflectionProbe& probe)
{
    if (!AllFinite(probe.position, 3) || !AllFinite(probe.axes, 9) || !AllFinite(probe.size, 3) || !AllFinite(probe.capture_position, 3) ||
        !AllFinite(&probe.blend_distance, 1) || !AllFinite(&probe.intensity, 1) || !AllFinite(&probe.exposure, 1) ||
        !AllFinite(probe.ambient, 3) || probe.size[0] <= 0.0f || probe.size[1] <= 0.0f || probe.size[2] <= 0.0f ||
        probe.exposure <= 0.0f || probe.ambient_mode > SPEED_ATOM_PROBE_AMBIENT_COLOR)
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid reflection probe description");
    }
    const auto found = m_probes.find(id);
    if (found == m_probes.end())
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "the reflection probe has no image");
    }
    // The axes in Atom's world: its Y is the host's -Z and its Z is the host's Y.
    const float* axes = probe.axes;
    const Quaternion rotation = Quaternion::CreateFromMatrix3x3(Matrix3x3::CreateFromColumns(
        ToAtom(axes[0], axes[1], axes[2]), -ToAtom(axes[6], axes[7], axes[8]), ToAtom(axes[3], axes[4], axes[5])).GetOrthogonalized());
    const Vector3 position = ToAtom(probe.position[0], probe.position[1], probe.position[2]);
    const Transform transform = Transform::CreateFromQuaternionAndTranslation(rotation, position);
    const Vector3 size(probe.size[0], probe.size[2], probe.size[1]);
    const float blendDistance = AZStd::max(probe.blend_distance, 0.0f);

    ProbeEntry& entry = found->second;
    if (entry.handle.IsNull())
    {
        entry.handle = m_probeFp->AddReflectionProbe(transform, probe.box_projection != 0);
        m_probeFp->ShowVisualization(entry.handle, false);
        m_probeFp->SetCubeMap(entry.handle, entry.image.image, AZStd::string());
    }
    else
    {
        m_probeFp->SetTransform(entry.handle, transform);
    }
    m_probeFp->SetOuterExtents(entry.handle, size);
    m_probeFp->SetInnerExtents(entry.handle, (size - Vector3(2.0f * blendDistance)).GetMax(Vector3::CreateZero()));
    m_probeFp->SetRenderExposure(entry.handle, log2f(probe.exposure));

    Render::ReflectionProbeLayer layer;
    layer.m_blendDistance = blendDistance;
    layer.m_intensity = AZStd::max(probe.intensity, 0.0f);
    layer.m_useParallaxCorrection = probe.box_projection != 0;
    layer.m_capturePosition = transform.GetInverse().TransformPoint(
        ToAtom(probe.capture_position[0], probe.capture_position[1], probe.capture_position[2]));
    layer.m_ambient = probe.ambient_mode == SPEED_ATOM_PROBE_AMBIENT_IMAGE ? Render::ReflectionProbeLayer::Ambient::CubeMap
        : probe.ambient_mode == SPEED_ATOM_PROBE_AMBIENT_COLOR             ? Render::ReflectionProbeLayer::Ambient::Color
                                                                           : Render::ReflectionProbeLayer::Ambient::None;
    layer.m_ambientColor = ToLightColor(probe.ambient);
    m_probeFp->SetLayer(entry.handle, layer);
    return SPEED_ATOM_OK;
}

void SceneHost::RemoveProbe(uint64_t id)
{
    const auto found = m_probes.find(id);
    if (found != m_probes.end())
    {
        if (!found->second.handle.IsNull())
        {
            m_probeFp->RemoveReflectionProbe(found->second.handle);
        }
        m_probes.erase(found);
    }
}

SpeedAtomStatus SceneHost::CreateCopyImage(uint32_t height, uint64_t& handle)
{
    if (height == 0 || height > kMaxCopyImageHeight)
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid height of the image for copies");
    }
    const RHI::Format format = RHI::Format::R32G32B32A32_FLOAT;
    SharedImage image = CreateSharedImage("SpeedHostCopies",
        RHI::ImageDescriptor::Create2D(
            RHI::ImageBindFlags::Color | RHI::ImageBindFlags::ShaderReadWrite, SPEED_ATOM_SCENE_COPY_IMAGE_WIDTH, height, format),
        RHI::ImageViewDescriptor::Create(format, 0, 0));
    if (!image.image)
    {
        return Fail(SPEED_ATOM_SHARING_UNSUPPORTED, "cannot create a shared image for copies");
    }
    handle = image.handle.ForHost();
    m_newCopyImage = AZStd::move(image);
    return SPEED_ATOM_OK;
}

SpeedAtomStatus SceneHost::UseCopyImage()
{
    static const Name name("m_hostCopies");
    RHI::ShaderInputNameIndex index(name);
    const Data::Instance<RPI::ShaderResourceGroup> srg = m_scene->GetShaderResourceGroup();
    if (!m_newCopyImage.image || !srg || !srg->SetImage(index, m_newCopyImage.image))
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "there is no new image for copies, or the shaders have no place for it");
    }
    m_copyImage = AZStd::move(m_newCopyImage);
    m_newCopyImage = {};
    return SPEED_ATOM_OK;
}

SpeedAtomStatus SceneHost::GetImageFence(uint64_t& handle)
{
    if (!m_assets->imageFence)
    {
        auto& device = static_cast<DX12::Device&>(*RHI::RHISystemInterface::Get()->GetDevice());
        auto fence = AZStd::make_unique<ImageFence>();
        HANDLE shared = nullptr;
        if (fence->written.InitShared(device.GetDevice(), RHI::FenceState::Reset) != RHI::ResultCode::Success ||
            device.CreateSharedHandle(fence->written.Get(), shared) != RHI::ResultCode::Success || !shared)
        {
            return Fail(SPEED_ATOM_SHARING_UNSUPPORTED, "cannot create a shared fence for images");
        }
        fence->handle.value = shared;
        m_assets->imageFence = AZStd::move(fence);
    }
    handle = m_assets->imageFence->handle.ForHost();
    return SPEED_ATOM_OK;
}

SpeedAtomStatus SceneHost::ImagesWritten(uint64_t fenceValue)
{
    if (!m_assets->imageFence)
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "the host has not opened the fence for images");
    }
    auto& device = static_cast<DX12::Device&>(*RHI::RHISystemInterface::Get()->GetDevice());
    // Atom has submitted its earlier frames by now, so only later ones wait.
    ID3D12CommandQueue* queue = device.GetCommandQueueContext().GetCommandQueue(RHI::HardwareQueueClass::Graphics).GetPlatformQueue();
    if (!queue || FAILED(queue->Wait(m_assets->imageFence->written.Get(), fenceValue)))
    {
        return Fail(SPEED_ATOM_DEVICE_REMOVED, "cannot wait for the images");
    }
    return SPEED_ATOM_OK;
}

void SceneHost::SelectEnvironment(uint32_t index)
{
    m_environment = index;
    m_atmosphereFp->SetSkyViewImage(azrtti_cast<RPI::AttachmentImage*>(m_environments[index].atmosphere.image.get()));
}

SpeedAtomStatus SceneHost::SetEnvironment(const SpeedAtomSceneEnvironment& environment)
{
    if (environment.background_source > SPEED_ATOM_SKY_IMAGES || environment.light_source > SPEED_ATOM_SKY_IMAGES ||
        !AllFinite(environment.background, 3) || !AllFinite(environment.ambient, 3) || !AllFinite(environment.reflection, 3))
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid environment description");
    }
    EnvironmentEntry& entry = m_environments[m_environment];
    const bool imageBackground = environment.background_source == SPEED_ATOM_SKY_IMAGES;
    const bool imageLight = environment.light_source == SPEED_ATOM_SKY_IMAGES;
    if ((imageBackground || imageLight) && !entry.sky)
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "there are no sky images");
    }
    const auto colorImage = [&entry](int use, const float color[3]) -> Data::Instance<RPI::Image>
    {
        EnvironmentEntry::ColorImage& cached = entry.colors[use];
        if (!cached.image || std::memcmp(cached.color, color, sizeof(cached.color)) != 0)
        {
            const auto asset = CreateColorCube(color);
            cached.image = asset.IsReady() ? RPI::StreamingImage::FindOrCreate(asset) : nullptr;
            std::memcpy(cached.color, color, sizeof(cached.color));
        }
        return cached.image;
    };
    float ambient[3];
    float reflection[3];
    ToLightColor(environment.ambient).StoreToFloat3(ambient);
    ToLightColor(environment.reflection).StoreToFloat3(reflection);
    const Data::Instance<RPI::Image> background = imageBackground ? entry.sky->background.image : colorImage(0, environment.background);
    const Data::Instance<RPI::Image> diffuse = imageLight ? entry.sky->diffuse.image : colorImage(1, ambient);
    const Data::Instance<RPI::Image> specular = imageLight ? entry.sky->specular.image : colorImage(2, reflection);
    if (!background || !diffuse || !specular)
    {
        return Fail(SPEED_ATOM_INTERNAL, "cannot create the environment images");
    }
    m_iblFp->SetImages(diffuse, specular);
    m_iblFp->SetExposure(0.0f);
    m_skyFp->SetSkyboxMode(Render::SkyBoxMode::Cubemap);
    m_skyFp->SetCubemap(background);
    m_skyFp->SetCubemapExposure(0.0f);
    m_skyFp->Enable(true);
    return SPEED_ATOM_OK;
}

namespace
{
    // Godot's glow adds up blurs of 1/2, 1/4, ... of the image size. Atom adds stage 4 to 3, the result to 2 and so on,
    // so each stage only needs the ratio with the one before. Atom has 5 stages; the last one stands for the levels 5 to 7.
    void ApplyGlow(Render::BloomSettingsInterface& bloom, const SpeedAtomScenePostEffects& effects, float exposure)
    {
        constexpr uint32_t stageCount = Render::Bloom::MaxStageCount;
        // Six times the deviation of Godot's kernel, 2 pixels of the level. Godot blurs the result of the level before, Atom
        // gets about the same extra width from adding up the stages.
        constexpr float kernelPixels = 12.0f;

        float weights[stageCount] = {};
        float lastWidth = 0.0f; // of the last stage, relative to level 5
        float highest = 0.0f;
        for (uint32_t level = 0; level < SPEED_ATOM_GLOW_LEVELS; ++level)
        {
            const float weight = AZStd::max(effects.glow_levels[level], 0.0f);
            const uint32_t stage = AZStd::min(level, stageCount - 1);
            weights[stage] += weight;
            highest = AZStd::max(highest, weights[stage]);
            if (level >= stageCount - 1)
            {
                lastWidth += weight * float(1u << (level - (stageCount - 1)));
            }
        }
        const float lastWeight = weights[stageCount - 1];
        lastWidth = lastWeight > 0.0f ? lastWidth / lastWeight : 1.0f;

        // A stage passes on the ones after it, so its own weight can be small but not zero.
        const float lowest = highest * 0.01f;
        float ratios[stageCount] = {};
        bool needed = false;
        for (uint32_t stage = stageCount; stage-- > 0;)
        {
            needed = needed || weights[stage] > lowest;
            weights[stage] = needed ? AZStd::max(weights[stage], lowest) : 0.0f;
        }
        for (uint32_t stage = 0; stage < stageCount; ++stage)
        {
            const float previous = stage > 0 ? weights[stage - 1] : 1.0f;
            ratios[stage] = previous > 0.0f ? weights[stage] / previous : 0.0f;
        }
        ratios[0] *= effects.glow_intensity;

        bloom.SetEnabled(true);
        bloom.SetGodotGlowEnabled(true);
        bloom.SetIntensity(1.0f);
        bloom.SetThreshold(effects.glow_threshold);
        bloom.SetGodotThresholdRange(effects.glow_threshold_range);
        bloom.SetGodotMinimumGlow(effects.glow_minimum);
        bloom.SetGodotLuminanceCap(effects.glow_luminance_cap);
        bloom.SetGodotExposure(exposure);
        bloom.SetGodotBlendMode(effects.glow_blend_mode);
        bloom.SetGodotWhite(effects.glow_white);
        bloom.SetGodotMix(effects.glow_intensity);
        bloom.SetTintStage0(Vector3(ratios[0]));
        bloom.SetTintStage1(Vector3(ratios[1]));
        bloom.SetTintStage2(Vector3(ratios[2]));
        bloom.SetTintStage3(Vector3(ratios[3]));
        bloom.SetTintStage4(Vector3(ratios[4]));
        bloom.SetKernelSizeStage0(kernelPixels);
        bloom.SetKernelSizeStage1(kernelPixels);
        bloom.SetKernelSizeStage2(kernelPixels);
        bloom.SetKernelSizeStage3(kernelPixels);
        bloom.SetKernelSizeStage4(kernelPixels * lastWidth);
    }

    // Atom's own bloom. It sets everything that ApplyGlow changes, because the setting can switch between them.
    void ApplyAtomGlow(Render::BloomSettingsInterface& bloom, const SpeedAtomScenePostEffects& effects, float exposure)
    {
        bloom.SetEnabled(true);
        bloom.SetGodotGlowEnabled(false);
        bloom.SetIntensity(Render::Bloom::DefaultIntensity * AZStd::max(effects.glow_intensity, 0.0f));
        bloom.SetThreshold(AZStd::max(effects.glow_threshold, 0.0f) / exposure); // Atom applies the exposure after the bloom
        bloom.SetTintStage0(Render::Bloom::DefaultTint);
        bloom.SetTintStage1(Render::Bloom::DefaultTint);
        bloom.SetTintStage2(Render::Bloom::DefaultTint);
        bloom.SetTintStage3(Render::Bloom::DefaultTint);
        bloom.SetTintStage4(Render::Bloom::DefaultTint);
        bloom.SetKernelSizeStage0(Render::Bloom::DefaultScreenPercentStage0);
        bloom.SetKernelSizeStage1(Render::Bloom::DefaultScreenPercentStage1);
        bloom.SetKernelSizeStage2(Render::Bloom::DefaultScreenPercentStage2);
        bloom.SetKernelSizeStage3(Render::Bloom::DefaultScreenPercentStage3);
        bloom.SetKernelSizeStage4(Render::Bloom::DefaultScreenPercentStage4);
    }
} // namespace

SpeedAtomStatus SceneHost::SetPostEffects(const SpeedAtomScenePostEffects& effects)
{
    const float values[] = { effects.exposure, effects.brightness, effects.contrast, effects.saturation, effects.ao_radius, effects.ao_strength,
        effects.ao_power, effects.auto_exposure_min, effects.auto_exposure_max, effects.auto_exposure_target, effects.auto_exposure_speed,
        effects.glow_intensity, effects.glow_threshold, effects.glow_threshold_range, effects.glow_minimum, effects.glow_luminance_cap,
        effects.glow_white, effects.fog_color[0], effects.fog_color[1], effects.fog_color[2], effects.fog_density, effects.fog_begin,
        effects.fog_end, effects.fog_curve, effects.fog_height, effects.fog_height_density, effects.fog_sun_scatter,
        effects.fog_aerial_perspective, effects.fog_background, effects.dof_near_begin, effects.dof_near_end,
        effects.dof_far_begin, effects.dof_far_end, effects.dof_radius,
        effects.reflections_fade_in, effects.reflections_fade_out, effects.reflections_depth_tolerance };
    const bool glow = (effects.flags & SPEED_ATOM_POST_GLOW) != 0;
    const bool autoExposure = (effects.flags & SPEED_ATOM_POST_AUTO_EXPOSURE) != 0;
    if (effects.tonemapper > SPEED_ATOM_TONEMAP_PIECEWISE || effects.fog_mode > SPEED_ATOM_FOG_DEPTH || effects.dof_radius < 0.0f || !AllFinite(values, AZ_ARRAY_SIZE(values)) ||
        effects.exposure < 0.0f || !AllFinite(effects.curve, AZ_ARRAY_SIZE(effects.curve)) || !AllFinite(effects.glow_levels, SPEED_ATOM_GLOW_LEVELS) ||
        effects.ambient_occlusion > SPEED_ATOM_AO_CUSTOM || effects.glow_blend_mode > SPEED_ATOM_GLOW_MIX ||
        (effects.ambient_occlusion == SPEED_ATOM_AO_CUSTOM && effects.ao_radius <= 0.0f) ||
        effects.reflections_fade_in < 0.0f || effects.reflections_fade_out < 0.0f ||
        ((effects.flags & SPEED_ATOM_POST_REFLECTIONS) != 0 && effects.reflections_depth_tolerance <= 0.0f) ||
        (effects.fog_mode == SPEED_ATOM_FOG_DEPTH && effects.fog_end <= effects.fog_begin) || (glow && effects.glow_white < 1.0f) ||
        (autoExposure &&
            (effects.auto_exposure_min <= 0.0f || effects.auto_exposure_max < effects.auto_exposure_min || effects.auto_exposure_target <= 0.0f ||
                effects.auto_exposure_speed <= 0.0f)))
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid post effects description");
    }
    const Data::Instance<RPI::Image> correction = FindTexture(effects.color_correction);
    if (effects.color_correction != 0 && (!correction || correction->GetDescriptor().m_dimension != RHI::ImageDimension::Image3D))
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "the color correction is not a 3D texture");
    }

    Render::DisplayMapperConfigurationDescriptor configuration;
    // This type also has Atom's ACES. The type Aces has no adjustments.
    configuration.m_operationType = Render::DisplayMapperOperationType::Godot;
    static_assert(SPEED_ATOM_TONEMAP_ATOM_ACES == 5 && SPEED_ATOM_TONEMAP_PIECEWISE == 6, "have to match GODOT_TONEMAP_* of TonemapGodot.azsli");
    Render::GodotTonemapParameters& parameters = configuration.m_godotTonemapParameters;
    parameters.m_curve = effects.tonemapper;
    static_assert(sizeof(parameters.m_curveParameters) == sizeof(effects.curve));
    std::memcpy(parameters.m_curveParameters, effects.curve, sizeof(effects.curve));
    parameters.m_adjustmentsEnabled = (effects.flags & SPEED_ATOM_POST_ADJUSTMENTS) != 0;
    parameters.m_brightness = effects.brightness;
    parameters.m_contrast = effects.contrast;
    parameters.m_saturation = effects.saturation;
    parameters.m_colorCorrection = correction;
    parameters.m_colorCorrectionIsCurves = (effects.flags & SPEED_ATOM_POST_CORRECTION_CURVES) != 0;
    parameters.m_ditherEnabled = (effects.flags & SPEED_ATOM_POST_DITHER) != 0;
    // For tests: SPEED_ATOM_ORIGINAL_ACES=1 uses Atom's own pass for ACES, which should give the same image without adjustments.
    static const bool originalAces = std::getenv("SPEED_ATOM_ORIGINAL_ACES") != nullptr;
    if (originalAces && effects.tonemapper == SPEED_ATOM_TONEMAP_ATOM_ACES)
    {
        configuration.m_operationType = Render::DisplayMapperOperationType::Aces;
    }
    m_displayMapperFp->RegisterDisplayMapperConfiguration(configuration);

    // Atom's exposure is in stops. The lower limit makes the image black.
    constexpr float minExposure = 1.0e-9f;
    constexpr float middleGray = 0.18f; // Atom's eye adaptation gives the average luminance this brightness
    const float exposure = AZStd::max(effects.exposure, minExposure);
    auto* exposureControl = m_postSettings->GetOrCreateExposureControlSettingsInterface();
    exposureControl->SetManualCompensation(std::log2(autoExposure ? exposure * effects.auto_exposure_target / middleGray : exposure));
    exposureControl->SetExposureControlType(autoExposure ? Render::ExposureControl::ExposureControlType::EyeAdaptation
                                                         : Render::ExposureControl::ExposureControlType::ManualOnly);
    if (autoExposure)
    {
        exposureControl->SetEyeAdaptationExposureMin(std::log2(effects.auto_exposure_min / middleGray));
        exposureControl->SetEyeAdaptationExposureMax(std::log2(effects.auto_exposure_max / middleGray));
    }
    EnvironmentEntry& entry = m_environments[m_environment];
    if (autoExposure != (entry.autoExposureSpeed > 0.0f))
    {
        entry.autoExposureJumpFrames = 3; // start with the right exposure instead of moving there
    }
    entry.autoExposureSpeed = autoExposure ? effects.auto_exposure_speed : 0.0f;

    Render::BloomSettingsInterface* bloom = m_postSettings->GetOrCreateBloomSettingsInterface();
    if (glow && (effects.flags & SPEED_ATOM_POST_ATOM_GLOW) != 0)
    {
        ApplyAtomGlow(*bloom, effects, exposure);
    }
    else if (glow)
    {
        // The result of auto exposure is only known on the GPU, so with it the glow assumes an average luminance equal to the target.
        ApplyGlow(*bloom, effects, exposure);
    }
    else
    {
        bloom->SetEnabled(false);
    }

    Render::AoSettingsInterface* ao = m_postSettings->GetOrCreateAoSettingsInterface();
    ao->SetEnabled(effects.ambient_occlusion != SPEED_ATOM_AO_OFF);
    if (effects.ambient_occlusion == SPEED_ATOM_AO_CUSTOM)
    {
        ao->SetAoMethod(Render::Ao::AoMethodType::GTAO);
        ao->SetGtaoWorldRadius(effects.ao_radius);
        ao->SetGtaoStrength(effects.ao_strength);
        ao->SetGtaoPower(effects.ao_power);
    }
    else
    {
        ao->SetAoMethod(Render::Ao::AoMethodType::SSAO);
    }

    Render::DeferredFogSettingsInterface* fog = m_postSettings->GetOrCreateDeferredFogSettingsInterface();
    fog->SetEnabled(effects.fog_mode != SPEED_ATOM_FOG_OFF);
    fog->SetGodotFogShaderOption(true);
    fog->SetEnableFogLayerShaderOption(false);
    fog->SetUseNoiseTextureShaderOption(false);
    fog->SetFogMode(effects.fog_mode == SPEED_ATOM_FOG_DEPTH ? Render::FogMode::Linear : Render::FogMode::Exponential);
    fog->SetFogColor(Vector3::CreateFromFloat3(effects.fog_color));
    fog->SetFogDensity(effects.fog_density);
    fog->SetFogStartDistance(effects.fog_begin);
    fog->SetFogEndDistance(effects.fog_end);
    fog->SetGodotDepthCurve(effects.fog_curve);
    fog->SetGodotHeight(effects.fog_height);
    fog->SetGodotHeightDensity(effects.fog_height_density);
    fog->SetGodotSunScatter(effects.fog_sun_scatter);
    fog->SetGodotAerialPerspective(effects.fog_aerial_perspective);
    fog->SetGodotSkyAffect(effects.fog_background);

    Render::DepthOfFieldSettingsInterface* dof = m_postSettings->GetOrCreateDepthOfFieldSettingsInterface();
    dof->SetGodotEnabled(true);
    dof->SetGodotNearBegin(effects.dof_near_begin);
    dof->SetGodotNearEnd(effects.dof_near_end);
    dof->SetGodotFarBegin(effects.dof_far_begin);
    dof->SetGodotFarEnd(effects.dof_far_end);
    dof->SetGodotRadius(effects.dof_radius);
    dof->SetEnabled((effects.flags & SPEED_ATOM_POST_DEPTH_OF_FIELD) != 0);

    Render::SSROptions reflections;
    reflections.m_enable = (effects.flags & SPEED_ATOM_POST_REFLECTIONS) != 0;
    reflections.m_halfResolution = (effects.flags & SPEED_ATOM_POST_REFLECTIONS_HALF_SIZE) != 0;
    reflections.m_reflectionMethod = Render::SSROptions::ReflectionMethod::ScreenSpace; // no ray tracing
    reflections.m_maxDepthThreshold = effects.reflections_depth_tolerance;
    reflections.m_fadeIn = effects.reflections_fade_in;
    reflections.m_fadeOut = effects.reflections_fade_out;
    // Godot's limits for rough surfaces. It does not limit the length of rays or the brightness of what they hit.
    reflections.m_maxRoughness = 0.7f;
    reflections.m_roughnessFadeRange = 0.1f;
    reflections.m_maxRayDistance = 1000.0f;
    reflections.m_luminanceClamp = false;
    m_reflectionsFp->SetSSROptions(reflections);
    m_postSettings->OnConfigChanged();
    return SPEED_ATOM_OK;
}

SpeedAtomStatus SceneHost::SetAtmosphere(const SpeedAtomSceneAtmosphere& atmosphere)
{
    Render::SkyAtmosphereSettings settings;
    if (!atmosphere.enabled)
    {
        m_atmosphereFp->SetSettings(settings);
        return SPEED_ATOM_OK;
    }
    const float values[] = { atmosphere.rayleigh_height, atmosphere.mie_height, atmosphere.mie_anisotropy, atmosphere.planet_radius,
        atmosphere.atmosphere_height, atmosphere.ground_height, atmosphere.aerial_strength, atmosphere.aerial_energy, atmosphere.aerial_distance_scale };
    if (!AllFinite(values, AZ_ARRAY_SIZE(values)) || !AllFinite(atmosphere.sun_direction, 3) || !AllFinite(atmosphere.sun_illuminance, 3) ||
        !AllFinite(atmosphere.rayleigh, 3) || !AllFinite(atmosphere.mie, 3) || !AllFinite(atmosphere.mie_absorption, 3) ||
        !AllFinite(atmosphere.ozone, 3) || !AllFinite(atmosphere.ground_albedo, 3) || atmosphere.rayleigh_height <= 0.0f ||
        atmosphere.mie_height <= 0.0f || atmosphere.planet_radius <= 0.0f || atmosphere.atmosphere_height <= 0.0f)
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid atmosphere description");
    }
    settings.m_enabled = true;
    settings.m_sunDirection = ToAtom(atmosphere.sun_direction[0], atmosphere.sun_direction[1], atmosphere.sun_direction[2]);
    settings.m_sunIlluminance = Vector3::CreateFromFloat3(atmosphere.sun_illuminance);
    settings.m_rayleighScattering = Vector3::CreateFromFloat3(atmosphere.rayleigh);
    settings.m_mieScattering = Vector3::CreateFromFloat3(atmosphere.mie);
    settings.m_mieAbsorption = Vector3::CreateFromFloat3(atmosphere.mie_absorption);
    settings.m_absorption = Vector3::CreateFromFloat3(atmosphere.ozone);
    settings.m_groundAlbedo = Vector3::CreateFromFloat3(atmosphere.ground_albedo);
    settings.m_rayleighHeight = atmosphere.rayleigh_height;
    settings.m_mieHeight = atmosphere.mie_height;
    settings.m_mieAnisotropy = atmosphere.mie_anisotropy;
    settings.m_planetRadius = atmosphere.planet_radius;
    settings.m_groundHeight = atmosphere.ground_height;
    settings.m_atmosphereHeight = atmosphere.atmosphere_height;
    settings.m_aerialStrength = atmosphere.aerial_strength;
    settings.m_aerialEnergy = atmosphere.aerial_energy;
    settings.m_aerialDepthFactor = atmosphere.aerial_distance_scale;
    m_atmosphereFp->SetSettings(settings);
    return SPEED_ATOM_OK;
}

SpeedAtomStatus SceneHost::CreateAtmosphereImage(uint64_t& handle)
{
    using Atmosphere = Render::SkyAtmosphereFeatureProcessorInterface;
    static_assert(Atmosphere::SkyViewWidth == SPEED_ATOM_ATMOSPHERE_WIDTH && Atmosphere::SkyViewHeight == SPEED_ATOM_ATMOSPHERE_HEIGHT);
    constexpr RHI::Format format = RHI::Format::R16G16B16A16_FLOAT;
    SharedImage image = CreateSharedImage("SpeedAtmosphere",
        RHI::ImageDescriptor::Create2D(
            RHI::ImageBindFlags::Color | RHI::ImageBindFlags::ShaderReadWrite, Atmosphere::SkyViewWidth, Atmosphere::SkyViewHeight, format),
        RHI::ImageViewDescriptor::Create(format, 0, 0));
    if (!image.image)
    {
        return Fail(SPEED_ATOM_SHARING_UNSUPPORTED, "cannot create the shared image of the atmosphere");
    }
    handle = image.handle.ForHost();
    m_atmosphereFp->SetSkyViewImage(azrtti_cast<RPI::AttachmentImage*>(image.image.get()));
    m_environments[m_environment].atmosphere = AZStd::move(image);
    return SPEED_ATOM_OK;
}

SpeedAtomStatus SceneHost::SetVolumetricFog(const SpeedAtomSceneVolumetricFog& fog)
{
    Render::VolumetricFogSettings settings;
    if (!fog.enabled)
    {
        m_fogFp->SetSettings(settings);
        m_fogFp->SetVolumes({});
        return SPEED_ATOM_OK;
    }
    constexpr uint32_t maxGrid = 512;
    const float values[] = { fog.length, fog.detail_spread, fog.temporal_blend, fog.density, fog.anisotropy, fog.ambient_inject,
        fog.sky_contribution, fog.sky_affect };
    if (!AllFinite(values, AZ_ARRAY_SIZE(values)) || !AllFinite(fog.albedo, 3) || !AllFinite(fog.emission, 3) || !AllFinite(fog.ambient, 3) ||
        fog.length <= 0.0f || fog.detail_spread <= 0.0f || fog.density < 0.0f || fog.ambient_inject < 0.0f || fog.grid_size == 0 ||
        fog.grid_size > maxGrid || fog.grid_depth == 0 || fog.grid_depth > maxGrid || fog.volume_count > SPEED_ATOM_SCENE_MAX_FOG_VOLUMES ||
        (fog.volume_count > 0 && fog.volumes == nullptr))
    {
        return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid volumetric fog description");
    }

    AZStd::vector<Render::VolumetricFogVolume> volumes;
    volumes.reserve(fog.volume_count);
    for (uint32_t i = 0; i < fog.volume_count; ++i)
    {
        const SpeedAtomSceneFogVolume& source = fog.volumes[i];
        const float numbers[] = { source.radius, source.density, source.height_falloff, source.edge_fade };
        if (source.struct_size != sizeof(source) || source.shape > SPEED_ATOM_FOG_WORLD || !AllFinite(source.world_to_local, 12) ||
            !AllFinite(source.center, 3) || !AllFinite(source.size, 3) || !AllFinite(source.albedo, 3) || !AllFinite(source.emission, 3) ||
            !AllFinite(numbers, AZ_ARRAY_SIZE(numbers)) || source.edge_fade < 0.0f || source.size[0] <= 0.0f || source.size[1] <= 0.0f ||
            source.size[2] <= 0.0f)
        {
            return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid fog volume");
        }
        Render::VolumetricFogVolume& volume = volumes.emplace_back();
        static_assert(int(SPEED_ATOM_FOG_ELLIPSOID) == int(Render::VolumetricFogShape::Ellipsoid) && int(SPEED_ATOM_FOG_WORLD) == int(Render::VolumetricFogShape::World));
        volume.m_shape = static_cast<Render::VolumetricFogShape>(source.shape);
        for (int row = 0; row < 3; ++row)
        {
            // A position (x, y, z) of Atom is (x, z, -y) in the host's world.
            const float* from = &source.world_to_local[row * 4];
            float* to = &volume.m_worldToLocal[row * 4];
            to[0] = from[0];
            to[1] = -from[2];
            to[2] = from[1];
            to[3] = from[3];
        }
        ToAtom(source.center[0], source.center[1], source.center[2]).StoreToFloat3(volume.m_center);
        volume.m_radius = source.radius;
        volume.m_density = source.density;
        volume.m_heightFalloff = source.height_falloff;
        volume.m_edgeFade = source.edge_fade;
        std::memcpy(volume.m_size, source.size, sizeof(source.size));
        std::memcpy(volume.m_albedo, source.albedo, sizeof(source.albedo));
        std::memcpy(volume.m_emission, source.emission, sizeof(source.emission));
    }

    settings.m_enabled = true;
    settings.m_filterEnabled = fog.filter != 0;
    settings.m_gridSize = fog.grid_size;
    settings.m_gridDepth = fog.grid_depth;
    settings.m_length = fog.length;
    settings.m_detailSpread = fog.detail_spread;
    settings.m_temporalBlend = fog.temporal_blend;
    settings.m_density = fog.density;
    settings.m_albedo = Vector3::CreateFromFloat3(fog.albedo);
    settings.m_emission = Vector3::CreateFromFloat3(fog.emission);
    settings.m_anisotropy = fog.anisotropy;
    settings.m_ambientColor = Vector3::CreateFromFloat3(fog.ambient);
    settings.m_ambientInject = fog.ambient_inject;
    settings.m_skyContribution = fog.sky_contribution;
    settings.m_skyAffect = fog.sky_affect;
    m_fogFp->SetSettings(settings);
    m_fogFp->SetVolumes(volumes);
    return SPEED_ATOM_OK;
}
namespace
{
    // Runs a scene call with the checks every entry point shares; no exception crosses the C boundary.
    template<typename Function>
    SpeedAtomStatus Call(void* instance, uint64_t id, bool argumentsValid, Function&& function)
    {
        SceneHost* host = GetSceneHost(instance);
        if (!host || id == 0 || !argumentsValid)
        {
            return Fail(SPEED_ATOM_INVALID_ARGUMENT, "invalid instance, thread, id or struct_size");
        }
        try
        {
            return function(*host);
        }
        catch (const std::bad_alloc&)
        {
            return Fail(SPEED_ATOM_OUT_OF_MEMORY, "out of memory");
        }
        catch (...)
        {
            return Fail(SPEED_ATOM_INTERNAL, "internal error");
        }
    }

    template<typename T>
    bool HasSize(const T* value)
    {
        return value != nullptr && value->struct_size == sizeof(T);
    }
} // namespace

extern "C"
{
uint32_t SPEED_ATOM_PROBE_CALL speed_atom_scene_version(void)
{
    return SPEED_ATOM_SCENE_VERSION;
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_texture_set(void* instance, uint64_t id, const SpeedAtomSceneTexture* texture)
{
    return Call(instance, id, HasSize(texture), [&](SceneHost& host) { return host.SetTexture(id, *texture); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_texture_set_host(void* instance, uint64_t id, const SpeedAtomSceneHostTexture* texture)
{
    return Call(instance, id, HasSize(texture), [&](SceneHost& host) { return host.SetHostTexture(id, *texture); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_texture_create_shared(
    void* instance, uint64_t id, uint32_t format, uint32_t width, uint32_t height, uint64_t* handle)
{
    return Call(instance, id, handle != nullptr, [&](SceneHost& host) { return host.CreateSharedTexture(id, format, width, height, *handle); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_texture_remove(void* instance, uint64_t id)
{
    return Call(instance, id, true, [&](SceneHost& host) { host.RemoveTexture(id); return SpeedAtomStatus(SPEED_ATOM_OK); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_shader_set(
    void* instance, uint64_t id, const SpeedAtomSceneShader* shaders, uint32_t shader_count)
{
    return Call(instance, id, true, [&](SceneHost& host) { return host.SetShader(id, shaders, shader_count); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_shader_remove(void* instance, uint64_t id)
{
    return Call(instance, id, true, [&](SceneHost& host) { host.RemoveShader(id); return SpeedAtomStatus(SPEED_ATOM_OK); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_shader_globals(void* instance, float time, const void* values, uint32_t values_size)
{
    return Call(instance, 1, true, [&](SceneHost& host) { return host.SetShaderGlobals(time, values, values_size); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_compile_in_background(void* instance, uint32_t enabled)
{
    return Call(instance, 1, true, [&](SceneHost& host) { return host.SetCompilingInBackground(enabled != 0); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_material_set(void* instance, uint64_t id, const SpeedAtomSceneMaterial* material)
{
    return Call(instance, id, HasSize(material), [&](SceneHost& host) { return host.SetMaterial(id, *material); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_typed_material_set(void* instance, uint64_t id, const SpeedAtomSceneTypedMaterial* material)
{
    return Call(instance, id, HasSize(material), [&](SceneHost& host) { return host.SetTypedMaterial(id, *material); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_material_remove(void* instance, uint64_t id)
{
    return Call(instance, id, true, [&](SceneHost& host) { host.RemoveMaterial(id); return SpeedAtomStatus(SPEED_ATOM_OK); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_mesh_set(
    void* instance, uint64_t id, const SpeedAtomSceneSurface* surfaces, uint32_t surface_count)
{
    return Call(instance, id, true, [&](SceneHost& host) { return host.SetMesh(id, surfaces, surface_count); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_mesh_remove(void* instance, uint64_t id)
{
    return Call(instance, id, true, [&](SceneHost& host) { host.RemoveMesh(id); return SpeedAtomStatus(SPEED_ATOM_OK); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_instance_set(void* instance, uint64_t id, const SpeedAtomSceneInstance* object)
{
    return Call(instance, id, HasSize(object), [&](SceneHost& host) { return host.SetInstance(id, *object); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_instance_set_transform(void* instance, uint64_t id, const float transform[12])
{
    return Call(instance, id, transform != nullptr, [&](SceneHost& host) { return host.SetInstanceTransform(id, transform); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_instances_set_transform(
    void* instance, uint32_t count, const uint64_t* ids, const float* transforms)
{
    return Call(instance, count, ids != nullptr && transforms != nullptr,
        [&](SceneHost& host) { return host.SetInstanceTransforms(count, ids, transforms); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_instance_set_pose(void* instance, uint64_t id, const SpeedAtomScenePose* pose)
{
    return Call(instance, id, HasSize(pose), [&](SceneHost& host) { return host.SetInstancePose(id, *pose); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_instance_set_copies(void* instance, uint64_t id, const SpeedAtomSceneCopies* copies)
{
    return Call(instance, id, HasSize(copies), [&](SceneHost& host) { return host.SetCopies(id, *copies); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_copy_image_create(void* instance, uint32_t height, uint64_t* handle)
{
    return Call(instance, 1, handle != nullptr, [&](SceneHost& host) { return host.CreateCopyImage(height, *handle); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_copy_image_use(void* instance)
{
    return Call(instance, 1, true, [&](SceneHost& host) { return host.UseCopyImage(); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_instance_set_gpu_copies(
    void* instance, uint64_t id, const SpeedAtomSceneGpuCopies* copies)
{
    return Call(instance, id, HasSize(copies), [&](SceneHost& host) { return host.SetGpuCopies(id, *copies); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_instance_set_visible(void* instance, uint64_t id, uint32_t visible)
{
    return Call(instance, id, true, [&](SceneHost& host) { return host.SetInstanceVisible(id, visible != 0); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_instance_remove(void* instance, uint64_t id)
{
    return Call(instance, id, true, [&](SceneHost& host) { host.RemoveInstance(id); return SpeedAtomStatus(SPEED_ATOM_OK); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_set_lod_threshold(void* instance, float threshold)
{
    return Call(instance, 1, AllFinite(&threshold, 1) && threshold >= 0.0f,
        [&](SceneHost& host) { host.SetLodThreshold(threshold); return SpeedAtomStatus(SPEED_ATOM_OK); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_light_set(void* instance, uint64_t id, const SpeedAtomSceneLight* light)
{
    return Call(instance, id, HasSize(light), [&](SceneHost& host) { return host.SetLight(id, *light); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_decal_set(void* instance, uint64_t id, const SpeedAtomSceneDecal* decal)
{
    return Call(instance, id, HasSize(decal), [&](SceneHost& host) { return host.SetDecal(id, *decal); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_decal_remove(void* instance, uint64_t id)
{
    return Call(instance, id, true, [&](SceneHost& host) { host.RemoveDecal(id); return SpeedAtomStatus(SPEED_ATOM_OK); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_terrain_set(void* instance, const SpeedAtomSceneTerrain* terrain)
{
    return Call(instance, 1, terrain == nullptr || HasSize(terrain), [&](SceneHost& host) { return host.SetTerrain(terrain); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_terrain_region_set(
    void* instance, int32_t x, int32_t z, const SpeedAtomSceneTerrainRegion* region)
{
    return Call(instance, 1, region == nullptr || HasSize(region), [&](SceneHost& host) { return host.SetTerrainRegion(x, z, region); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_light_remove(void* instance, uint64_t id)
{
    return Call(instance, id, true, [&](SceneHost& host) { host.RemoveLight(id); return SpeedAtomStatus(SPEED_ATOM_OK); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_environment_set(void* instance, const SpeedAtomSceneEnvironment* environment)
{
    return Call(instance, 1, HasSize(environment), [&](SceneHost& host) { return host.SetEnvironment(*environment); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_post_effects_set(void* instance, const SpeedAtomScenePostEffects* effects)
{
    return Call(instance, 1, HasSize(effects), [&](SceneHost& host) { return host.SetPostEffects(*effects); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_volumetric_fog_set(void* instance, const SpeedAtomSceneVolumetricFog* fog)
{
    return Call(instance, 1, HasSize(fog), [&](SceneHost& host) { return host.SetVolumetricFog(*fog); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_atmosphere_set(void* instance, const SpeedAtomSceneAtmosphere* atmosphere)
{
    return Call(instance, 1, HasSize(atmosphere), [&](SceneHost& host) { return host.SetAtmosphere(*atmosphere); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_atmosphere_create_image(void* instance, uint64_t* handle)
{
    return Call(instance, 1, handle != nullptr, [&](SceneHost& host) { return host.CreateAtmosphereImage(*handle); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_sky_create(void* instance, SpeedAtomSceneSkyImages* images)
{
    return Call(instance, 1, HasSize(images), [&](SceneHost& host) { return host.CreateSky(*images); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_reflection_probe_create_image(void* instance, uint64_t id, uint32_t size, uint64_t* handle)
{
    return Call(instance, id, handle != nullptr, [&](SceneHost& host) { return host.CreateProbeImage(id, size, *handle); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_reflection_probe_set(void* instance, uint64_t id, const SpeedAtomSceneReflectionProbe* probe)
{
    return Call(instance, id, HasSize(probe), [&](SceneHost& host) { return host.SetProbe(id, *probe); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_reflection_probe_remove(void* instance, uint64_t id)
{
    return Call(instance, id, true, [&](SceneHost& host) { host.RemoveProbe(id); return SpeedAtomStatus(SPEED_ATOM_OK); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_image_fence(void* instance, uint64_t* handle)
{
    return Call(instance, 1, handle != nullptr, [&](SceneHost& host) { return host.GetImageFence(*handle); });
}

SpeedAtomStatus SPEED_ATOM_PROBE_CALL speed_atom_scene_images_written(void* instance, uint64_t fence_value)
{
    return Call(instance, 1, true, [&](SceneHost& host) { return host.ImagesWritten(fence_value); });
}

const char* SPEED_ATOM_PROBE_CALL speed_atom_scene_last_error(void)
{
    return g_lastError;
}
} // extern "C"
