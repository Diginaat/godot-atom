/* Diagnostics, enabled with the environment variable SPEED_ATOM_TIMELINE: when the GPU reaches a place in the command queue of Godot
 * or Atom. Both use the same clock, so this shows where one waits for the other. Used on both sides, so it depends on neither. */
#pragma once

#include <windows.h>

#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

class AtomGpuTimeline {
	static constexpr uint32_t MARKS = 64; // More than the queue can have waiting.
	template <typename T>
	using ComPtr = Microsoft::WRL::ComPtr<T>;

	struct Mark {
		ComPtr<ID3D12CommandAllocator> allocator;
		const char *name = nullptr; // Null when it is not used.
		double submitted_ms = 0.0;
	};

	ComPtr<ID3D12CommandQueue> queue;
	ComPtr<ID3D12GraphicsCommandList> list;
	ComPtr<ID3D12QueryHeap> heap;
	ComPtr<ID3D12Resource> readback;
	ComPtr<ID3D12Fence> fence;
	Mark marks[MARKS];
	uint64_t next = 0;
	bool failed = false;

	bool create(ID3D12Device *p_device) {
		D3D12_QUERY_HEAP_DESC heap_desc = {};
		heap_desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
		heap_desc.Count = MARKS;
		D3D12_HEAP_PROPERTIES properties = {};
		properties.Type = D3D12_HEAP_TYPE_READBACK;
		D3D12_RESOURCE_DESC desc = {};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		desc.Width = MARKS * sizeof(uint64_t);
		desc.Height = desc.DepthOrArraySize = desc.MipLevels = 1;
		desc.SampleDesc.Count = 1;
		desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		if (FAILED(p_device->CreateQueryHeap(&heap_desc, IID_PPV_ARGS(&heap))) ||
				FAILED(p_device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))) ||
				FAILED(p_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
			return false;
		}
		for (Mark &mark : marks) {
			if (FAILED(p_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&mark.allocator)))) {
				return false;
			}
		}
		return SUCCEEDED(p_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, marks[0].allocator.Get(), nullptr, IID_PPV_ARGS(&list))) && SUCCEEDED(list->Close());
	}

public:
	static bool is_enabled() {
		static const bool enabled = std::getenv("SPEED_ATOM_TIMELINE") != nullptr;
		return enabled;
	}

	// In milliseconds of the clock of the CPU, 0 when it is not known.
	static double to_cpu_ms(ID3D12CommandQueue *p_queue, uint64_t p_ticks) {
		uint64_t gpu = 0, cpu = 0, frequency = 0;
		LARGE_INTEGER cpu_frequency;
		QueryPerformanceFrequency(&cpu_frequency);
		if (FAILED(p_queue->GetClockCalibration(&gpu, &cpu)) || FAILED(p_queue->GetTimestampFrequency(&frequency)) || frequency == 0) {
			return 0.0;
		}
		return double(cpu) * 1000.0 / double(cpu_frequency.QuadPart) + (double(p_ticks) - double(gpu)) * 1000.0 / double(frequency);
	}

	static double now_ms() {
		LARGE_INTEGER counter, frequency;
		QueryPerformanceCounter(&counter);
		QueryPerformanceFrequency(&frequency);
		return double(counter.QuadPart) * 1000.0 / double(frequency.QuadPart);
	}

	// Prints the mark when its place in the ring is used again. p_name must stay valid.
	void mark(ID3D12Device *p_device, ID3D12CommandQueue *p_queue, const char *p_name) {
		if (failed || !is_enabled()) {
			return;
		}
		if (!queue) {
			queue = p_queue;
			if (!create(p_device)) {
				failed = true;
				return;
			}
		}
		const uint32_t index = uint32_t(next % MARKS);
		Mark &mark = marks[index];
		if (mark.name) {
			if (fence->GetCompletedValue() < next + 1 - MARKS) {
				return; // The GPU is far behind.
			}
			uint64_t *ticks = nullptr;
			const D3D12_RANGE range = { index * sizeof(uint64_t), (index + 1) * sizeof(uint64_t) };
			if (SUCCEEDED(readback->Map(0, &range, reinterpret_cast<void **>(&ticks)))) {
				std::printf("TIMELINE %s cpu=%.3f gpu=%.3f\n", mark.name, mark.submitted_ms, to_cpu_ms(queue.Get(), ticks[index]));
				const D3D12_RANGE nothing = { 0, 0 };
				readback->Unmap(0, &nothing);
			}
		}
		if (FAILED(mark.allocator->Reset()) || FAILED(list->Reset(mark.allocator.Get(), nullptr))) {
			failed = true;
			return;
		}
		list->EndQuery(heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, index);
		list->ResolveQueryData(heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, index, 1, readback.Get(), index * sizeof(uint64_t));
		if (FAILED(list->Close())) {
			failed = true;
			return;
		}
		ID3D12CommandList *lists[] = { list.Get() };
		queue->ExecuteCommandLists(1, lists);
		mark.name = p_name;
		mark.submitted_ms = now_ms();
		next++;
		queue->Signal(fence.Get(), next);
	}
};
