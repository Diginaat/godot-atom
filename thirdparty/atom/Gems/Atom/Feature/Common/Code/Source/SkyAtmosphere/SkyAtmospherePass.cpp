/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */

#include <SkyAtmosphere/SkyAtmospherePass.h>

#include <Atom/RPI.Public/RenderPipeline.h>
#include <Atom/RPI.Public/Scene.h>
#include <Atom/RPI.Public/Shader/ShaderResourceGroup.h>
#include <Atom/RPI.Public/View.h>
#include <SkyAtmosphere/SkyAtmosphereFeatureProcessor.h>

namespace AZ::Render
{
    static const SkyAtmosphereFeatureProcessor* FindSkyAtmosphere(const RPI::Scene* scene)
    {
        const auto* atmosphere = scene ? scene->GetFeatureProcessor<SkyAtmosphereFeatureProcessor>() : nullptr;
        return atmosphere && atmosphere->GetSettings().m_enabled ? atmosphere : nullptr;
    }

    // --- SkyAtmosphereLutPass ---

    RPI::Ptr<SkyAtmosphereLutPass> SkyAtmosphereLutPass::Create(const RPI::PassDescriptor& descriptor)
    {
        return aznew SkyAtmosphereLutPass(descriptor);
    }

    SkyAtmosphereLutPass::SkyAtmosphereLutPass(const RPI::PassDescriptor& descriptor)
        : RPI::ComputePass(descriptor)
    {
    }

    bool SkyAtmosphereLutPass::IsEnabled() const
    {
        return ComputePass::IsEnabled() && FindSkyAtmosphere(GetScene());
    }

    void SkyAtmosphereLutPass::BuildInternal()
    {
        m_keepsImage = true;
        m_version = 0;
        for (RPI::Ptr<RPI::PassAttachment>& attachment : m_ownedAttachments)
        {
            // The template cannot set this.
            RHI::ImageDescriptor& image = attachment->m_descriptor.m_image;
            image.m_dimension = image.m_size.m_depth > 1 ? RHI::ImageDimension::Image3D : RHI::ImageDimension::Image2D;
            if (attachment->m_lifetime == RHI::AttachmentLifetimeType::Transient)
            {
                m_keepsImage = false;
            }
            else
            {
                UpdateImportedAttachmentImage(attachment, RHI::ImageBindFlags::ShaderReadWrite);
            }
        }
        ComputePass::BuildInternal();
    }

    void SkyAtmosphereLutPass::CompileResources(const RHI::FrameGraphCompileContext& context)
    {
        if (const SkyAtmosphereFeatureProcessor* atmosphere = FindSkyAtmosphere(GetScene()))
        {
            m_shaderResourceGroup->SetConstant(m_constantsIndex, atmosphere->GetConstants());
            const float cameraHeight = GetCameraHeight();
            // Half a meter is not visible in the sky.
            m_isOutdated = !m_keepsImage || m_version != atmosphere->GetVersion() || AZStd::abs(cameraHeight - m_cameraHeight) > 0.5f;
            if (m_isOutdated)
            {
                m_version = atmosphere->GetVersion();
                m_cameraHeight = cameraHeight;
            }
        }
        ComputePass::CompileResources(context);
    }

    void SkyAtmosphereLutPass::BuildCommandListInternal(const RHI::FrameGraphExecuteContext& context)
    {
        if (m_isOutdated)
        {
            ComputePass::BuildCommandListInternal(context);
        }
    }

    // --- SkyAtmosphereViewPass ---

    RPI::Ptr<SkyAtmosphereViewPass> SkyAtmosphereViewPass::Create(const RPI::PassDescriptor& descriptor)
    {
        return aznew SkyAtmosphereViewPass(descriptor);
    }

    SkyAtmosphereViewPass::SkyAtmosphereViewPass(const RPI::PassDescriptor& descriptor)
        : SkyAtmosphereLutPass(descriptor)
    {
    }

    bool SkyAtmosphereViewPass::IsEnabled() const
    {
        const SkyAtmosphereFeatureProcessor* atmosphere = FindSkyAtmosphere(GetScene());
        return SkyAtmosphereLutPass::IsEnabled() && atmosphere && atmosphere->GetSkyViewImage();
    }

    void SkyAtmosphereViewPass::ResetInternal()
    {
        m_image = {}; // The next build removes the attachment.
        SkyAtmosphereLutPass::ResetInternal();
    }

    void SkyAtmosphereViewPass::UpdateConnectedBindings()
    {
        // This is called every frame, before the images are imported.
        if (IsEnabled())
        {
            const Data::Instance<RPI::AttachmentImage>& image = FindSkyAtmosphere(GetScene())->GetSkyViewImage();
            if (!m_image)
            {
                AttachImageToSlot(Name("Output"), image);
                m_image = image;
            }
            else if (m_image != image)
            {
                QueueForBuildAndInitialization(); // A slot cannot get another image.
            }
        }
        SkyAtmosphereLutPass::UpdateConnectedBindings();
    }

    float SkyAtmosphereViewPass::GetCameraHeight() const
    {
        const RPI::ViewPtr view = GetRenderPipeline() ? GetRenderPipeline()->GetDefaultView() : nullptr;
        return view ? view->GetCameraTransform().GetTranslation().GetZ() : 0.0f;
    }

    // --- SkyAtmosphereApplyPass ---

    RPI::Ptr<SkyAtmosphereApplyPass> SkyAtmosphereApplyPass::Create(const RPI::PassDescriptor& descriptor)
    {
        return aznew SkyAtmosphereApplyPass(descriptor);
    }

    SkyAtmosphereApplyPass::SkyAtmosphereApplyPass(const RPI::PassDescriptor& descriptor)
        : RPI::FullscreenTrianglePass(descriptor)
    {
    }

    bool SkyAtmosphereApplyPass::IsEnabled() const
    {
        const SkyAtmosphereFeatureProcessor* atmosphere = FindSkyAtmosphere(GetScene());
        return FullscreenTrianglePass::IsEnabled() && atmosphere && atmosphere->GetSettings().m_aerialStrength > 0.0f;
    }

    void SkyAtmosphereApplyPass::CompileResources(const RHI::FrameGraphCompileContext& context)
    {
        if (const SkyAtmosphereFeatureProcessor* atmosphere = FindSkyAtmosphere(GetScene()))
        {
            m_shaderResourceGroup->SetConstant(m_constantsIndex, atmosphere->GetConstants());
        }
        FullscreenTrianglePass::CompileResources(context);
    }
} // namespace AZ::Render
