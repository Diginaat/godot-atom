/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */
#include <Atom/RHI.Reflect/ImageDescriptor.h>

#include <AzCore/Serialization/SerializeContext.h>
#include <AzCore/std/algorithm.h>
#include <AzCore/Utils/TypeHash.h>

namespace AZ::RHI
{
    ImageBindFlags GetImageBindFlags(ScopeAttachmentUsage usage, ScopeAttachmentAccess access)
    {
        switch (usage)
        {
        case ScopeAttachmentUsage::RenderTarget:
            return ImageBindFlags::Color;
        case ScopeAttachmentUsage::DepthStencil:
            return ImageBindFlags::DepthStencil;
        case ScopeAttachmentUsage::Shader:
            switch (access)
            {
            case ScopeAttachmentAccess::ReadWrite:
                return ImageBindFlags::ShaderReadWrite;
            case ScopeAttachmentAccess::Read:
                return ImageBindFlags::ShaderRead;
            case ScopeAttachmentAccess::Write:
                return ImageBindFlags::ShaderWrite;
            }
            break;
        case ScopeAttachmentUsage::Copy:
            switch (access)
            {
            case ScopeAttachmentAccess::Read:
                return ImageBindFlags::CopyRead;
            case ScopeAttachmentAccess::Write:
                return ImageBindFlags::CopyWrite;
            }
            break;
        case ScopeAttachmentUsage::Resolve:
            return ImageBindFlags::CopyWrite;
        case ScopeAttachmentUsage::ShadingRate:
            return ImageBindFlags::ShadingRate;
        case ScopeAttachmentUsage::Predication:
        case ScopeAttachmentUsage::Indirect:
        case ScopeAttachmentUsage::SubpassInput:
        case ScopeAttachmentUsage::InputAssembly:
        case ScopeAttachmentUsage::Uninitialized:
            break;
        default:
            break;
        }
        return ImageBindFlags::None;
    }

    bool ValidateShareableImageDescriptor(const ImageDescriptor& descriptor, AZStd::string& outReason)
    {
        outReason.clear();

        if (descriptor.m_dimension != ImageDimension::Image2D)
        {
            outReason = "shareable image must be 2D";
            return false;
        }
        const bool isPlain = descriptor.m_arraySize >= 1 && descriptor.m_mipLevels == 1 && descriptor.m_isCubemap == 0;
        const bool isCubemap = descriptor.m_arraySize == ImageDescriptor::NumCubeMapSlices && descriptor.m_isCubemap != 0;
        if (!isPlain && !isCubemap)
        {
            outReason = "shareable image must be a single-mip 2D image or array, or one cubemap";
            return false;
        }
        if (descriptor.m_multisampleState.m_samples != 1)
        {
            outReason = "shareable image must not be multisampled";
            return false;
        }
        if (descriptor.m_size.m_width == 0 || descriptor.m_size.m_height == 0 || descriptor.m_size.m_depth > 1)
        {
            outReason = "shareable image must have a non-zero 2D extent";
            return false;
        }
        if (descriptor.m_format != Format::R8G8B8A8_UNORM && descriptor.m_format != Format::R8G8B8A8_UNORM_SRGB &&
            descriptor.m_format != Format::R16G16B16A16_FLOAT && descriptor.m_format != Format::R32_FLOAT &&
            descriptor.m_format != Format::R32G32B32A32_FLOAT)
        {
            outReason = "shareable image format must be R8G8B8A8_UNORM, R8G8B8A8_UNORM_SRGB, R16G16B16A16_FLOAT, R32_FLOAT or R32G32B32A32_FLOAT";
            return false;
        }

        constexpr uint32_t kAllowedBindFlags =
            static_cast<uint32_t>(ImageBindFlags::Color) | static_cast<uint32_t>(ImageBindFlags::ShaderReadWrite);
        const uint32_t bindFlags = static_cast<uint32_t>(descriptor.m_bindFlags);
        if ((bindFlags & static_cast<uint32_t>(ImageBindFlags::Color)) == 0 ||
            (bindFlags & ~kAllowedBindFlags) != 0)
        {
            outReason = "shareable image bind flags must be Color, optionally with ShaderRead and ShaderWrite";
            return false;
        }

        return true;
    }

    void ImageDescriptor::Reflect(AZ::ReflectContext* context)
    {
        if (auto* serializeContext = azrtti_cast<SerializeContext*>(context))
        {
            serializeContext->Class<ImageDescriptor>()
                ->Version(3)
                ->Field("BindFlags", &ImageDescriptor::m_bindFlags)
                ->Field("Dimension", &ImageDescriptor::m_dimension)
                ->Field("Size", &ImageDescriptor::m_size)
                ->Field("ArraySize", &ImageDescriptor::m_arraySize)
                ->Field("MipLevels", &ImageDescriptor::m_mipLevels)
                ->Field("Format", &ImageDescriptor::m_format)
                ->Field("MultisampleState", &ImageDescriptor::m_multisampleState)
                ->Field("SharedQueueMask", &ImageDescriptor::m_sharedQueueMask)
                ->Field("IsCubemap", &ImageDescriptor::m_isCubemap)
                ->Field("IsShareable", &ImageDescriptor::m_isShareable)
                ;
        }
    }

    HashValue64 ImageDescriptor::GetHash(HashValue64 seed /* = 0 */) const
    {
        // Hash field-by-field instead of hashing the object's raw bytes: the struct has tail padding
        // after m_isShareable (and inside MultisampleState) whose indeterminate bytes must not affect
        // the hash of two logically equal descriptors.
        seed = TypeHash64(static_cast<uint32_t>(m_bindFlags), seed);
        seed = TypeHash64(static_cast<uint32_t>(m_dimension), seed);
        seed = TypeHash64(m_size.m_width, seed);
        seed = TypeHash64(m_size.m_height, seed);
        seed = TypeHash64(m_size.m_depth, seed);
        seed = TypeHash64(m_arraySize, seed);
        seed = TypeHash64(m_mipLevels, seed);
        seed = TypeHash64(static_cast<uint32_t>(m_format), seed);
        seed = TypeHash64(static_cast<uint32_t>(m_sharedQueueMask), seed);
        seed = TypeHash64(m_multisampleState.m_samples, seed);
        seed = TypeHash64(m_multisampleState.m_quality, seed);
        seed = TypeHash64(m_multisampleState.m_customPositionsCount, seed);
        const uint32_t customPositionCount =
            AZStd::min<uint32_t>(m_multisampleState.m_customPositionsCount, static_cast<uint32_t>(m_multisampleState.m_customPositions.size()));
        for (uint32_t i = 0; i < customPositionCount; ++i)
        {
            seed = TypeHash64(m_multisampleState.m_customPositions[i].m_x, seed);
            seed = TypeHash64(m_multisampleState.m_customPositions[i].m_y, seed);
        }
        seed = TypeHash64(m_isCubemap, seed);
        seed = TypeHash64(static_cast<uint8_t>(m_isShareable ? 1 : 0), seed);
        return seed;
    }

    ImageDescriptor ImageDescriptor::Create1D(
        ImageBindFlags bindFlags,
        uint32_t width,
        Format format)
    {
        ImageDescriptor descriptor;
        descriptor.m_bindFlags = bindFlags;
        descriptor.m_dimension = ImageDimension::Image1D;
        descriptor.m_size.m_width = width;
        descriptor.m_format = format;
        return descriptor;
    }

    ImageDescriptor ImageDescriptor::Create1DArray(
        ImageBindFlags bindFlags,
        uint32_t width,
        uint16_t arraySize,
        Format format)
    {
        ImageDescriptor descriptor;
        descriptor.m_bindFlags = bindFlags;
        descriptor.m_dimension = ImageDimension::Image1D;
        descriptor.m_size.m_width = width;
        descriptor.m_arraySize = arraySize;
        descriptor.m_format = format;
        return descriptor;
    }

    ImageDescriptor ImageDescriptor::Create2D(
        ImageBindFlags bindFlags,
        uint32_t width,
        uint32_t height,
        Format format)
    {
        ImageDescriptor descriptor;
        descriptor.m_bindFlags = bindFlags;
        descriptor.m_size.m_width = width;
        descriptor.m_size.m_height = height;
        descriptor.m_format = format;
        return descriptor;
    }

    ImageDescriptor ImageDescriptor::Create2DArray(
        ImageBindFlags bindFlags,
        uint32_t width,
        uint32_t height,
        uint16_t arraySize,
        Format format)
    {
        ImageDescriptor descriptor;
        descriptor.m_bindFlags = bindFlags;
        descriptor.m_size.m_width = width;
        descriptor.m_size.m_height = height;
        descriptor.m_arraySize = arraySize;
        descriptor.m_format = format;
        return descriptor;
    }

    ImageDescriptor ImageDescriptor::CreateCubemap(
        ImageBindFlags bindFlags,
        uint32_t width,
        Format format)
    {
        ImageDescriptor descriptor;
        descriptor.m_bindFlags = bindFlags;
        descriptor.m_size.m_width = width;
        descriptor.m_size.m_height = width;
        descriptor.m_arraySize = NumCubeMapSlices;
        descriptor.m_format = format;
        descriptor.m_isCubemap = true;
        return descriptor;
    }

    ImageDescriptor ImageDescriptor::CreateCubemapArray(
        ImageBindFlags bindFlags,
        uint32_t width,
        uint16_t arraySize,
        Format format)
    {
        ImageDescriptor descriptor;
        descriptor.m_bindFlags = bindFlags;
        descriptor.m_size.m_width = width;
        descriptor.m_size.m_height = width;
        descriptor.m_arraySize = NumCubeMapSlices * arraySize;
        descriptor.m_format = format;
        descriptor.m_isCubemap = true;
        return descriptor;
    }

    ImageDescriptor ImageDescriptor::Create3D(
        ImageBindFlags bindFlags,
        uint32_t width,
        uint32_t height,
        uint32_t depth,
        Format format)
    {
        ImageDescriptor descriptor;
        descriptor.m_bindFlags = bindFlags;
        descriptor.m_dimension = ImageDimension::Image3D;
        descriptor.m_size.m_width = width;
        descriptor.m_size.m_height = height;
        descriptor.m_size.m_depth = depth;
        descriptor.m_format = format;
        return descriptor;
    }
}
