/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */

#include <VolumetricFog/VolumetricFogPass.h>

#include <Atom/RPI.Public/Scene.h>
#include <Atom/RPI.Public/Shader/ShaderResourceGroup.h>
#include <Atom/RPI.Public/View.h>
#include <VolumetricFog/VolumetricFogFeatureProcessor.h>

namespace AZ::Render
{
    static const VolumetricFogFeatureProcessor* FindVolumetricFog(const RPI::Scene* scene)
    {
        return scene ? scene->GetFeatureProcessor<VolumetricFogFeatureProcessor>() : nullptr;
    }

    // --- VolumetricFogPass ---

    VolumetricFogPass::VolumetricFogPass(const RPI::PassDescriptor& descriptor)
        : RPI::ComputePass(descriptor)
    {
    }

    const VolumetricFogFeatureProcessor* VolumetricFogPass::GetFog() const
    {
        return FindVolumetricFog(GetScene());
    }

    bool VolumetricFogPass::IsEnabled() const
    {
        const VolumetricFogFeatureProcessor* fog = GetFog();
        return ComputePass::IsEnabled() && fog && fog->GetSettings().m_enabled;
    }

    RHI::Size VolumetricFogPass::GetGridSize() const
    {
        const VolumetricFogFeatureProcessor* fog = GetFog();
        const RPI::ViewPtr view = GetView();
        return fog && view ? fog->GetGridSize(*view) : RHI::Size(1, 1, 1);
    }

    void VolumetricFogPass::UpdateImages()
    {
        const RHI::Size gridSize = GetGridSize();
        for (const RPI::Ptr<RPI::PassAttachment>& attachment : m_ownedAttachments)
        {
            RHI::ImageDescriptor& image = attachment->m_descriptor.m_image;
            image.m_dimension = RHI::ImageDimension::Image3D;
            image.m_format = RHI::Format::R16G16B16A16_FLOAT;
            image.m_size = gridSize;
        }
    }

    void VolumetricFogPass::BuildInternal()
    {
        UpdateImages();
        ComputePass::BuildInternal();
    }

    void VolumetricFogPass::UpdateConnectedBindings()
    {
        // This is called every frame, before the images are created.
        if (IsEnabled())
        {
            UpdateImages();
        }
        ComputePass::UpdateConnectedBindings();
    }

    void VolumetricFogPass::CompileResources(const RHI::FrameGraphCompileContext& context)
    {
        const RHI::Size threads = GetThreadCount(GetGridSize());
        SetTargetThreadCounts(threads.m_width, threads.m_height, threads.m_depth);
        ComputePass::CompileResources(context);
    }

    // --- VolumetricFogDensityPass ---

    RPI::Ptr<VolumetricFogDensityPass> VolumetricFogDensityPass::Create(const RPI::PassDescriptor& descriptor)
    {
        return aznew VolumetricFogDensityPass(descriptor);
    }

    VolumetricFogDensityPass::VolumetricFogDensityPass(const RPI::PassDescriptor& descriptor)
        : VolumetricFogPass(descriptor)
    {
    }

    void VolumetricFogDensityPass::ResetInternal()
    {
        m_hasHistory = false; // The next build makes new images.
        VolumetricFogPass::ResetInternal();
    }

    void VolumetricFogDensityPass::UpdateImages()
    {
        VolumetricFogPass::UpdateImages();
        RPI::PassAttachmentBinding* history = FindAttachmentBinding(Name("History"));
        RPI::PassAttachmentBinding* output = FindAttachmentBinding(Name("Output"));
        if (m_ownedAttachments.size() != 2 || !history || !output)
        {
            AZ_Error("VolumetricFogDensityPass", false, "%s needs two images, and the slots History and Output", GetPathName().GetCStr());
            SetEnabled(false);
            return;
        }
        for (RPI::Ptr<RPI::PassAttachment>& attachment : m_ownedAttachments)
        {
            const auto lastImage = attachment->m_importedResource;
            if (!UpdateImportedAttachmentImage(attachment, RHI::ImageBindFlags::ShaderReadWrite))
            {
                SetEnabled(false);
                return;
            }
            m_hasHistory = m_hasHistory && attachment->m_importedResource == lastImage;
        }
        output->SetAttachment(m_ownedAttachments[m_outputImage]);
        history->SetAttachment(m_ownedAttachments[1 - m_outputImage]);
    }

    void VolumetricFogDensityPass::CompileResources(const RHI::FrameGraphCompileContext& context)
    {
        m_shaderResourceGroup->SetConstant(m_hasHistoryIndex, m_hasHistory ? 1u : 0u);
        VolumetricFogPass::CompileResources(context);
    }

    void VolumetricFogDensityPass::FrameEndInternal()
    {
        m_outputImage = 1 - m_outputImage;
        m_hasHistory = true;
        VolumetricFogPass::FrameEndInternal();
    }

    // --- VolumetricFogFilterPass ---

    RPI::Ptr<VolumetricFogFilterPass> VolumetricFogFilterPass::Create(const RPI::PassDescriptor& descriptor)
    {
        return aznew VolumetricFogFilterPass(descriptor);
    }

    VolumetricFogFilterPass::VolumetricFogFilterPass(const RPI::PassDescriptor& descriptor)
        : VolumetricFogPass(descriptor)
    {
    }

    bool VolumetricFogFilterPass::IsEnabled() const
    {
        return VolumetricFogPass::IsEnabled() && GetFog()->GetSettings().m_filterEnabled;
    }

    // --- VolumetricFogIntegratePass ---

    RPI::Ptr<VolumetricFogIntegratePass> VolumetricFogIntegratePass::Create(const RPI::PassDescriptor& descriptor)
    {
        return aznew VolumetricFogIntegratePass(descriptor);
    }

    VolumetricFogIntegratePass::VolumetricFogIntegratePass(const RPI::PassDescriptor& descriptor)
        : VolumetricFogPass(descriptor)
    {
    }

    // --- VolumetricFogApplyPass ---

    RPI::Ptr<VolumetricFogApplyPass> VolumetricFogApplyPass::Create(const RPI::PassDescriptor& descriptor)
    {
        return aznew VolumetricFogApplyPass(descriptor);
    }

    VolumetricFogApplyPass::VolumetricFogApplyPass(const RPI::PassDescriptor& descriptor)
        : RPI::FullscreenTrianglePass(descriptor)
    {
    }

    bool VolumetricFogApplyPass::IsEnabled() const
    {
        const VolumetricFogFeatureProcessor* fog = FindVolumetricFog(GetScene());
        return FullscreenTrianglePass::IsEnabled() && fog && fog->GetSettings().m_enabled;
    }
} // namespace AZ::Render
