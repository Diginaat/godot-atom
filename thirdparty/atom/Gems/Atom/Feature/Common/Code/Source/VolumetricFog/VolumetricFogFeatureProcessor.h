/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */
#pragma once

#include <Atom/Feature/Utils/GpuBufferHandler.h>
#include <Atom/Feature/VolumetricFog/VolumetricFogFeatureProcessorInterface.h>
#include <Atom/RHI.Reflect/ShaderInputNameIndex.h>
#include <Atom/RHI.Reflect/Size.h>
#include <Atom/RPI.Public/Base.h>
#include <AzCore/Math/Matrix4x4.h>
#include <AzCore/std/containers/unordered_map.h>

namespace AZ::Render
{
    //! Gives every camera view the constants of the volumetric fog, and of the regular fog for transparent surfaces.
    class VolumetricFogFeatureProcessor final : public VolumetricFogFeatureProcessorInterface
    {
    public:
        AZ_CLASS_ALLOCATOR(VolumetricFogFeatureProcessor, SystemAllocator)
        AZ_RTTI(AZ::Render::VolumetricFogFeatureProcessor, "{5B0C9A34-7D1F-4E0B-8C55-92F1D3A6E870}", VolumetricFogFeatureProcessorInterface);

        static void Reflect(ReflectContext* context);

        void Activate() override;
        void Deactivate() override;
        void Render(const RenderPacket& packet) override;

        void SetSettings(const VolumetricFogSettings& settings) override;
        const VolumetricFogSettings& GetSettings() const override { return m_settings; }
        void SetVolumes(const AZStd::vector<VolumetricFogVolume>& volumes) override;

        //! The number of cells of the grid for a view.
        RHI::Size GetGridSize(const RPI::View& view) const;

    private:
        struct ViewHistory
        {
            Matrix4x4 m_worldToView = Matrix4x4::CreateIdentity(); // of the last frame
            uint32_t m_lastFrame = 0;
        };

        void SetFogConstants(RPI::View& view);
        void SetDeferredFogConstants(const RPI::ViewPtr& view);
        void RemoveUnusedHistory();

        VolumetricFogSettings m_settings;
        GpuBufferHandler m_volumeBuffer;
        AZStd::unordered_map<const RPI::View*, ViewHistory> m_history;
        uint32_t m_frame = 0;

        RHI::ShaderInputNameIndex m_fogIndex = "m_volumetricFog";
        RHI::ShaderInputNameIndex m_deferredFogIndex = "m_deferredFog";
    };
} // namespace AZ::Render
