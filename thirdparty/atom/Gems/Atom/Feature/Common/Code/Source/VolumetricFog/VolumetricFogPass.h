/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */
#pragma once

#include <Atom/RPI.Public/Pass/ComputePass.h>
#include <Atom/RPI.Public/Pass/FullscreenTrianglePass.h>

namespace AZ::Render
{
    class VolumetricFogFeatureProcessor;

    //! A step of the volumetric fog. Its own images get the size of the grid.
    class VolumetricFogPass : public RPI::ComputePass
    {
    public:
        AZ_RTTI(AZ::Render::VolumetricFogPass, "{C2A6E1B0-3F7D-4B55-A0E9-6D1C8B7F2E94}", RPI::ComputePass);
        AZ_CLASS_ALLOCATOR(VolumetricFogPass, SystemAllocator);
        ~VolumetricFogPass() override = default;

        bool IsEnabled() const override;

    protected:
        explicit VolumetricFogPass(const RPI::PassDescriptor& descriptor);

        void BuildInternal() override;
        void UpdateConnectedBindings() override;
        void CompileResources(const RHI::FrameGraphCompileContext& context) override;

        virtual void UpdateImages();
        //! The threads that the shader needs for this grid
        virtual RHI::Size GetThreadCount(const RHI::Size& gridSize) const { return gridSize; }

        const VolumetricFogFeatureProcessor* GetFog() const;
        RHI::Size GetGridSize() const;
    };

    //! Calculates the light and density of every cell, and keeps them for the next frame.
    class VolumetricFogDensityPass final : public VolumetricFogPass
    {
        AZ_RPI_PASS(VolumetricFogDensityPass);

    public:
        AZ_RTTI(AZ::Render::VolumetricFogDensityPass, "{7E94D0C5-1B62-4D0E-8F3A-B5C7A9E60D12}", VolumetricFogPass);
        AZ_CLASS_ALLOCATOR(VolumetricFogDensityPass, SystemAllocator);
        ~VolumetricFogDensityPass() override = default;

        static RPI::Ptr<VolumetricFogDensityPass> Create(const RPI::PassDescriptor& descriptor);

    private:
        explicit VolumetricFogDensityPass(const RPI::PassDescriptor& descriptor);

        void ResetInternal() override;
        void UpdateImages() override;
        void CompileResources(const RHI::FrameGraphCompileContext& context) override;
        void FrameEndInternal() override;

        uint32_t m_outputImage = 0; // which of the two images is written in this frame
        bool m_hasHistory = false;  // whether the other one was written in the last frame
        RHI::ShaderInputNameIndex m_hasHistoryIndex = "m_hasHistory";
    };

    class VolumetricFogFilterPass final : public VolumetricFogPass
    {
        AZ_RPI_PASS(VolumetricFogFilterPass);

    public:
        AZ_RTTI(AZ::Render::VolumetricFogFilterPass, "{A81F5C3E-94B7-4A26-B6D8-0F2E7C1D5B43}", VolumetricFogPass);
        AZ_CLASS_ALLOCATOR(VolumetricFogFilterPass, SystemAllocator);
        ~VolumetricFogFilterPass() override = default;

        static RPI::Ptr<VolumetricFogFilterPass> Create(const RPI::PassDescriptor& descriptor);

        bool IsEnabled() const override;

    private:
        explicit VolumetricFogFilterPass(const RPI::PassDescriptor& descriptor);
    };

    class VolumetricFogIntegratePass final : public VolumetricFogPass
    {
        AZ_RPI_PASS(VolumetricFogIntegratePass);

    public:
        AZ_RTTI(AZ::Render::VolumetricFogIntegratePass, "{3D6B8E71-C0A4-4F9D-95E2-7A1B4C8D0F65}", VolumetricFogPass);
        AZ_CLASS_ALLOCATOR(VolumetricFogIntegratePass, SystemAllocator);
        ~VolumetricFogIntegratePass() override = default;

        static RPI::Ptr<VolumetricFogIntegratePass> Create(const RPI::PassDescriptor& descriptor);

    private:
        explicit VolumetricFogIntegratePass(const RPI::PassDescriptor& descriptor);

        // Every thread goes through a column of cells.
        RHI::Size GetThreadCount(const RHI::Size& gridSize) const override { return RHI::Size(gridSize.m_width, gridSize.m_height, 1); }
    };

    //! Draws the fog over the image.
    class VolumetricFogApplyPass final : public RPI::FullscreenTrianglePass
    {
        AZ_RPI_PASS(VolumetricFogApplyPass);

    public:
        AZ_RTTI(AZ::Render::VolumetricFogApplyPass, "{F4C07B29-5E18-4D3A-A7C6-1E9D2B8F6034}", RPI::FullscreenTrianglePass);
        AZ_CLASS_ALLOCATOR(VolumetricFogApplyPass, SystemAllocator);
        ~VolumetricFogApplyPass() override = default;

        static RPI::Ptr<VolumetricFogApplyPass> Create(const RPI::PassDescriptor& descriptor);

        bool IsEnabled() const override;

    private:
        explicit VolumetricFogApplyPass(const RPI::PassDescriptor& descriptor);
    };
} // namespace AZ::Render
