/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */
#pragma once

#include <Atom/RPI.Public/Image/AttachmentImage.h>
#include <Atom/RPI.Public/Pass/ComputePass.h>
#include <Atom/RPI.Public/Pass/FullscreenTrianglePass.h>

namespace AZ::Render
{
    //! Calculates one of the lookup images of the atmosphere. Images that do not depend on the direction of the camera are kept until
    //! something changes.
    class SkyAtmosphereLutPass : public RPI::ComputePass
    {
        AZ_RPI_PASS(SkyAtmosphereLutPass);

    public:
        AZ_RTTI(AZ::Render::SkyAtmosphereLutPass, "{94E5B1C7-0D2A-4F68-B3A9-C6D7E8F01A2B}", RPI::ComputePass);
        AZ_CLASS_ALLOCATOR(SkyAtmosphereLutPass, SystemAllocator);
        ~SkyAtmosphereLutPass() override = default;

        static RPI::Ptr<SkyAtmosphereLutPass> Create(const RPI::PassDescriptor& descriptor);

        bool IsEnabled() const override;

    protected:
        explicit SkyAtmosphereLutPass(const RPI::PassDescriptor& descriptor);

        void BuildInternal() override;
        void CompileResources(const RHI::FrameGraphCompileContext& context) override;
        void BuildCommandListInternal(const RHI::FrameGraphExecuteContext& context) override;

        //! Of the camera, for an image that depends on it.
        virtual float GetCameraHeight() const { return 0.0f; }

    private:
        RHI::ShaderInputNameIndex m_constantsIndex = "m_constants";
        bool m_keepsImage = false;
        bool m_isOutdated = true;
        uint32_t m_version = 0; // of the settings in the image, 0 for none
        float m_cameraHeight = 0.0f;
    };

    //! Calculates the light of the sky, in the image of the feature processor.
    class SkyAtmosphereViewPass final : public SkyAtmosphereLutPass
    {
        AZ_RPI_PASS(SkyAtmosphereViewPass);

    public:
        AZ_RTTI(AZ::Render::SkyAtmosphereViewPass, "{2F8D6C40-A5B1-4E97-8C03-7B9E1D5F2A64}", SkyAtmosphereLutPass);
        AZ_CLASS_ALLOCATOR(SkyAtmosphereViewPass, SystemAllocator);
        ~SkyAtmosphereViewPass() override = default;

        static RPI::Ptr<SkyAtmosphereViewPass> Create(const RPI::PassDescriptor& descriptor);

        bool IsEnabled() const override;

    private:
        explicit SkyAtmosphereViewPass(const RPI::PassDescriptor& descriptor);

        void ResetInternal() override;
        void UpdateConnectedBindings() override;
        float GetCameraHeight() const override;

        Data::Instance<RPI::AttachmentImage> m_image; // that is attached
    };

    //! Draws the haze over the image.
    class SkyAtmosphereApplyPass final : public RPI::FullscreenTrianglePass
    {
        AZ_RPI_PASS(SkyAtmosphereApplyPass);

    public:
        AZ_RTTI(AZ::Render::SkyAtmosphereApplyPass, "{E03A9F17-6B4C-4D82-91F5-3C8A7D2E0B59}", RPI::FullscreenTrianglePass);
        AZ_CLASS_ALLOCATOR(SkyAtmosphereApplyPass, SystemAllocator);
        ~SkyAtmosphereApplyPass() override = default;

        static RPI::Ptr<SkyAtmosphereApplyPass> Create(const RPI::PassDescriptor& descriptor);

        bool IsEnabled() const override;

    private:
        explicit SkyAtmosphereApplyPass(const RPI::PassDescriptor& descriptor);

        void CompileResources(const RHI::FrameGraphCompileContext& context) override;

        RHI::ShaderInputNameIndex m_constantsIndex = "m_constants";
    };
} // namespace AZ::Render
