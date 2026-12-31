/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */
#pragma once

#include <AzCore/std/parallel/atomic.h>
#include <AzCore/Memory/SystemAllocator.h>
#include <Atom/RHI/DeviceImagePool.h>
#include <AzCore/std/containers/array.h>
#include <RHI/Memory.h>

namespace D3D12MA
{
    class Allocation;
}

namespace AZ
{
    namespace DX12
    {
        class Device;
        class ImagePoolResolver;

        class ImagePool final
            : public RHI::DeviceImagePool
        {
            using Base = RHI::DeviceImagePool;
        public:
            AZ_CLASS_ALLOCATOR(ImagePool, AZ::SystemAllocator);
            AZ_RTTI(ImagePool, "{084A02C0-DBCB-4285-B79E-842B49292B5E}", RHI::DeviceImagePool);

            static RHI::Ptr<ImagePool> Create();

            Device& GetDevice() const;

            //! An image that the host of this renderer made on the same device.
            struct HostImage
            {
                ID3D12Resource* m_resource = nullptr;
                D3D12MA::Allocation* m_allocation = nullptr; //!< Owns the memory. The new image holds a reference to it.
                AZStd::array<uint32_t, 4> m_channels = { { 0, 1, 2, 3 } }; //!< D3D12_SHADER_COMPONENT_MAPPING
            };

            //! The images that this thread initializes until this is set to null again use the memory of the host instead of new memory.
            //! The host has to keep them readable for shaders, so they cannot be attachments.
            static void SetHostImage(const HostImage* hostImage);

        private:
            ImagePool() = default;

            ImagePoolResolver* GetResolver();

            //////////////////////////////////////////////////////////////////////////
            // RHI::DeviceImagePool
            RHI::ResultCode InitInternal(RHI::Device&, const RHI::ImagePoolDescriptor&) override;
            RHI::ResultCode InitImageInternal(const RHI::DeviceImageInitRequest& request) override;
            RHI::ResultCode UpdateImageContentsInternal(const RHI::DeviceImageUpdateRequest& request) override;
            void ShutdownResourceInternal(RHI::DeviceResource& resourceBase) override;
            //////////////////////////////////////////////////////////////////////////
        };
    }
}
