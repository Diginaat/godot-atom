/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */
#pragma once

#include <Atom/RHI/DispatchItem.h>
#include <Atom/RPI.Public/Pass/ComputePass.h>
#include <AzCore/Math/Vector3.h>

namespace AZ::Render
{
    //! Finds the small shadows of the sun that shadow maps miss, from the depth on the screen, and adds them to the
    //! blurred result of the FullscreenShadowPass.
    class ContactShadowPass final : public RPI::ComputePass
    {
        AZ_RPI_PASS(ContactShadowPass);

    public:
        AZ_RTTI(AZ::Render::ContactShadowPass, "{3B9F0C52-7E14-4D6A-9A83-C1D5E2704F8B}", RPI::ComputePass);
        AZ_CLASS_ALLOCATOR(ContactShadowPass, SystemAllocator);
        ~ContactShadowPass() override = default;

        static RPI::Ptr<ContactShadowPass> Create(const RPI::PassDescriptor& descriptor);

        //! SAMPLE_COUNT of ContactShadow.azsl
        static constexpr float MaxLength = 60.0f;

        //! @param lightDirection in which the light travels
        //! @param length of the shadows, in pixels
        //! @param thickness of what casts a shadow, relative to its distance from the camera
        void SetLight(const Vector3& lightDirection, float length, float thickness);

        bool IsEnabled() const override;

    private:
        explicit ContactShadowPass(const RPI::PassDescriptor& descriptor);

        void CompileResources(const RHI::FrameGraphCompileContext& context) override;
        void BuildCommandListInternal(const RHI::FrameGraphExecuteContext& context) override;

        static constexpr int GroupSize = 64; // of ContactShadow.azsl
        static constexpr size_t MaxDispatchCount = 8;

        struct Dispatch
        {
            RHI::DispatchItem m_item{ RHI::MultiDevice::AllDevices };
            int32_t m_groupCountX = 0;
            int32_t m_groupCountY = 0;
            int32_t m_offset[2] = {}; // in groups at first, then the root constants in pixels
        };
        // Matches Constants of ContactShadow.azsl
        struct Constants
        {
            float m_lightPosition[2];
            float m_lightSide;
            float m_thickness;
            float m_length;
            float m_skyDepth;
            float m_pad[2];
        };

        void BuildDispatches(int width, int height, int lightX, int lightY);

        Vector3 m_lightDirection = -Vector3::CreateAxisZ();
        float m_length = MaxLength;
        float m_thickness = 0.01f;

        AZStd::array<Dispatch, MaxDispatchCount> m_dispatches;
        size_t m_dispatchCount = 0;
        RHI::ShaderInputNameIndex m_constantsIndex = "m_constants";
    };
} // namespace AZ::Render
