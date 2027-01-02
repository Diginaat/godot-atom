/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */

#include <Mesh/MeshFeatureProcessor.h>
#include <Mesh/MeshGpuCulling.h>
#include <Mesh/MeshInstanceGroupList.h>

#include <Atom/RHI/CommandList.h>
#include <Atom/RHI/DrawPacketBuilder.h>
#include <Atom/RPI.Public/Buffer/BufferSystemInterface.h>
#include <Atom/RPI.Public/Culling.h>
#include <Atom/RPI.Public/Scene.h>
#include <Atom/RPI.Public/View.h>
#include <AzCore/Console/IConsole.h>
#include <AzCore/Math/Frustum.h>

namespace AZ::Render
{
    AZ_CVAR(
        int,
        r_meshGpuCulling,
        1,
        nullptr,
        AZ::ConsoleFunctorFlags::Null,
        "Cull meshes on the GPU for the camera and the sun: 0 never, 1 in scenes with many equal meshes, 2 always and also meshes that are used once (for tests).");

    namespace
    {
        constexpr uint32_t MinGroupMembers = 32; // to use an indirect draw call, for objects that do not fade
        constexpr uint32_t MinObjects = 4096; // Below this the CPU is fast enough.
        constexpr uint32_t ObjectsPerBlock = 64;
        constexpr uint32_t ThreadsPerGroup = 64;

        // Makes a buffer that has room for the elements. Returns whether there is a new buffer, without any content.
        bool Reserve(
            Data::Instance<RPI::Buffer>& buffer, const char* name, RPI::CommonBufferPoolType poolType, uint32_t elementSize, size_t elementCount)
        {
            constexpr uint64_t MinByteCount = 1 << 16;
            const uint64_t byteCount = AZStd::max<uint64_t>(MinByteCount, uint64_t(elementSize) * elementCount);
            if (buffer && buffer->GetBufferSize() >= byteCount)
            {
                return false;
            }
            static AZStd::atomic<uint32_t> s_nextId{ 0 }; // The names have to be unique.
            uint64_t capacity = MinByteCount;
            while (capacity < byteCount)
            {
                capacity *= 2;
            }
            RPI::CommonBufferDescriptor descriptor;
            descriptor.m_bufferName = AZStd::string::format("%s %u", name, s_nextId++);
            descriptor.m_poolType = poolType;
            descriptor.m_elementSize = elementSize;
            descriptor.m_byteCount = capacity / elementSize * elementSize;
            if (descriptor.m_byteCount < byteCount)
            {
                descriptor.m_byteCount += elementSize;
            }
            buffer = RPI::BufferSystemInterface::Get()->CreateBufferFromCommonPool(descriptor);
            AZ_Error("MeshGpuCulling", buffer, "Failed to create the buffer %s", descriptor.m_bufferName.c_str());
            return true;
        }

        bool CanFade(const RPI::MeshDrawPacket& drawPacket)
        {
            static const Name s_tag("depth_clip");
            bool canFade = false;
            if (const Data::Instance<RPI::Material> material = drawPacket.GetMaterial())
            {
                material->ForAllShaderItems([&canFade](const Name&, const RPI::ShaderCollection::Item& item)
                {
                    canFade = canFade || (item.IsEnabled() && item.GetShaderTag() == s_tag);
                    return !canFade;
                });
            }
            return canFade;
        }

        void StorePlanes(const Matrix4x4& worldToClip, AZStd::array<Vector4, 6>& planes)
        {
            const Frustum frustum = Frustum::CreateFromMatrixColumnMajor(worldToClip);
            for (uint32_t plane = 0; plane < planes.size(); ++plane)
            {
                planes[plane] = frustum.GetPlane(static_cast<Frustum::PlaneId>(plane)).GetPlaneEquationCoefficients();
            }
        }

        bool IsSuitableView(const RPI::View& view)
        {
            if ((view.GetUsageFlags() & RPI::View::UsageCamera) != 0)
            {
                return true;
            }
            // The cascades of a directional light are orthographic. Other lights see few objects.
            return (view.GetUsageFlags() & RPI::View::UsageShadow) != 0 && view.GetViewToClipMatrix().GetElement(3, 3) != 0.0f;
        }
    } // namespace

    void MeshGpuCulling::Enqueue(ModelDataInstance& object, bool groupsChanged)
    {
        object.m_gpuGroupsChanged = object.m_gpuGroupsChanged || groupsChanged;
        if (object.m_gpuChangeIndex == None)
        {
            object.m_gpuChangeIndex = static_cast<uint32_t>(m_changedObjects.size());
            m_changedObjects.push_back(&object);
        }
    }

    void MeshGpuCulling::ObjectChanged(ModelDataInstance& object, bool groupsChanged)
    {
        AZStd::scoped_lock lock(m_mutex);
        Enqueue(object, groupsChanged);
    }

    void MeshGpuCulling::ObjectRemoved(ModelDataInstance& object)
    {
        AZStd::scoped_lock lock(m_mutex);
        if (object.m_gpuChangeIndex != None)
        {
            m_changedObjects[object.m_gpuChangeIndex] = nullptr;
            object.m_gpuChangeIndex = None;
        }
        object.m_gpuGroupsChanged = false;
        ReleaseModel(object);
        WriteObject(object);
        m_wereObjectsRemoved = true;
    }

    void MeshGpuCulling::ReleaseModel(ModelDataInstance& object)
    {
        const uint32_t slot = object.m_gpuModel;
        if (slot == None)
        {
            return;
        }
        object.m_gpuModel = None;
        --m_objectCount;
        if (--m_modelUsers[slot] == 0)
        {
            m_modelSlots.erase(m_models[slot]);
            m_freeModels.push_back(slot);
        }
    }

    void MeshGpuCulling::WriteObject(const ModelDataInstance& object)
    {
        const uint32_t index = object.m_objectId.GetIndex();
        if (index >= m_objects.size())
        {
            if (object.m_gpuModel == None)
            {
                return; // The GPU does not know it.
            }
            m_objects.resize(AZStd::max<size_t>(index + 1, m_objects.size() * 2));
            m_changedBlocks.resize(m_objects.size() / ObjectsPerBlock + 1);
            AZStd::fill(m_changedBlocks.begin(), m_changedBlocks.end(), uint8_t(1));
        }
        ObjectData& data = m_objects[index];
        if (data.m_model == None && object.m_gpuModel == None)
        {
            return;
        }
        data = {};
        data.m_model = object.m_gpuModel;
        if (data.m_model != None)
        {
            const RPI::Cullable& cullable = object.m_cullable;
            const Aabb& bounds = cullable.m_lodData.m_worldBounds;
            bounds.GetCenter().StoreToFloat3(data.m_center);
            (bounds.GetExtents() * 0.5f).StoreToFloat3(data.m_halfExtents);
            data.m_flags = static_cast<uint32_t>(cullable.m_cullData.m_hideFlags) | (cullable.m_isHidden ? HiddenFlag : 0);
            data.m_lodRadius = cullable.m_lodData.m_lodSelectionRadius;
            data.m_errorScale = cullable.m_lodData.m_geometricErrorScale;
            data.m_layers = cullable.m_cullData.m_layers;
            data.m_rangeEnd = cullable.m_cullData.m_rangeEnd;
        }
        m_changedBlocks[index / ObjectsPerBlock] = 1;
    }

    void MeshGpuCulling::FreeUnusedGroups()
    {
        if (!m_wereObjectsRemoved)
        {
            return;
        }
        m_wereObjectsRemoved = false;
        for (uint32_t slot = 0; slot < m_groups.size(); ++slot)
        {
            if (m_groups[slot] && m_groups[slot].use_count() == 1) // The instance group does not exist anymore.
            {
                m_groups[slot].reset();
                m_freeGroups.push_back(slot);
            }
        }
    }

    bool MeshGpuCulling::ChangesWithFade(const ModelDataInstance& object)
    {
        const RPI::Cullable& cullable = object.m_cullable;
        if (cullable.m_lodData.m_lods.size() < 2 && cullable.m_cullData.m_rangeEnd <= 0.0f)
        {
            return false;
        }
        for (const auto& instances : object.m_postCullingInstanceDataByLod)
        {
            for (const auto& instance : instances)
            {
                if (CanFade(instance.m_instanceGroupHandle->m_drawPacket))
                {
                    return true;
                }
            }
        }
        return false;
    }

    bool MeshGpuCulling::CanDrawIndirect(const MeshInstanceGroupData& group, uint32_t minMembers) const
    {
        const RHI::DrawPacket* drawPacket = group.m_drawPacket.GetRHIDrawPacket();
        if (group.m_isTransparent || group.m_hostCopies || group.m_count < minMembers || !drawPacket || drawPacket->GetDrawItemCount() == 0)
        {
            return false;
        }
        const RHI::DeviceGeometryView* geometryView =
            drawPacket->GetDrawItem(0)->GetDeviceDrawItem(RHI::MultiDevice::DefaultDeviceIndex).m_geometryView;
        return geometryView && geometryView->GetDrawArguments().m_type == RHI::DrawType::Indexed;
    }

    void MeshGpuCulling::AddNewGroups()
    {
        // All objects of a new group are added to the list while going through it.
        for (size_t index = 0; index < m_changedObjects.size(); ++index)
        {
            ModelDataInstance* object = m_changedObjects[index];
            if (!object || !object->m_gpuGroupsChanged)
            {
                continue;
            }
            // Only the GPU fades between lods, so objects that do so go there even if there are few of them.
            const uint32_t minMembers = r_meshGpuCulling == 2 || ChangesWithFade(*object) ? 1 : MinGroupMembers;
            for (const auto& instances : object->m_postCullingInstanceDataByLod)
            {
                for (const auto& instance : instances)
                {
                    MeshInstanceGroupData& data = *instance.m_instanceGroupHandle;
                    if (data.m_gpuGroup || !CanDrawIndirect(data, minMembers))
                    {
                        continue;
                    }
                    auto group = AZStd::make_shared<Group>();
                    group->m_data = &data;
                    group->m_canFade = CanFade(data.m_drawPacket);
                    if (m_freeGroups.empty())
                    {
                        group->m_slot = static_cast<uint32_t>(m_groups.size());
                        m_groups.push_back(group);
                    }
                    else
                    {
                        group->m_slot = m_freeGroups.back();
                        m_freeGroups.pop_back();
                        m_groups[group->m_slot] = group;
                    }
                    data.m_gpuGroup = AZStd::move(group);
                    for (ModelDataInstance* member : data.m_associatedInstances)
                    {
                        Enqueue(*member, true);
                    }
                }
            }
        }
    }

    bool MeshGpuCulling::BuildModel(const ModelDataInstance& object, ModelData& model) const
    {
        const RPI::Cullable::LodData& lodData = object.m_cullable.m_lodData;
        const RPI::Cullable::LodConfiguration& configuration = lodData.m_lodConfiguration;
        if (lodData.m_lods.empty() || lodData.m_lods.size() > MaxLods || object.m_flags.m_needsInit || object.m_flags.m_cullableNeedsRebuild)
        {
            return false;
        }
        model.m_lodType = configuration.m_lodType;
        model.m_lodOverride = configuration.m_lodOverride;
        model.m_lodCount = static_cast<uint32_t>(lodData.m_lods.size());
        model.m_minCoverage = configuration.m_minimumScreenCoverage;

        uint32_t groupCount = 0;
        for (size_t lodIndex = 0; lodIndex < lodData.m_lods.size(); ++lodIndex)
        {
            const RPI::Cullable::LodData::Lod& lod = lodData.m_lods[lodIndex];
            LodData& target = model.m_lods[lodIndex];
            target.m_error = configuration.m_geometricErrors[lodIndex];
            target.m_minCoverage = lod.m_screenCoverageMin;
            target.m_maxCoverage = lod.m_screenCoverageMax;
            target.m_firstGroup = groupCount;
            if (!lod.m_visibleObjectUserData)
            {
                continue;
            }
            for (const auto& instance : *static_cast<const ModelDataInstance::PostCullingInstanceDataList*>(lod.m_visibleObjectUserData))
            {
                const AZStd::shared_ptr<Group>& group = instance.m_instanceGroupHandle->m_gpuGroup;
                if (!group || groupCount == MaxGroups)
                {
                    return false;
                }
                model.m_groups[groupCount++] = group->m_slot | (group->m_canFade ? GroupFadesFlag : 0);
            }
            target.m_groupCount = groupCount - target.m_firstGroup;
        }
        return groupCount > 0;
    }

    void MeshGpuCulling::UpdateModel(ModelDataInstance& object, RPI::CullingScene& cullingScene)
    {
        ReleaseModel(object);
        ModelData model;
        const bool isCulledOnGpu = BuildModel(object, model);
        if (isCulledOnGpu)
        {
            uint32_t slot;
            if (const auto known = m_modelSlots.find(model); known != m_modelSlots.end())
            {
                slot = known->second;
            }
            else
            {
                if (m_freeModels.empty())
                {
                    slot = static_cast<uint32_t>(m_models.size());
                    m_models.emplace_back();
                    m_modelUsers.push_back(0);
                }
                else
                {
                    slot = m_freeModels.back();
                    m_freeModels.pop_back();
                }
                m_models[slot] = model;
                m_modelSlots.emplace(model, slot);
                m_modelsChanged = true;
            }
            ++m_modelUsers[slot];
            ++m_objectCount;
            object.m_gpuModel = slot;
        }
        cullingScene.SetCulledOnGpu(object.m_cullable, isCulledOnGpu);
    }

    void MeshGpuCulling::ApplyChanges(RPI::CullingScene& cullingScene)
    {
        AZStd::scoped_lock lock(m_mutex);
        FreeUnusedGroups();
        AddNewGroups();
        for (ModelDataInstance* object : m_changedObjects)
        {
            if (!object)
            {
                continue;
            }
            if (object->m_gpuGroupsChanged)
            {
                UpdateModel(*object, cullingScene);
            }
            WriteObject(*object);
            object->m_gpuGroupsChanged = false;
            object->m_gpuChangeIndex = None;
        }
        m_changedObjects.clear();
    }

    void MeshGpuCulling::UpdateGroups()
    {
        m_groupStarts.clear();
        m_groupStarts.resize(m_groups.size(), 0u);
        m_drawArguments.clear();
        m_drawArguments.resize(m_groups.size(), DrawArguments());
        m_groupMemberCount = 0;
        for (const AZStd::shared_ptr<Group>& group : m_groups)
        {
            if (!group)
            {
                continue;
            }
            group->m_start = m_groupMemberCount;
            m_groupStarts[group->m_slot] = m_groupMemberCount;
            m_groupMemberCount += group->m_data->m_count;

            if (const RHI::DrawPacket* drawPacket = group->m_data->m_drawPacket.GetRHIDrawPacket())
            {
                const RHI::DrawIndexed& indexed = drawPacket->GetDrawItem(0)
                                                      ->GetDeviceDrawItem(RHI::MultiDevice::DefaultDeviceIndex)
                                                      .m_geometryView->GetDrawArguments()
                                                      .m_indexed;
                m_drawArguments[group->m_slot] = { indexed.m_indexCount, 0, indexed.m_indexOffset, indexed.m_vertexOffset, 0 };
            }
        }
    }

    void MeshGpuCulling::UploadObjects()
    {
        const auto readOnly = RPI::CommonBufferPoolType::ReadOnly;
        if (Reserve(m_objectBuffer, "MeshGpuCulling objects", readOnly, sizeof(ObjectData), m_objects.size()))
        {
            AZStd::fill(m_changedBlocks.begin(), m_changedBlocks.end(), uint8_t(1));
        }
        for (size_t block = 0; block < m_changedBlocks.size(); ++block)
        {
            const size_t firstBlock = block;
            for (; block < m_changedBlocks.size() && m_changedBlocks[block]; ++block)
            {
                m_changedBlocks[block] = 0;
            }
            const size_t first = firstBlock * ObjectsPerBlock;
            const size_t end = AZStd::min(block * ObjectsPerBlock, m_objects.size());
            if (end > first)
            {
                m_objectBuffer->UpdateData(&m_objects[first], (end - first) * sizeof(ObjectData), first * sizeof(ObjectData));
            }
        }

        if (Reserve(m_modelBuffer, "MeshGpuCulling models", readOnly, sizeof(ModelData), m_models.size()) || m_modelsChanged)
        {
            m_modelBuffer->UpdateData(m_models.data(), m_models.size() * sizeof(ModelData));
            m_modelsChanged = false;
        }
        Reserve(m_groupStartBuffer, "MeshGpuCulling group starts", readOnly, sizeof(uint32_t), m_groupStarts.size());
        m_groupStartBuffer->UpdateData(m_groupStarts.data(), m_groupStarts.size() * sizeof(uint32_t));
    }

    void MeshGpuCulling::BeginFrame(RPI::Scene& scene, AZStd::span<const RPI::ViewPtr> views)
    {
        AZ_PROFILE_SCOPE(RPI, "MeshGpuCulling: BeginFrame");
        m_viewSlots.assign(views.size(), None);
        m_viewCount = 0;
        m_resultsAreInFrameGraph = false;
        for (const RPI::ViewPtr& view : views)
        {
            view->SetCulledOnGpu(false);
        }
        const bool passIsReady = m_passIsReady;
        m_passIsReady = false; // until the pass sets it again
        if (r_meshGpuCulling == 0 || !r_meshInstancingEnabled)
        {
            return;
        }

        RPI::CullingScene& cullingScene = *scene.GetCullingScene();
        ApplyChanges(cullingScene);
        m_visibleLayers = cullingScene.GetVisibleLayers();
        // The objects that stay on the CPU are tested one by one, without the octree.
        const bool isWorthwhile = m_objectCount >= MinObjects && cullingScene.GetCpuCullableCount() <= m_objectCount / 4;
        // Only the pass of the pipeline that is drawn fills the buffers, so there can only be one.
        if (!passIsReady || m_objectCount == 0 || (r_meshGpuCulling == 1 && !isWorthwhile) || scene.GetActiveRenderPipelines() != 1)
        {
            return;
        }

        UpdateGroups();
        UploadObjects();
        for (size_t viewIndex = 0; viewIndex < views.size(); ++viewIndex)
        {
            if (!IsSuitableView(*views[viewIndex]))
            {
                continue;
            }
            m_viewSlots[viewIndex] = static_cast<uint32_t>(m_viewCount++);
            views[viewIndex]->SetCulledOnGpu(true);
            if (m_viewData.size() < m_viewCount)
            {
                m_viewData.push_back(AZStd::make_unique<ViewData>());
            }
            m_viewData[m_viewCount - 1]->m_hasWork = false;
        }
    }

    bool MeshGpuCulling::IsCulledOnGpu(size_t viewIndex) const
    {
        return viewIndex < m_viewSlots.size() && m_viewSlots[viewIndex] != None;
    }

    uint32_t MeshGpuCulling::GetCpuInstanceStart(size_t viewIndex) const
    {
        return IsCulledOnGpu(viewIndex) ? m_groupMemberCount : 0;
    }

    void MeshGpuCulling::UpdateDispatch(ViewData& viewData, const RPI::View& view)
    {
        if (!viewData.m_srg)
        {
            viewData.m_srg = RPI::ShaderResourceGroup::Create(m_shader->GetAsset(), Name("CullingSrg"));
            if (!viewData.m_srg)
            {
                AZ_Error("MeshGpuCulling", false, "Failed to create the shader resource group");
                return;
            }
        }
        RPI::ShaderResourceGroup& srg = *viewData.m_srg;
        const auto setBuffer = [&srg](const char* name, const Data::Instance<RPI::Buffer>& buffer)
        {
            srg.SetBuffer(srg.FindShaderInputBufferIndex(Name(name)), buffer);
        };
        const auto setConstant = [&srg](const char* name, const auto& value)
        {
            srg.SetConstant(srg.FindShaderInputConstantIndex(Name(name)), value);
        };
        const auto setPlanes = [&srg](const char* name, const AZStd::array<Vector4, 6>& planes)
        {
            srg.SetConstantArray(srg.FindShaderInputConstantIndex(Name(name)), planes);
        };
        setBuffer("m_objects", m_objectBuffer);
        setBuffer("m_models", m_modelBuffer);
        setBuffer("m_groupStarts", m_groupStartBuffer);
        setBuffer("m_instances", viewData.m_instances);
        setBuffer("m_arguments", viewData.m_arguments);

        AZStd::array<Vector4, 6> planes;
        StorePlanes(view.GetWorldToClipMatrix(), planes);
        setPlanes("m_planes", planes);
        const Matrix4x4* exclude = view.GetWorldToClipExcludeMatrix();
        if (exclude)
        {
            StorePlanes(*exclude, planes);
        }
        setPlanes("m_excludePlanes", planes);
        setConstant("m_hasExcludeFrustum", exclude ? 1u : 0u);

        const Matrix4x4& viewToClip = view.GetViewToClipMatrix();
        const auto getAllowedError = [](const RPI::View& source)
        {
            const float xScale = Abs(source.GetViewToClipMatrix().GetElement(0, 0));
            return xScale > 0.0f ? source.GetMaxLodError() * 2.0f / xScale : 0.0f;
        };
        setConstant("m_cameraPosition", view.GetViewToWorldMatrix().GetTranslation());
        setConstant("m_yScale", viewToClip.GetElement(1, 1));
        setConstant("m_allowedError", getAllowedError(view));
        // Both lods are drawn during a fade. Shadow maps are soft, so a short fade is enough there.
        setConstant("m_lodFade", (view.GetUsageFlags() & RPI::View::UsageCamera) != 0 ? 0.15f : 0.04f);
        const RPI::View* lodCamera = view.GetLodCamera();
        setConstant("m_lodCameraPosition", lodCamera ? lodCamera->GetViewToWorldMatrix().GetTranslation() : Vector3::CreateZero());
        setConstant("m_lodCameraAllowedError", lodCamera ? getAllowedError(*lodCamera) : 0.0f);
        setConstant("m_lodCameraIsPerspective", lodCamera && lodCamera->GetViewToClipMatrix().GetElement(3, 3) == 0.0f ? 1u : 0u);
        setConstant("m_isPerspective", viewToClip.GetElement(3, 3) == 0.0f ? 1u : 0u);
        setConstant("m_objectCount", static_cast<uint32_t>(m_objects.size()));
        setConstant("m_viewUsage", static_cast<uint32_t>(view.GetUsageFlags()));
        setConstant("m_visibleLayers", m_visibleLayers);
        srg.Compile();

        RHI::DispatchDirect arguments;
        arguments.m_totalNumberOfThreadsX = static_cast<uint32_t>(m_objects.size());
        arguments.m_totalNumberOfThreadsY = 1;
        arguments.m_totalNumberOfThreadsZ = 1;
        arguments.m_threadsPerGroupX = ThreadsPerGroup;
        arguments.m_threadsPerGroupY = 1;
        arguments.m_threadsPerGroupZ = 1;
        viewData.m_dispatchItem.SetArguments(arguments);
        viewData.m_dispatchItem.SetPipelineState(m_pipelineState);
        AZStd::array<const RHI::ShaderResourceGroup*, 1> shaderResourceGroups = { srg.GetRHIShaderResourceGroup() };
        viewData.m_dispatchItem.SetShaderResourceGroups(shaderResourceGroups);
        viewData.m_hasWork = true;
    }

    void MeshGpuCulling::AddDrawPackets(size_t viewSlot, RPI::View& view)
    {
        const ViewData& viewData = *m_viewData[viewSlot];
        for (const AZStd::shared_ptr<Group>& group : m_groups)
        {
            const RHI::DrawPacket* source = group ? group->m_data->m_drawPacket.GetRHIDrawPacket() : nullptr;
            if (!source)
            {
                continue;
            }
            if (group->m_viewDraws.size() <= viewSlot)
            {
                group->m_viewDraws.resize(viewSlot + 1);
            }
            AZStd::unique_ptr<Group::ViewDraw>& draw = group->m_viewDraws[viewSlot];
            const bool isNew = !draw || draw->m_generation != viewData.m_generation;
            if (isNew)
            {
                draw = AZStd::make_unique<Group::ViewDraw>();
                draw->m_generation = viewData.m_generation;
                draw->m_geometryView = *source->GetDrawItem(0)->GetDeviceDrawItem(RHI::MultiDevice::DefaultDeviceIndex).m_geometryView;
                draw->m_geometryView.SetDrawArguments(RHI::DeviceDrawIndirect(
                    1,
                    viewData.m_indirectView.GetDeviceIndirectBufferView(RHI::MultiDevice::DefaultDeviceIndex),
                    group->m_slot * sizeof(DrawArguments)));
                RHI::DrawPacketBuilder builder{ RHI::MultiDevice::AllDevices };
                draw->m_drawPacket = builder.Clone(source);
                draw->m_drawPacket->SetGeometryView(&draw->m_geometryView);
            }
            if (isNew || draw->m_start != group->m_start)
            {
                draw->m_start = group->m_start;
                draw->m_drawPacket->SetRootConstant(
                    group->m_data->m_drawRootConstantOffset, { reinterpret_cast<uint8_t*>(&draw->m_start), sizeof(uint32_t) });
            }
            view.AddDrawPacket(draw->m_drawPacket.get());
        }
    }

    void MeshGpuCulling::EndCulling(size_t viewIndex, RPI::View& view, AZStd::span<const uint32_t> cpuInstances)
    {
        AZ_PROFILE_SCOPE(RPI, "MeshGpuCulling: EndCulling");
        const size_t viewSlot = m_viewSlots[viewIndex];
        ViewData& viewData = *m_viewData[viewSlot];

        Reserve(
            viewData.m_instances, "MeshGpuCulling instances", RPI::CommonBufferPoolType::ReadWrite, sizeof(uint32_t),
            m_groupMemberCount + cpuInstances.size());
        if (Reserve(
                viewData.m_arguments, "MeshGpuCulling arguments", RPI::CommonBufferPoolType::Indirect, sizeof(uint32_t),
                m_drawArguments.size() * sizeof(DrawArguments) / sizeof(uint32_t)))
        {
            if (!m_signature)
            {
                RHI::IndirectBufferSignatureDescriptor descriptor;
                descriptor.m_layout.AddIndirectCommand(RHI::IndirectCommandDescriptor(RHI::IndirectCommandType::DrawIndexed));
                [[maybe_unused]] const bool isValid = descriptor.m_layout.Finalize();
                AZ_Assert(isValid, "The layout of indirect draw calls is not valid");
                m_signature = aznew RHI::IndirectBufferSignature;
                m_signature->Init(RHI::MultiDevice::AllDevices, descriptor);
            }
            viewData.m_indirectView = RHI::IndirectBufferView(
                *viewData.m_arguments->GetRHIBuffer(), *m_signature, 0, static_cast<uint32_t>(viewData.m_arguments->GetBufferSize()),
                sizeof(DrawArguments));
            ++viewData.m_generation;
        }
        if (!cpuInstances.empty())
        {
            viewData.m_instances->UpdateData(cpuInstances.data(), cpuInstances.size_bytes(), m_groupMemberCount * sizeof(uint32_t));
        }
        viewData.m_arguments->UpdateData(m_drawArguments.data(), m_drawArguments.size() * sizeof(DrawArguments));
        view.GetShaderResourceGroup()->SetBuffer(
            view.GetShaderResourceGroup()->FindShaderInputBufferIndex(Name("m_instanceData")), viewData.m_instances);

        UpdateDispatch(viewData, view);
        AddDrawPackets(viewSlot, view);
    }

    void MeshGpuCulling::SetupCullingScope(RHI::FrameGraphInterface& frameGraph, const Data::Instance<RPI::Shader>& shader)
    {
        if (m_shader != shader)
        {
            m_shader = shader;
            m_pipelineState = nullptr;
            for (const auto& viewData : m_viewData)
            {
                viewData->m_srg = nullptr;
            }
        }
        if (!m_pipelineState && m_shader)
        {
            RHI::PipelineStateDescriptorForDispatch descriptor;
            m_shader->GetDefaultVariant().ConfigurePipelineState(descriptor, m_shader->GetDefaultShaderOptions());
            m_pipelineState = m_shader->AcquirePipelineState(descriptor);
        }
        m_passIsReady = m_pipelineState != nullptr;

        for (size_t slot = 0; slot < m_viewCount; ++slot)
        {
            for (const Data::Instance<RPI::Buffer>& buffer : { m_viewData[slot]->m_instances, m_viewData[slot]->m_arguments })
            {
                const RHI::AttachmentId id = buffer->GetAttachmentId();
                if (!frameGraph.GetAttachmentDatabase().IsAttachmentValid(id))
                {
                    frameGraph.GetAttachmentDatabase().ImportBuffer(id, buffer->GetRHIBuffer());
                }
                frameGraph.UseShaderAttachment(
                    RHI::BufferScopeAttachmentDescriptor(id, buffer->GetBufferViewDescriptor()), RHI::ScopeAttachmentAccess::ReadWrite,
                    RHI::ScopeAttachmentStage::ComputeShader);
            }
        }
        m_resultsAreInFrameGraph = m_viewCount > 0;
    }

    void MeshGpuCulling::UseResults(RHI::FrameGraphInterface& frameGraph)
    {
        if (!m_resultsAreInFrameGraph)
        {
            return;
        }
        for (size_t slot = 0; slot < m_viewCount; ++slot)
        {
            const RPI::Buffer& instances = *m_viewData[slot]->m_instances;
            const RPI::Buffer& arguments = *m_viewData[slot]->m_arguments;
            frameGraph.UseShaderAttachment(
                RHI::BufferScopeAttachmentDescriptor(instances.GetAttachmentId(), instances.GetBufferViewDescriptor()),
                RHI::ScopeAttachmentAccess::Read, RHI::ScopeAttachmentStage::AnyGraphics);
            frameGraph.UseAttachment(
                RHI::BufferScopeAttachmentDescriptor(arguments.GetAttachmentId(), arguments.GetBufferViewDescriptor()),
                RHI::ScopeAttachmentAccess::Read, RHI::ScopeAttachmentUsage::Indirect, RHI::ScopeAttachmentStage::DrawIndirect);
        }
    }

    void MeshGpuCulling::Submit(const RHI::FrameGraphExecuteContext& context)
    {
        for (size_t slot = 0; slot < m_viewCount; ++slot)
        {
            if (m_viewData[slot]->m_hasWork)
            {
                context.GetCommandList()->Submit(m_viewData[slot]->m_dispatchItem.GetDeviceDispatchItem(context.GetDeviceIndex()));
            }
        }
    }

    RPI::Ptr<MeshGpuCullingPass> MeshGpuCullingPass::Create(const RPI::PassDescriptor& descriptor)
    {
        return aznew MeshGpuCullingPass(descriptor);
    }

    MeshGpuCullingPass::MeshGpuCullingPass(const RPI::PassDescriptor& descriptor)
        : RPI::ComputePass(descriptor)
    {
    }

    MeshGpuCulling* MeshGpuCullingPass::GetCulling() const
    {
        const RPI::Scene* scene = GetScene();
        MeshFeatureProcessor* featureProcessor = scene ? scene->GetFeatureProcessor<MeshFeatureProcessor>() : nullptr;
        return featureProcessor ? &featureProcessor->GetGpuCulling() : nullptr;
    }

    void MeshGpuCullingPass::SetupFrameGraphDependencies(RHI::FrameGraphInterface frameGraph)
    {
        ComputePass::SetupFrameGraphDependencies(frameGraph);
        if (MeshGpuCulling* culling = GetCulling())
        {
            culling->SetupCullingScope(frameGraph, m_shader);
        }
    }

    void MeshGpuCullingPass::CompileResources([[maybe_unused]] const RHI::FrameGraphCompileContext& context)
    {
        // The shader resource groups of the views are compiled when their culling ends.
    }

    void MeshGpuCullingPass::BuildCommandListInternal(const RHI::FrameGraphExecuteContext& context)
    {
        if (MeshGpuCulling* culling = GetCulling())
        {
            culling->Submit(context);
        }
    }
} // namespace AZ::Render
