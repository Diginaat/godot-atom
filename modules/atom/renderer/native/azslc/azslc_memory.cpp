// O3DE's compiler from AZSL to HLSL only needs memory from the rest of O3DE. This takes the place of O3DE's allocators.

#include <AzCore/std/allocator.h>

#include <malloc.h>
#include <new>

namespace AZStd
{
    allocator::pointer allocator::allocate(size_type byteSize, size_type alignment)
    {
        void* memory = _aligned_malloc(byteSize, alignment);
        if (!memory && byteSize > 0)
        {
            throw std::bad_alloc();
        }
        return memory;
    }

    void allocator::deallocate(pointer memory, size_type, size_type)
    {
        _aligned_free(memory);
    }
} // namespace AZStd
