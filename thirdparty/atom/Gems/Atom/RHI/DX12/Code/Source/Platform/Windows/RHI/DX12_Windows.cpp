/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */
#include <RHI/Conversions.h>
#include <RHI/CommandQueue.h>

namespace AZ
{
    namespace DX12
    {
        namespace Platform
        {
            HRESULT CreateCommandQueue(ID3D12DeviceX* device, RHI::HardwareQueueClass hardwareQueueClass, [[maybe_unused]] HardwareQueueSubclass hardwareQueueSubclass, ID3D12CommandQueueX** commandQueue)
            {
                D3D12_COMMAND_QUEUE_DESC QueueDesc = {};
                QueueDesc.Type = ConvertHardwareQueueClass(hardwareQueueClass);
                QueueDesc.NodeMask = 1;

                // A graphics queue only runs at the same time as the compute queues of its own scheduling group, and queues are
                // grouped in the order in which they are created. The host has a graphics queue on this device too, which would get
                // Atom's compute queue. The host gives this ID to compute queues that have to run beside Atom's graphics queue.
                static constexpr GUID CreatorId = { 0x3f2c8a51, 0x9d07, 0x4b6e, { 0xa4, 0x1c, 0x52, 0xe8, 0x77, 0x0b, 0x93, 0xd6 } };
                Microsoft::WRL::ComPtr<ID3D12Device9> device9;
                if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&device9))) &&
                    SUCCEEDED(device9->CreateCommandQueue1(&QueueDesc, CreatorId, IID_GRAPHICS_PPV_ARGS(commandQueue))))
                {
                    return S_OK;
                }

                return device->CreateCommandQueue(&QueueDesc, IID_GRAPHICS_PPV_ARGS(commandQueue));
            }
        }
    }
}

