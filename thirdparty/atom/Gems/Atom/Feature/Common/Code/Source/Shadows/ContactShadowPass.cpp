/*
 * Copyright 2023 Sony Interactive Entertainment.
 * Copyright (c) Contributors to the Open 3D Engine Project.
 *
 * Licensed under the Apache License, Version 2.0 (the "License"); you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at http://www.apache.org/licenses/LICENSE-2.0
 * Unless required by applicable law or agreed to in writing, software distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the License for the specific language governing
 * permissions and limitations under the License.
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Changed from bend_sss_cpu.h of Bend Studio (https://www.bendstudio.com/blog/inside-bend-screen-space-shadows/):
 * only for directional lights and the full screen, as a pass of Atom.
 */

#include <Shadows/ContactShadowPass.h>

#include <Atom/RHI/CommandList.h>
#include <Atom/RPI.Public/Shader/ShaderResourceGroup.h>
#include <Atom/RPI.Public/View.h>

namespace AZ::Render
{
    RPI::Ptr<ContactShadowPass> ContactShadowPass::Create(const RPI::PassDescriptor& descriptor)
    {
        return aznew ContactShadowPass(descriptor);
    }

    ContactShadowPass::ContactShadowPass(const RPI::PassDescriptor& descriptor)
        : RPI::ComputePass(descriptor)
    {
    }

    void ContactShadowPass::SetLight(const Vector3& lightDirection, float length, float thickness)
    {
        m_lightDirection = lightDirection;
        m_length = AZStd::clamp(length, 1.0f, MaxLength);
        m_thickness = AZStd::clamp(thickness, 0.0001f, 0.2f);
    }

    bool ContactShadowPass::IsEnabled() const
    {
        if (!ComputePass::IsEnabled())
        {
            return false;
        }
        // The shader needs a perspective: then the last row of the matrix is not (0, 0, 0, 1).
        const RPI::ViewPtr view = GetView();
        return view && view->GetViewToClipMatrix().GetElement(3, 3) == 0.0f;
    }

    // Divides the screen into rings of groups around the light. Each group is a line of GroupSize pixels towards the light.
    void ContactShadowPass::BuildDispatches(int width, int height, int lightX, int lightY)
    {
        m_dispatchCount = 0;
        const int bounds[4] = { -lightX, lightY - height, width - lightX, lightY }; // of the screen, seen from the light, with y up

        // A rectangle with a corner at the light in each direction. One that is not square needs two dispatches.
        for (int quadrant = 0; quadrant < 4; ++quadrant)
        {
            const bool right = (quadrant & 1) != 0;
            const bool top = (quadrant & 2) != 0;
            const bool vertical = quadrant == 0 || quadrant == 3;
            const int minX = AZStd::max(0, right ? bounds[0] : -bounds[2]) / GroupSize;
            const int minY = AZStd::max(0, top ? bounds[1] : -bounds[3]) / GroupSize;
            const int maxX = AZStd::max(0, (right ? bounds[2] : -bounds[0]) + GroupSize * (vertical ? 1 : 2) - 1) / GroupSize;
            const int maxY = AZStd::max(0, (top ? bounds[3] : -bounds[1]) + GroupSize * (vertical ? 2 : 1) - 1) / GroupSize;
            if (maxX <= minX || maxY <= minY)
            {
                continue;
            }

            struct Part
            {
                int m_countX, m_countY, m_x, m_y;
            };
            Part first = { maxX - minX, maxY - minY, (right ? minX : -maxX) + (top ? 1 : 0), (top ? -maxY : minY) + (right ? 1 : 0) };
            Part second = {};

            // How far the diagonal through the light is from the corner of the screen.
            const int toDiagonal[4] = { bounds[0] - bounds[1], bounds[2] + bounds[1], -bounds[0] - bounds[3], bounds[3] - bounds[2] };
            const int split = (toDiagonal[quadrant] + GroupSize - 1) / GroupSize;
            if (split > 0)
            {
                second = first;
                if (vertical)
                {
                    second.m_countY = AZStd::min(first.m_countY, split);
                    first.m_countY -= second.m_countY;
                    (quadrant == 0 ? second : first).m_y += quadrant == 0 ? first.m_countY : second.m_countY;
                    second.m_x -= quadrant == 0 ? 1 : 0;
                    ++second.m_countX;
                }
                else
                {
                    second.m_countX = AZStd::min(first.m_countX, split);
                    first.m_countX -= second.m_countX;
                    (quadrant == 1 ? second : first).m_x += quadrant == 1 ? first.m_countX : second.m_countX;
                    second.m_y -= quadrant == 2 ? 1 : 0;
                    ++second.m_countY;
                }
            }
            for (const Part& part : { first, second })
            {
                if (part.m_countX > 0 && part.m_countY > 0)
                {
                    Dispatch& dispatch = m_dispatches[m_dispatchCount++];
                    dispatch.m_groupCountX = part.m_countX;
                    dispatch.m_groupCountY = part.m_countY;
                    dispatch.m_offset[0] = part.m_x * GroupSize;
                    dispatch.m_offset[1] = part.m_y * GroupSize;
                }
            }
        }
    }

    void ContactShadowPass::CompileResources(const RHI::FrameGraphCompileContext& context)
    {
        m_dispatchCount = 0;
        const RPI::ViewPtr view = GetView();
        const RPI::PassAttachment* output = GetOutputBinding(0).GetAttachment().get();
        if (view && output)
        {
            const RHI::Size size = output->m_descriptor.m_image.m_size;
            const Vector4 light = view->GetWorldToClipMatrix() * Vector4::CreateFromVector3AndFloat(-m_lightDirection, 0.0f);
            // A light that is almost beside the camera is so far away on the screen that floats cannot count its pixels.
            constexpr float minW = 0.000002f * GroupSize;
            const float lightW = light.GetW() >= 0.0f ? AZStd::max(light.GetW(), minW) : AZStd::min(light.GetW(), -minW);

            Constants constants = {};
            constants.m_lightPosition[0] = (light.GetX() / lightW * 0.5f + 0.5f) * size.m_width;
            constants.m_lightPosition[1] = (light.GetY() / lightW * -0.5f + 0.5f) * size.m_height;
            constants.m_lightSide = light.GetW() > 0.0f ? 1.0f : -1.0f;
            constants.m_thickness = m_thickness;
            constants.m_length = m_length;
            // The depth is reversed, so it is 0 at the far plane.
            const Matrix4x4& viewToClip = view->GetViewToClipMatrix();
            const float farPlane = viewToClip.GetElement(2, 2) != 0.0f ? AZStd::abs(viewToClip.GetElement(2, 3) / viewToClip.GetElement(2, 2)) : 0.0f;
            constants.m_skyDepth = farPlane > 0.0f ? farPlane * 0.9999f : AZStd::numeric_limits<float>::max();
            m_shaderResourceGroup->SetConstant(m_constantsIndex, constants);

            BuildDispatches(size.m_width, size.m_height, static_cast<int>(constants.m_lightPosition[0] + 0.5f),
                static_cast<int>(constants.m_lightPosition[1] + 0.5f));
            for (size_t i = 0; i < m_dispatchCount; ++i)
            {
                Dispatch& dispatch = m_dispatches[i];
                RHI::DispatchArguments arguments = m_dispatchItem.GetArguments(); // has the threads per group
                arguments.m_direct.m_totalNumberOfThreadsX = GroupSize * GroupSize;
                arguments.m_direct.m_totalNumberOfThreadsY = dispatch.m_groupCountX;
                arguments.m_direct.m_totalNumberOfThreadsZ = dispatch.m_groupCountY;
                dispatch.m_item.SetArguments(arguments);
                dispatch.m_item.SetPipelineState(m_pipelineState.get());
                dispatch.m_item.SetRootConstantSize(sizeof(dispatch.m_offset));
                dispatch.m_item.SetRootConstants(reinterpret_cast<const uint8_t*>(dispatch.m_offset));
            }
        }
        ComputePass::CompileResources(context);
    }

    void ContactShadowPass::BuildCommandListInternal(const RHI::FrameGraphExecuteContext& context)
    {
        SetSrgsForDispatch(context);
        for (size_t i = 0; i < m_dispatchCount; ++i)
        {
            context.GetCommandList()->Submit(m_dispatches[i].m_item.GetDeviceDispatchItem(context.GetDeviceIndex()), static_cast<uint32_t>(i));
        }
    }
} // namespace AZ::Render
