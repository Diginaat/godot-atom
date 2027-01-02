/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */
#pragma once

#include <Atom/RHI/DeviceGeometryView.h>
#include <Atom/RHI/DispatchItem.h>
#include <Atom/RHI/DrawPacket.h>
#include <Atom/RHI/FrameGraphExecuteContext.h>
#include <Atom/RHI/FrameGraphInterface.h>
#include <Atom/RHI/IndirectBufferSignature.h>
#include <Atom/RHI/IndirectBufferView.h>
#include <Atom/RPI.Public/Base.h>
#include <Atom/RPI.Public/Buffer/Buffer.h>
#include <Atom/RPI.Public/Culling.h>
#include <Atom/RPI.Public/Pass/ComputePass.h>
#include <Atom/RPI.Public/Shader/Shader.h>
#include <Atom/RPI.Public/Shader/ShaderResourceGroup.h>
#include <AzCore/std/containers/map.h>
#include <AzCore/std/parallel/mutex.h>
#include <AzCore/std/smart_ptr/shared_ptr.h>
#include <AzCore/std/smart_ptr/unique_ptr.h>

namespace AZ::RPI
{
    class CullingScene;
}

namespace AZ::Render
{
    class ModelDataInstance;
    struct MeshInstanceGroupData;

    //! Culls objects with a compute shader for the camera and for the cascades of the sun, the views that see the most objects.
    //! The shader writes the visible objects and the instance counts of indirect draw calls. The GPU keeps the data of all objects,
    //! so only changes are uploaded. Objects with a mesh that is used only a few times stay on the CPU: an indirect draw call is
    //! submitted for every mesh, also when nothing of it is visible.
    //! Only the functions that say so can be called by several threads at once.
    class MeshGpuCulling
    {
    public:
        //! What the GPU needs of an instance group
        struct Group
        {
            struct ViewDraw
            {
                RHI::Ptr<RHI::DrawPacket> m_drawPacket;
                RHI::DeviceGeometryView m_geometryView; // with indirect draw arguments
                uint32_t m_start = 0;
                uint32_t m_generation = 0;
            };

            MeshInstanceGroupData* m_data = nullptr; // Only valid as long as the instance group owns this too.
            uint32_t m_slot = 0;
            bool m_canFade = false; // Its depth pass decides about each sample.
            uint32_t m_start = 0; // of its objects in the instance buffer of every view
            AZStd::vector<AZStd::unique_ptr<ViewDraw>> m_viewDraws;
        };

        static constexpr uint32_t None = ~0u;

        //! Has to be called when the bounds or the visibility of an object changed, or also its groups or lods. Thread safe.
        void ObjectChanged(ModelDataInstance& object, bool groupsChanged);
        //! Has to be called before the object leaves its instance groups. Thread safe.
        void ObjectRemoved(ModelDataInstance& object);

        //! Uploads the changes and chooses the views that are culled on the GPU in this frame.
        void BeginFrame(RPI::Scene& scene, AZStd::span<const RPI::ViewPtr> views);
        bool IsCulledOnGpu(size_t viewIndex) const;
        //! The place in the instance buffer of a view from where the objects culled on the CPU have to be.
        uint32_t GetCpuInstanceStart(size_t viewIndex) const;
        //! Adds the indirect draw calls to the view. cpuInstances are the objects that were culled on the CPU.
        void EndCulling(size_t viewIndex, RPI::View& view, AZStd::span<const uint32_t> cpuInstances);

        // For the passes
        void SetupCullingScope(RHI::FrameGraphInterface& frameGraph, const Data::Instance<RPI::Shader>& shader);
        void Submit(const RHI::FrameGraphExecuteContext& context);
        //! Makes a scope wait for the results. Every scope that draws has to be after that one.
        void UseResults(RHI::FrameGraphInterface& frameGraph);

    private:
        static constexpr uint32_t MaxLods = RPI::Cullable::MaxLodCount;
        static constexpr uint32_t MaxGroups = 40;
        static constexpr uint32_t HiddenFlag = 1u << 31;
        static constexpr uint32_t GroupFadesFlag = 1u << 31;

        // These match MeshGpuCullingCS.azsl
        struct ObjectData
        {
            float m_center[3] = {};
            uint32_t m_model = None;
            float m_halfExtents[3] = {};
            uint32_t m_flags = 0;
            float m_lodRadius = 0.0f;
            float m_errorScale = 0.0f;
            uint32_t m_layers = 0;
            float m_rangeEnd = 0.0f;
        };
        struct LodData
        {
            float m_error = 0.0f;
            float m_minCoverage = 0.0f;
            float m_maxCoverage = 0.0f;
            uint32_t m_firstGroup = 0;
            uint32_t m_groupCount = 0;
        };
        struct ModelData
        {
            uint32_t m_lodType = 0;
            uint32_t m_lodOverride = 0;
            uint32_t m_lodCount = 0;
            float m_minCoverage = 0.0f;
            LodData m_lods[MaxLods];
            uint32_t m_groups[MaxGroups] = {};

            bool operator<(const ModelData& other) const
            {
                return memcmp(this, &other, sizeof(ModelData)) < 0;
            }
        };
        struct DrawArguments
        {
            uint32_t m_indexCount = 0;
            uint32_t m_instanceCount = 0;
            uint32_t m_indexOffset = 0;
            uint32_t m_vertexOffset = 0;
            uint32_t m_instanceOffset = 0;
        };

        // Resources for one of the views of a frame. They are kept for the next frame, that can use them for another view.
        struct ViewData
        {
            Data::Instance<RPI::Buffer> m_instances;
            Data::Instance<RPI::Buffer> m_arguments;
            RHI::IndirectBufferView m_indirectView;
            uint32_t m_generation = 0; // changes with m_arguments
            Data::Instance<RPI::ShaderResourceGroup> m_srg;
            RHI::DispatchItem m_dispatchItem{ RHI::MultiDevice::AllDevices };
            bool m_hasWork = false;
        };

        void Enqueue(ModelDataInstance& object, bool groupsChanged); // with m_mutex locked
        void ApplyChanges(RPI::CullingScene& cullingScene);
        void FreeUnusedGroups();
        void AddNewGroups();
        static bool ChangesWithFade(const ModelDataInstance& object);
        bool CanDrawIndirect(const MeshInstanceGroupData& group, uint32_t minMembers) const;
        void UpdateModel(ModelDataInstance& object, RPI::CullingScene& cullingScene);
        bool BuildModel(const ModelDataInstance& object, ModelData& model) const;
        void ReleaseModel(ModelDataInstance& object);
        void WriteObject(const ModelDataInstance& object);
        void UpdateGroups();
        void UploadObjects();
        void UpdateDispatch(ViewData& viewData, const RPI::View& view);
        void AddDrawPackets(size_t viewSlot, RPI::View& view);

        AZStd::mutex m_mutex; // for m_changedObjects and everything ObjectRemoved() changes
        AZStd::vector<ModelDataInstance*> m_changedObjects; // null for those that were removed since
        bool m_wereObjectsRemoved = false;

        AZStd::vector<ObjectData> m_objects; // by object id
        AZStd::vector<uint8_t> m_changedBlocks; // of m_objects
        uint32_t m_objectCount = 0; // the ones that are culled on the GPU

        AZStd::vector<ModelData> m_models;
        AZStd::vector<uint32_t> m_modelUsers;
        AZStd::vector<uint32_t> m_freeModels;
        AZStd::map<ModelData, uint32_t> m_modelSlots;
        bool m_modelsChanged = false;

        AZStd::vector<AZStd::shared_ptr<Group>> m_groups; // by slot
        AZStd::vector<uint32_t> m_freeGroups;
        AZStd::vector<uint32_t> m_groupStarts;
        AZStd::vector<DrawArguments> m_drawArguments;
        uint32_t m_groupMemberCount = 0;

        Data::Instance<RPI::Buffer> m_objectBuffer;
        Data::Instance<RPI::Buffer> m_modelBuffer;
        Data::Instance<RPI::Buffer> m_groupStartBuffer;
        RHI::Ptr<RHI::IndirectBufferSignature> m_signature;

        AZStd::vector<AZStd::unique_ptr<ViewData>> m_viewData;
        AZStd::vector<uint32_t> m_viewSlots; // of the views of this frame, None for those culled on the CPU
        size_t m_viewCount = 0; // that are culled on the GPU in this frame
        uint32_t m_visibleLayers = ~0u; // in this frame

        Data::Instance<RPI::Shader> m_shader;
        const RHI::PipelineState* m_pipelineState = nullptr;
        bool m_passIsReady = false; // The pass was part of the last frame.
        bool m_resultsAreInFrameGraph = false;
    };

    //! Runs the culling of the mesh feature processor of its scene.
    class MeshGpuCullingPass final : public RPI::ComputePass
    {
        AZ_RPI_PASS(MeshGpuCullingPass);

    public:
        AZ_RTTI(AZ::Render::MeshGpuCullingPass, "{6A0B4B0D-0C0E-4B1B-9D7B-5A8F0D1E7C42}", RPI::ComputePass);
        AZ_CLASS_ALLOCATOR(MeshGpuCullingPass, SystemAllocator);

        static RPI::Ptr<MeshGpuCullingPass> Create(const RPI::PassDescriptor& descriptor);

    private:
        explicit MeshGpuCullingPass(const RPI::PassDescriptor& descriptor);

        void SetupFrameGraphDependencies(RHI::FrameGraphInterface frameGraph) override;
        void CompileResources(const RHI::FrameGraphCompileContext& context) override;
        void BuildCommandListInternal(const RHI::FrameGraphExecuteContext& context) override;

        MeshGpuCulling* GetCulling() const;
    };
} // namespace AZ::Render
