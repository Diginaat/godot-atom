/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */

#include <TransformService/TransformServiceFeatureProcessor.h>

#include <Atom/RHI/Factory.h>

#include <Atom/RHI/RHISystemInterface.h>
#include <Atom/RPI.Public/Scene.h>
#include <Atom/Utils/Utils.h>

#include <cinttypes>

namespace AZ
{
    namespace Render
    {
        constexpr size_t BufferReserveCount = 1024;

        void TransformServiceFeatureProcessor::Reflect(ReflectContext* context)
        {
            if (auto* serializeContext = azrtti_cast<SerializeContext*>(context))
            {
                serializeContext
                    ->Class<TransformServiceFeatureProcessor, FeatureProcessor>()
                    ->Version(0);
            }
        }

        void TransformServiceFeatureProcessor::Activate()
        {
            m_updateSceneSrgHandler = RPI::Scene::PrepareSceneSrgEvent::Handler([this](RPI::ShaderResourceGroup *sceneSrg) { this->UpdateSceneSrg(sceneSrg); });
            GetParentScene()->ConnectEvent(m_updateSceneSrgHandler);

            m_deviceBufferNeedsUpdate = true;
            m_objectToWorldTransforms.reserve(BufferReserveCount);
            m_objectToWorldInverseTransposeTransforms.reserve(BufferReserveCount);            

            m_isWriteable = true;

            RPI::SceneNotificationBus::Handler::BusConnect(GetParentScene()->GetId());
        }

        void TransformServiceFeatureProcessor::Deactivate()
        {
            m_objectToWorldTransforms = {};
            m_objectToWorldInverseTransposeTransforms = {};
            m_objectToWorldHistoryTransforms = {};
            m_dirtyBlocks = {};
            m_historyDirtyBlocks = {};

            m_objectToWorldBuffer = nullptr;
            m_objectToWorldInverseTransposeBuffer = nullptr;
            m_objectToWorldHistoryBuffer = nullptr;

            m_firstAvailableTransformIndex = NoAvailableTransformIndices;

            m_objectToWorldBufferIndex.Reset();
            m_objectToWorldInverseTransposeBufferIndex.Reset();
            m_objectToWorldHistoryBufferIndex.Reset();

            m_isWriteable = false;

            RPI::SceneNotificationBus::Handler::BusDisconnect();
            m_updateSceneSrgHandler.Disconnect();
        }
        
        void TransformServiceFeatureProcessor::PrepareBuffers()
        {
            AZ_Assert(!m_isWriteable, "Must be called between OnBeginPrepareRender() and OnEndPrepareRender()");

            // New and resized buffers have no content yet
            bool uploadAll = false;

            {
                const uint32_t elementCount = RHI::NextPowerOfTwo(GetMax<uint32_t>(1, static_cast<uint32_t>(m_objectToWorldTransforms.size())));
                static const uint32_t elementSize = TransformValueSize;
                const uint32_t byteCount = elementCount * TransformValueSize;

                // Create or resize
                if (!m_objectToWorldBuffer)
                {
                    // Create the transform buffer, grow by powers of two
                    RPI::CommonBufferDescriptor desc2;
                    desc2.m_poolType = RPI::CommonBufferPoolType::ReadOnly;
                    desc2.m_bufferName =  "m_objectToWorldBuffer";
                    desc2.m_byteCount = byteCount;
                    desc2.m_elementSize = elementSize;

                    m_objectToWorldBuffer = RPI::BufferSystemInterface::Get()->CreateBufferFromCommonPool(desc2);

                    desc2.m_bufferName = "m_objectToWorldHistoryBuffer";
                    m_objectToWorldHistoryBuffer = RPI::BufferSystemInterface::Get()->CreateBufferFromCommonPool(desc2);
                    uploadAll = true;
                }
                else
                {
                    if (byteCount > m_objectToWorldBuffer->GetBufferSize())
                    {
                        m_objectToWorldBuffer->Resize(byteCount);
                        m_objectToWorldHistoryBuffer->Resize(byteCount);
                        uploadAll = true;
                    }
                }
            }

            {
                const uint32_t elementCount = RHI::NextPowerOfTwo(GetMax<uint32_t>(1, static_cast<uint32_t>(m_objectToWorldInverseTransposeTransforms.size())));
                static const uint32_t elementSize = NormalValueSize;
                const uint32_t byteCount = elementCount * elementSize;

                // Create or resize
                if (!m_objectToWorldInverseTransposeBuffer)
                {
                    // Create the normal buffer, grow by powers of two
                    RPI::CommonBufferDescriptor desc2;
                    desc2.m_poolType = RPI::CommonBufferPoolType::ReadOnly;
                    desc2.m_bufferName = "m_objectToWorldInverseTransposeBuffer";
                    desc2.m_byteCount = byteCount;
                    desc2.m_elementSize = elementSize;

                    m_objectToWorldInverseTransposeBuffer = RPI::BufferSystemInterface::Get()->CreateBufferFromCommonPool(desc2);
                    uploadAll = true;
                }
                else
                {
                    if (byteCount > m_objectToWorldInverseTransposeBuffer->GetBufferSize())
                    {
                        m_objectToWorldInverseTransposeBuffer->Resize(byteCount);
                        uploadAll = true;
                    }
                }
            }

            if (uploadAll)
            {
                AZStd::fill(m_dirtyBlocks.begin(), m_dirtyBlocks.end(), uint8_t{ 1 });
                AZStd::fill(m_historyDirtyBlocks.begin(), m_historyDirtyBlocks.end(), uint8_t{ 1 });
                m_deviceBufferNeedsUpdate = true;
                m_historyBufferNeedsUpdate = true;
            }
        }

        void TransformServiceFeatureProcessor::UploadBlocks(
            RPI::Buffer& buffer, const AZStd::vector<Float4x3>& transforms, const AZStd::vector<uint8_t>& dirtyBlocks)
        {
            // Copying a few unchanged blocks is cheaper than starting another copy
            constexpr size_t MaxCleanBlocksInCopy = 16;

            const size_t blockCount = dirtyBlocks.size();
            size_t block = 0;
            while (block < blockCount)
            {
                if (!dirtyBlocks[block])
                {
                    ++block;
                    continue;
                }

                const size_t firstBlock = block;
                size_t endBlock = block + 1;
                for (size_t next = endBlock; next < blockCount && next - endBlock <= MaxCleanBlocksInCopy; ++next)
                {
                    if (dirtyBlocks[next])
                    {
                        endBlock = next + 1;
                    }
                }

                const size_t begin = firstBlock * TransformsPerBlock;
                const size_t end = AZStd::min(endBlock * TransformsPerBlock, transforms.size());
                buffer.UpdateData(transforms.data() + begin, (end - begin) * sizeof(Float4x3), begin * sizeof(Float4x3));
                block = endBlock;
            }
        }

        void TransformServiceFeatureProcessor::UpdateSceneSrg(RPI::ShaderResourceGroup *sceneSrg)
        {
            sceneSrg->SetBufferView(
                m_objectToWorldBufferIndex,
                m_objectToWorldBuffer->GetBufferView());
            sceneSrg->SetBufferView(
                m_objectToWorldInverseTransposeBufferIndex,
                m_objectToWorldInverseTransposeBuffer->GetBufferView());
            sceneSrg->SetBufferView(
                m_objectToWorldHistoryBufferIndex,
                m_objectToWorldHistoryBuffer->GetBufferView());
        }

        void TransformServiceFeatureProcessor::OnBeginPrepareRender()
        {
            m_isWriteable = false;

            if (m_historyBufferNeedsUpdate || m_deviceBufferNeedsUpdate)
            {
                PrepareBuffers();
                if (m_historyBufferNeedsUpdate)
                {
                    UploadBlocks(*m_objectToWorldHistoryBuffer, m_objectToWorldHistoryTransforms, m_historyDirtyBlocks);
                    AZStd::fill(m_historyDirtyBlocks.begin(), m_historyDirtyBlocks.end(), uint8_t{ 0 });
                    m_historyBufferNeedsUpdate = false;
                }

                if (m_deviceBufferNeedsUpdate)
                {
                    // copy data to the buffers
                    UploadBlocks(*m_objectToWorldBuffer, m_objectToWorldTransforms, m_dirtyBlocks);
                    UploadBlocks(*m_objectToWorldInverseTransposeBuffer, m_objectToWorldInverseTransposeTransforms, m_dirtyBlocks);

                    // The changed blocks become the history of the next frame
                    for (size_t block = 0; block < m_dirtyBlocks.size(); ++block)
                    {
                        if (m_dirtyBlocks[block])
                        {
                            const size_t begin = block * TransformsPerBlock;
                            const size_t end = AZStd::min(begin + TransformsPerBlock, m_objectToWorldTransforms.size());
                            AZStd::copy(
                                m_objectToWorldTransforms.begin() + begin,
                                m_objectToWorldTransforms.begin() + end,
                                m_objectToWorldHistoryTransforms.begin() + begin);
                            m_historyDirtyBlocks[block] = 1;
                            m_dirtyBlocks[block] = 0;
                        }
                    }

                    m_deviceBufferNeedsUpdate = false;
                    m_historyBufferNeedsUpdate = true;
                }
            }
        }

        void TransformServiceFeatureProcessor::OnEndPrepareRender()
        {
            m_isWriteable = true;
        }

        TransformServiceFeatureProcessor::ObjectId TransformServiceFeatureProcessor::ReserveObjectId()
        {
            AZ_Error("TransformServiceFeatureProcessor", m_isWriteable, "Transform data cannot be written to during this phase");
            uint32_t modelIndex = 0;
            if (m_firstAvailableTransformIndex != NoAvailableTransformIndices)
            {
                modelIndex = m_firstAvailableTransformIndex;
                m_firstAvailableTransformIndex = m_objectToWorldTransforms.at(m_firstAvailableTransformIndex).m_nextFreeSlot;
                m_objectToWorldInverseTransposeTransforms.at(modelIndex).m_transform[HostInstanceDataElement] = 0.0f;
            }
            else
            {
                modelIndex = aznumeric_cast<uint32_t>(m_objectToWorldTransforms.size());
                m_objectToWorldTransforms.emplace_back();
                m_objectToWorldInverseTransposeTransforms.emplace_back();
                m_objectToWorldHistoryTransforms.emplace_back();

                const size_t blockCount = AZ::DivideAndRoundUp(m_objectToWorldTransforms.size(), TransformsPerBlock);
                m_dirtyBlocks.resize(blockCount, 0);
                m_historyDirtyBlocks.resize(blockCount, 0);
                m_dirtyBlocks.back() = 1;
                m_historyDirtyBlocks.back() = 1;
                m_historyBufferNeedsUpdate = true;
            }
            return ObjectId(modelIndex);
        }

        void TransformServiceFeatureProcessor::ReleaseObjectId(ObjectId& id)
        {
            AZ_Error("TransformServiceFeatureProcessor", m_isWriteable, "Transform data cannot be written to during this phase");
            AZ_Error("TransformServiceFeatureProcessor", id.IsValid(), "Attempting to release an invalid handle.");
            if (id.IsValid())
            {
                m_objectToWorldTransforms.at(id.GetIndex()).m_nextFreeSlot = m_firstAvailableTransformIndex;
                m_firstAvailableTransformIndex = id.GetIndex();
                id.Reset();
            }
        }

        void TransformServiceFeatureProcessor::SetTransformForId(ObjectId id, const AZ::Transform& transform, const AZ::Vector3& nonUniformScale)
        {
            SetTransformForId(id, transform, nonUniformScale, AZStd::string_view{});
        }

        void TransformServiceFeatureProcessor::SetTransformForId(
            ObjectId id, const AZ::Transform& transform, const AZ::Vector3& nonUniformScale, [[maybe_unused]] AZStd::string_view debugName)
        {
            AZ_Error("TransformServiceFeatureProcessor", m_isWriteable, "Transform data cannot be written to during this phase");
            AZ_Error("TransformServiceFeatureProcessor", id.IsValid(), "Attempting to set the transform for an invalid handle.");
            if (id.IsValid())
            {
                AZ::Matrix3x4 matrix3x4 = AZ::Matrix3x4::CreateFromTransform(transform);
                matrix3x4.MultiplyByScale(nonUniformScale);
                matrix3x4.StoreToRowMajorFloat12(m_objectToWorldTransforms.at(id.GetIndex()).m_transform);

                // Inverse transpose to take the non-uniform scale out of the transform for usage with normals.
                const auto inverse = matrix3x4.TryToInverseFull();
                if (!inverse.has_value())
                {
                    [[maybe_unused]] const AZStd::string_view printableName = debugName.empty() ? AZStd::string_view("<unnamed>") : debugName;
                    AZ_Warning(
                        "TransformServiceFeatureProcessor",
                        false,
                        "Cannot invert transform for object %u (" AZ_STRING_FORMAT "), uniform scale %f, non-uniform scale (%f, %f, %f)",
                        id.GetIndex(),
                        AZ_STRING_ARG(printableName),
                        transform.GetUniformScale(),
                        nonUniformScale.GetX(),
                        nonUniformScale.GetY(),
                        nonUniformScale.GetZ());
                }
                // Shaders use only the 3x3 part, so fall back to identity normals when the transform is singular.
                const auto inverseTranspose = inverse.has_value() ? inverse->GetTranspose3x3() : AZ::Matrix3x4::CreateIdentity();
                float* normalTransform = m_objectToWorldInverseTransposeTransforms.at(id.GetIndex()).m_transform;
                const float hostInstanceData = normalTransform[HostInstanceDataElement];
                inverseTranspose.StoreToRowMajorFloat12(normalTransform);
                normalTransform[HostInstanceDataElement] = hostInstanceData;
                m_dirtyBlocks[id.GetIndex() / TransformsPerBlock] = 1;
                m_deviceBufferNeedsUpdate = true;
            }
        }

        void TransformServiceFeatureProcessor::SetHostInstanceDataForId(ObjectId id, uint32_t value)
        {
            AZ_Error("TransformServiceFeatureProcessor", m_isWriteable, "Transform data cannot be written to during this phase");
            AZ_Error("TransformServiceFeatureProcessor", id.IsValid(), "Attempting to set a value for an invalid handle.");
            AZ_Assert(value < (1u << 24), "The value does not fit exactly in a float");
            if (id.IsValid())
            {
                m_objectToWorldInverseTransposeTransforms.at(id.GetIndex()).m_transform[HostInstanceDataElement] = static_cast<float>(value);
                m_dirtyBlocks[id.GetIndex() / TransformsPerBlock] = 1;
                m_deviceBufferNeedsUpdate = true;
            }
        }

        AZ::Transform TransformServiceFeatureProcessor::GetTransformForId(ObjectId id) const
        {
            AZ_Error("TransformServiceFeatureProcessor", id.IsValid(), "Attempting to get the transform for an invalid handle.");
            AZ::Matrix3x4 matrix3x4 = AZ::Matrix3x4::CreateFromRowMajorFloat12(m_objectToWorldTransforms.at(id.GetIndex()).m_transform);
            AZ::Transform transform = AZ::Transform::CreateFromMatrix3x4(matrix3x4);
            transform.ExtractUniformScale();
            return transform;
        }

        AZ::Vector3 TransformServiceFeatureProcessor::GetNonUniformScaleForId(ObjectId id) const
        {
            AZ_Error("TransformServiceFeatureProcessor", id.IsValid(), "Attempting to get the non-uniform scale for an invalid handle.");
            AZ::Matrix3x4 matrix3x4 = AZ::Matrix3x4::CreateFromRowMajorFloat12(m_objectToWorldTransforms.at(id.GetIndex()).m_transform);
            return matrix3x4.RetrieveScale();
        }
    }
}
