/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */

#include <VolumetricFog/VolumetricFogFeatureProcessor.h>

#include <Atom/RPI.Public/ColorManagement/TransformColor.h>
#include <Atom/RPI.Public/RPISystemInterface.h>
#include <Atom/RPI.Public/Scene.h>
#include <Atom/RPI.Public/Shader/ShaderResourceGroup.h>
#include <Atom/RPI.Public/View.h>
#include <AzCore/Serialization/SerializeContext.h>
#include <PostProcess/PostProcessFeatureProcessor.h>
#include <ScreenSpace/DeferredFogSettings.h>

namespace AZ::Render
{
    namespace
    {
        // Matches VolumetricFogData of VolumetricFog/ViewSrg.azsli
        struct VolumetricFogConstants
        {
            float m_toPreviousView[12] = {};
            float m_halfSizeNear[2] = {};
            float m_halfSizeFar[2] = {};
            uint32_t m_gridSize[3] = {};
            uint32_t m_enabled = 0;
            float m_length = 1.0f;
            float m_detailSpread = 1.0f;
            float m_temporalBlend = 0.0f;
            uint32_t m_frame = 0;
            float m_scattering[3] = {};
            float m_density = 0.0f;
            float m_emission[3] = {};
            float m_anisotropy = 0.0f;
            float m_ambientColor[3] = {};
            float m_skyContribution = 0.0f;
            float m_ambientInject = 0.0f;
            float m_skyAffect = 0.0f;
            float m_padding[2] = {};
        };
        static_assert(sizeof(VolumetricFogConstants) == 160);
        static_assert(sizeof(VolumetricFogVolume) == 128, "has to match FogVolume of VolumetricFog/ViewSrg.azsli");

        // Matches DeferredFogData of VolumetricFog/ViewSrg.azsli
        struct DeferredFogConstants
        {
            float m_color[3] = {};
            uint32_t m_mode = 0; // 0 = off
            float m_startDistance = 0.0f;
            float m_endDistance = 0.0f;
            float m_density = 0.0f;
            float m_depthCurve = 1.0f;
            float m_height = 0.0f;
            float m_heightDensity = 0.0f;
            float m_sunScatter = 0.0f;
            float m_aerialPerspective = 0.0f;
        };
        static_assert(sizeof(DeferredFogConstants) == 48);

        constexpr uint32_t MaxGridSize = 512;
        constexpr uint32_t FramesToKeepHistory = 64;

        void StoreAcesCg(const Vector3& linearSrgb, float (&result)[3])
        {
            const Color color =
                RPI::TransformColor(Color::CreateFromVector3(linearSrgb), RPI::ColorSpaceId::LinearSRGB, RPI::ColorSpaceId::ACEScg);
            color.GetAsVector3().StoreToFloat3(result);
        }
    } // namespace

    void VolumetricFogFeatureProcessor::Reflect(ReflectContext* context)
    {
        if (auto* serializeContext = azrtti_cast<SerializeContext*>(context))
        {
            serializeContext->Class<VolumetricFogFeatureProcessor, FeatureProcessor>()->Version(0);
        }
    }

    void VolumetricFogFeatureProcessor::Activate()
    {
        GpuBufferHandler::Descriptor descriptor;
        descriptor.m_bufferName = "FogVolumeBuffer";
        descriptor.m_bufferSrgName = "m_fogVolumes";
        descriptor.m_elementCountSrgName = "m_fogVolumeCount";
        descriptor.m_elementSize = sizeof(VolumetricFogVolume);
        descriptor.m_srgLayout = RPI::RPISystemInterface::Get()->GetViewSrgLayout().get();
        m_volumeBuffer = GpuBufferHandler(descriptor);
    }

    void VolumetricFogFeatureProcessor::Deactivate()
    {
        m_volumeBuffer.Release();
        m_history.clear();
        m_settings = {};
    }

    void VolumetricFogFeatureProcessor::SetSettings(const VolumetricFogSettings& settings)
    {
        m_settings = settings;
        m_settings.m_gridSize = AZStd::clamp(settings.m_gridSize, 1u, MaxGridSize);
        m_settings.m_gridDepth = AZStd::clamp(settings.m_gridDepth, 1u, MaxGridSize);
        m_settings.m_length = AZStd::max(settings.m_length, 0.01f);
        m_settings.m_detailSpread = AZStd::max(settings.m_detailSpread, 0.01f);
        m_settings.m_temporalBlend = AZStd::clamp(settings.m_temporalBlend, 0.0f, 0.999f);
        m_settings.m_anisotropy = AZStd::clamp(settings.m_anisotropy, -0.999f, 0.999f);
    }

    void VolumetricFogFeatureProcessor::SetVolumes(const AZStd::vector<VolumetricFogVolume>& volumes)
    {
        AZStd::vector<VolumetricFogVolume> converted = volumes;
        for (VolumetricFogVolume& volume : converted)
        {
            StoreAcesCg(Vector3::CreateFromFloat3(volume.m_albedo), volume.m_albedo);
            StoreAcesCg(Vector3::CreateFromFloat3(volume.m_emission), volume.m_emission);
        }
        [[maybe_unused]] const bool isUpdated = m_volumeBuffer.UpdateBuffer(converted);
        AZ_Error("VolumetricFog", isUpdated, "Failed to update the buffer of fog volumes");
    }

    RHI::Size VolumetricFogFeatureProcessor::GetGridSize(const RPI::View& view) const
    {
        const Matrix4x4& viewToClip = view.GetViewToClipMatrix();
        const float xScale = AZStd::max(Abs(viewToClip.GetElement(0, 0)), 1.0e-6f);
        const float aspect = AZStd::max(Abs(viewToClip.GetElement(1, 1)) / xScale, 1.0e-6f);
        // Every aspect gets about the same number of cells.
        const float ratio = 2.0f * aspect / (aspect + 1.0f);
        const auto toCells = [](float count)
        {
            return static_cast<uint32_t>(AZStd::clamp(count, 1.0f, static_cast<float>(MaxGridSize)));
        };
        const float size = static_cast<float>(m_settings.m_gridSize);
        return RHI::Size(toCells(size * ratio), toCells(size / ratio), m_settings.m_gridDepth);
    }

    void VolumetricFogFeatureProcessor::SetFogConstants(RPI::View& view)
    {
        VolumetricFogConstants constants;
        if (m_settings.m_enabled)
        {
            const RHI::Size gridSize = GetGridSize(view);
            constants.m_enabled = 1;
            constants.m_gridSize[0] = gridSize.m_width;
            constants.m_gridSize[1] = gridSize.m_height;
            constants.m_gridSize[2] = gridSize.m_depth;
            constants.m_length = m_settings.m_length;
            constants.m_detailSpread = m_settings.m_detailSpread;
            constants.m_frame = m_frame;

            const Matrix4x4& viewToClip = view.GetViewToClipMatrix();
            const bool isPerspective = viewToClip.GetElement(3, 3) == 0.0f;
            for (int axis = 0; axis < 2; ++axis)
            {
                const float halfSize = 1.0f / AZStd::max(Abs(viewToClip.GetElement(axis, axis)), 1.0e-6f);
                constants.m_halfSizeNear[axis] = isPerspective ? 0.0f : halfSize;
                constants.m_halfSizeFar[axis] = isPerspective ? halfSize * m_settings.m_length : halfSize;
            }

            const auto [history, isNew] = m_history.try_emplace(&view);
            if (!isNew)
            {
                constants.m_temporalBlend = m_settings.m_temporalBlend;
            }
            const Matrix4x4 toPreviousView =
                (isNew ? view.GetWorldToViewMatrix() : history->second.m_worldToView) * view.GetViewToWorldMatrix();
            for (int row = 0; row < 3; ++row)
            {
                toPreviousView.GetRow(row).StoreToFloat4(&constants.m_toPreviousView[row * 4]);
            }
            history->second.m_worldToView = view.GetWorldToViewMatrix();
            history->second.m_lastFrame = m_frame;

            StoreAcesCg(m_settings.m_albedo, constants.m_scattering);
            constants.m_density = m_settings.m_density;
            StoreAcesCg(m_settings.m_emission, constants.m_emission);
            constants.m_anisotropy = m_settings.m_anisotropy;
            StoreAcesCg(m_settings.m_ambientColor, constants.m_ambientColor);
            constants.m_skyContribution = m_settings.m_skyContribution;
            constants.m_ambientInject = m_settings.m_ambientInject;
            constants.m_skyAffect = m_settings.m_skyAffect;
        }
        view.GetShaderResourceGroup()->SetConstant(m_fogIndex, constants);
    }

    void VolumetricFogFeatureProcessor::SetDeferredFogConstants(const RPI::ViewPtr& view)
    {
        DeferredFogConstants constants;
        auto* postProcess = GetParentScene()->GetFeatureProcessor<PostProcessFeatureProcessor>();
        PostProcessSettings* postProcessSettings = postProcess ? postProcess->GetLevelSettingsFromView(view) : nullptr;
        const DeferredFogSettings* fog = postProcessSettings ? postProcessSettings->GetDeferredFogSettings() : nullptr;
        // The other fog of DeferredFogPass is still only drawn over the finished image.
        if (fog && fog->GetEnabled() && fog->GetGodotFogShaderOption())
        {
            StoreAcesCg(fog->GetFogColor(), constants.m_color);
            constants.m_mode = fog->GetFogMode() == FogMode::Linear ? 1 : 2;
            constants.m_startDistance = fog->GetFogStartDistance();
            constants.m_endDistance = fog->GetFogEndDistance();
            constants.m_density = fog->GetFogDensity();
            constants.m_depthCurve = fog->GetGodotDepthCurve();
            constants.m_height = fog->GetGodotHeight();
            constants.m_heightDensity = fog->GetGodotHeightDensity();
            constants.m_sunScatter = fog->GetGodotSunScatter();
            constants.m_aerialPerspective = fog->GetGodotAerialPerspective();
        }
        view->GetShaderResourceGroup()->SetConstant(m_deferredFogIndex, constants);
    }

    void VolumetricFogFeatureProcessor::RemoveUnusedHistory()
    {
        AZStd::erase_if(m_history, [this](const auto& entry)
            {
                return m_frame - entry.second.m_lastFrame > FramesToKeepHistory;
            });
    }

    void VolumetricFogFeatureProcessor::Render(const RenderPacket& packet)
    {
        AZ_PROFILE_SCOPE(RPI, "VolumetricFogFeatureProcessor: Render");
        ++m_frame;
        for (const RPI::ViewPtr& view : packet.m_views)
        {
            m_volumeBuffer.UpdateSrg(view->GetShaderResourceGroup().get());
            if (RHI::CheckBitsAny(view->GetUsageFlags(), RPI::View::UsageCamera))
            {
                SetFogConstants(*view);
                SetDeferredFogConstants(view);
            }
        }
        RemoveUnusedHistory();
    }
} // namespace AZ::Render
