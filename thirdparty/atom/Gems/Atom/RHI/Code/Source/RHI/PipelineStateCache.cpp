/*
 * Copyright (c) Contributors to the Open 3D Engine Project.
 * For complete copyright and license terms please see the LICENSE at the root of this distribution.
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 */

#include <Atom/RHI/PipelineStateCache.h>
#include <Atom/RHI/Factory.h>

#include <AzCore/Debug/Profiler.h>
#include <AzCore/std/algorithm.h>
#include <AzCore/std/smart_ptr/make_shared.h>
#include <AzCore/std/sort.h>
#include <AzCore/std/parallel/exponential_backoff.h>

namespace AZ::RHI
{
    namespace
    {
        // So that the threads stay free for what a starting game or a new area needs.
        constexpr uint32_t IdleFramesBeforeOnDemand = 60;
    }

    Ptr<PipelineStateCache> PipelineStateCache::Create(MultiDevice::DeviceMask deviceMask)
    {
        return aznew PipelineStateCache(deviceMask);
    }

    PipelineStateCache::PipelineStateCache(MultiDevice::DeviceMask deviceMask)
        : m_deviceMask{ deviceMask }
    {
    }

    PipelineStateCache::~PipelineStateCache()
    {
        {
            AZStd::lock_guard<AZStd::mutex> lock(m_backgroundMutex);
            m_stopBackgroundThreads = true;
            m_backgroundQueue.clear();
            m_frameQueue.clear();
            m_onDemandQueue.clear();
        }
        m_backgroundCondition.notify_all();
        m_frameQueueCondition.notify_all();
        for (AZStd::thread& thread : m_backgroundThreads)
        {
            thread.join();
        }
    }

    void PipelineStateCache::StartBackgroundThreads()
    {
        // The other half of the processor keeps the frames going.
        const unsigned int count = AZStd::max(1u, AZStd::thread::hardware_concurrency() / 2);
        AZStd::thread_desc description;
        description.m_name = "PipelineStateCache";
        description.m_priority = -1; // Below normal.
        for (unsigned int i = 0; i < count; ++i)
        {
            m_backgroundThreads.emplace_back(description, [this]() { CompileInBackground(); });
        }
        // A frame that waits has nothing else to do. The thread that waits also compiles.
        for (unsigned int i = count + 1; i < AZStd::thread::hardware_concurrency(); ++i)
        {
            m_backgroundThreads.emplace_back(description, [this]() { CompileForFrames(); });
        }
    }

    void PipelineStateCache::CompileForFrames()
    {
        AZStd::unique_lock<AZStd::mutex> lock(m_backgroundMutex);
        while (true)
        {
            m_frameQueueCondition.wait(lock, [this]() { return m_stopBackgroundThreads || !m_frameQueue.empty(); });
            if (m_stopBackgroundThreads)
            {
                return;
            }
            CompileNextForFrame(lock);
        }
    }

    void PipelineStateCache::CompileNextForFrame(AZStd::unique_lock<AZStd::mutex>& lock)
    {
        AZStd::shared_ptr<BackgroundCompile> compile = AZStd::move(m_frameQueue.front());
        m_frameQueue.pop_front();

        lock.unlock();
        Compile(*compile);
        compile.reset();
        lock.lock();

        if (--m_frameCompileCount == 0)
        {
            m_frameCondition.notify_all();
        }
    }

    void PipelineStateCache::CompileInBackground()
    {
        AZStd::unique_lock<AZStd::mutex> lock(m_backgroundMutex);
        while (true)
        {
            m_backgroundCondition.wait(
                lock,
                [this]()
                {
                    return m_stopBackgroundThreads || !m_frameQueue.empty() || !m_backgroundQueue.empty() || CanCompileOnDemand();
                });
            if (m_stopBackgroundThreads)
            {
                return;
            }
            const bool isOnDemand = m_frameQueue.empty() && m_backgroundQueue.empty();
            auto& queue = isOnDemand ? m_onDemandQueue : (m_frameQueue.empty() ? m_backgroundQueue : m_frameQueue);
            AZStd::shared_ptr<BackgroundCompile> compile = AZStd::move(queue.front());
            queue.pop_front();
            if (isOnDemand)
            {
                m_onDemandCompile = compile;
            }

            lock.unlock();
            Compile(*compile);
            lock.lock();

            if (isOnDemand)
            {
                m_onDemandCompile.reset();
            }
            if (compile->m_isForFrame)
            {
                --m_frameCompileCount;
            }
            // A request during recording waits for one pipeline state, and a frame for all.
            if (isOnDemand || m_frameCompileCount == 0)
            {
                m_frameCondition.notify_all();
            }
        }
    }

    bool PipelineStateCache::CanCompileOnDemand() const
    {
        // One at a time, as the game is running.
        return !m_onDemandQueue.empty() && !m_onDemandCompile && m_idleFrameCount >= IdleFramesBeforeOnDemand;
    }

    void PipelineStateCache::Compile(BackgroundCompile& compile)
    {
        AZStd::visit(
            [this, &compile](const auto& descriptor)
            {
                // Without a pipeline library, as those belong to one thread.
                [[maybe_unused]] const ResultCode resultCode = compile.m_pipelineState->Init(m_deviceMask, descriptor, nullptr);
                AZ_Error(
                    "PipelineStateCache",
                    resultCode == ResultCode::Success,
                    "Failed to compile pipeline state. It will remain in an initialized state.");
            },
            compile.m_entry.m_pipelineStateDescriptorVariant);
        compile.m_pipelineState->SetName(compile.m_name);
        compile.m_pipelineState->m_isOnDemand = false;
        compile.m_isDone = true;
    }

    void PipelineStateCache::CompileRequestedPipelineState(const PipelineState& pipelineState)
    {
        AZStd::unique_lock<AZStd::mutex> lock(m_backgroundMutex);
        m_idleFrameCount = 0;
        const auto found = AZStd::find_if(
            m_onDemandQueue.begin(), m_onDemandQueue.end(),
            [&pipelineState](const AZStd::shared_ptr<BackgroundCompile>& compile)
            {
                return compile->m_pipelineState.get() == &pipelineState;
            });
        if (found != m_onDemandQueue.end())
        {
            AZStd::shared_ptr<BackgroundCompile> compile = *found;
            m_onDemandQueue.erase(found);
            if (m_isRecording)
            {
                lock.unlock();
                Compile(*compile);
                lock.lock();
                // Another thread can record the same pipeline state.
                m_frameCondition.notify_all();
                return;
            }
            compile->m_isForFrame = true;
            ++m_frameCompileCount;
            m_frameQueue.push_back(AZStd::move(compile));
            m_backgroundCondition.notify_one();
            m_frameQueueCondition.notify_one();
            return;
        }

        if (m_isRecording)
        {
            m_frameCondition.wait(lock, [&pipelineState]() { return !pipelineState.m_isOnDemand; });
        }
        else if (m_onDemandCompile && m_onDemandCompile->m_pipelineState.get() == &pipelineState && !m_onDemandCompile->m_isForFrame)
        {
            m_onDemandCompile->m_isForFrame = true;
            ++m_frameCompileCount;
        }
    }

    void PipelineStateCache::SetCompilingInParallel(bool isEnabled)
    {
        m_isCompilingInParallel = isEnabled;
    }

    void PipelineStateCache::WaitForPipelineStates()
    {
        AZStd::unique_lock<AZStd::mutex> lock(m_backgroundMutex);
        while (!m_frameQueue.empty())
        {
            CompileNextForFrame(lock);
        }
        m_frameCondition.wait(lock, [this]() { return m_frameCompileCount == 0; });
    }

    void PipelineStateCache::PrepareForRecording()
    {
        m_isRecording = true;
        WaitForPipelineStates();
    }

    void PipelineStateCache::ValidateCacheIntegrity() const
    {
#if defined(AZ_ENABLE_TRACING)
        for (size_t i = 0; i < m_globalLibrarySet.size(); ++i)
        {
            const GlobalLibraryEntry& globalLibraryEntry = m_globalLibrarySet[i];
            const PipelineStateSet& readOnlyCache = globalLibraryEntry.m_readOnlyCache;
            AZ_Assert(globalLibraryEntry.m_pendingCompileCount == 0, "Compiles are pending for pipeline library");
            AZ_Assert(globalLibraryEntry.m_pendingCache.empty(), "Pending cache is not empty.");

            if (!m_globalLibraryActiveBits[i])
            {
                AZ_Assert(readOnlyCache.empty(), "Inactive library has pipeline states in its global entry.");
            }

#if defined(AZ_DEBUG_BUILD)
            // the PipelineStateSet is expensive to duplicate, only do this in debug.
            PipelineStateSet readOnlyCacheCopy = readOnlyCache;
            AZ_Assert(AZStd::unique(readOnlyCacheCopy.begin(), readOnlyCacheCopy.end()) == readOnlyCacheCopy.end(),
                "'%d' Duplicates existed in the read-only cache!", readOnlyCache.size() - readOnlyCacheCopy.size());
#endif
        }

        m_threadLibrarySet.ForEach([this](const ThreadLibrarySet& threadLibrarySet)
        {
            const size_t libraryCount = m_globalLibrarySet.size();

            for (size_t i = 0; i < libraryCount; ++i)
            {
                const ThreadLibraryEntry& threadLibraryEntry = threadLibrarySet[i];

                if (!m_globalLibraryActiveBits[i])
                {
                    AZ_Assert(!threadLibraryEntry.m_library, "Inactive library has a valid RHI::PipelineLibrary instance.");
                }

                AZ_Assert(threadLibraryEntry.m_threadLocalCache.empty(), "Thread library should not have any items in its local cache.");
            }
        });
#endif
    }

    void PipelineStateCache::Reset()
    {
        AZStd::unique_lock<AZStd::shared_mutex> lock(m_mutex);

        for (size_t i = 0; i < m_globalLibrarySet.size(); ++i)
        {
            if (m_globalLibraryActiveBits[i])
            {
                ResetLibraryImpl(PipelineLibraryHandle(i));
            }
        }
    }

    PipelineLibraryHandle PipelineStateCache::CreateLibrary(
        const AZStd::unordered_map<int, ConstPtr<RHI::PipelineLibraryData>>& serializedData, const AZStd::unordered_map<int, AZStd::string>& filePaths)
    {
        AZStd::unique_lock<AZStd::shared_mutex> lock(m_mutex);

        PipelineLibraryHandle handle;
        if (!m_libraryFreeList.empty())
        {
            handle = m_libraryFreeList.back();
            m_libraryFreeList.pop_back();
        }
        else
        {
            if (m_globalLibrarySet.size() == LibraryCountMax)
            {
                AZ_Error(
                    "PipelineStateCache",
                    false,
                    "Exceeded maximum number of allowed pipeline libraries in "
                    "cache. You must update LibraryCountMax to add more.");
                return {};
            }

            handle = PipelineLibraryHandle(m_globalLibrarySet.size());
            m_globalLibrarySet.emplace_back();
        }

        AZ_Assert(m_globalLibraryActiveBits[handle.GetIndex()] == false, "Attempted to allocate active library entry!");
        m_globalLibraryActiveBits[handle.GetIndex()] = true;

        GlobalLibraryEntry& libraryEntry = m_globalLibrarySet[handle.GetIndex()];
        libraryEntry.m_pipelineLibraryDescriptor.Init(m_deviceMask, serializedData, filePaths);
        AZ_Assert(libraryEntry.m_readOnlyCache.empty() && libraryEntry.m_pendingCache.empty(), "Library entry has entries in its caches!");

        return handle;
    }

    void PipelineStateCache::ReleaseLibrary(PipelineLibraryHandle handle)
    {
        if (handle.IsValid())
        {
            AZStd::unique_lock<AZStd::shared_mutex> lock(m_mutex);
            AZ_Assert(m_globalLibraryActiveBits[handle.GetIndex()], "Releasing a library that is no longer valid.");

            ResetLibraryImpl(handle);

            GlobalLibraryEntry& libraryEntry = m_globalLibrarySet[handle.GetIndex()];
            libraryEntry.m_readOnlyCache.clear();
            libraryEntry.m_pipelineLibraryDescriptor.Init(m_deviceMask, {}, {});

            m_globalLibraryActiveBits[handle.GetIndex()] = false;
            m_libraryFreeList.push_back(handle);
        }
    }

    void PipelineStateCache::ResetLibrary(PipelineLibraryHandle handle)
    {
        if (handle.IsValid())
        {
            AZStd::unique_lock<AZStd::shared_mutex> lock(m_mutex);
            ResetLibraryImpl(handle);
        }
    }

    void PipelineStateCache::ResetLibraryImpl(PipelineLibraryHandle handle)
    {
        m_threadLibrarySet.ForEach(
            [handle](ThreadLibrarySet& librarySet)
            {
                ThreadLibraryEntry& libraryEntry = librarySet[handle.GetIndex()];
                libraryEntry.m_library = nullptr;
                libraryEntry.m_threadLocalCache.clear();
            });

        GlobalLibraryEntry& libraryEntry = m_globalLibrarySet[handle.GetIndex()];

        AZ_Assert(libraryEntry.m_pendingCompileCount == 0, "Reseting library while compiles are still pending!");
        libraryEntry.m_readOnlyCache.clear();
        libraryEntry.m_pendingCacheMutex.lock();
        libraryEntry.m_pendingCache.clear();
        libraryEntry.m_backgroundCompiles.clear();
        libraryEntry.m_pendingCacheMutex.unlock();
    }

    Ptr<PipelineLibrary> PipelineStateCache::GetMergedLibrary(PipelineLibraryHandle handle) const
    {
        if (handle.IsNull())
        {
            return nullptr;
        }

        AZStd::unique_lock<AZStd::shared_mutex> lock(m_mutex);
        const GlobalLibraryEntry& entry = m_globalLibrarySet[handle.GetIndex()];

        //! Each thread has its own PipelineLibrary instance. To produce the final serialized data, we
        //! coalesce data from each individual library by merging the thread-local ones into a single
        //! global (temporary) library. The data is then extracted from this global library and returned.
        //! This operation is designed to happen once at application shutdown; certainly not every frame.
        AZStd::vector<const PipelineLibrary*> threadLibraries;
        m_threadLibrarySet.ForEach(
            [handle, &threadLibraries](const ThreadLibrarySet& threadLibrarySet)
            {
                const ThreadLibraryEntry& threadLibraryEntry = threadLibrarySet[handle.GetIndex()];

                // Skip libraries that failed to initialize.
                if (threadLibraryEntry.m_library && threadLibraryEntry.m_library->IsInitialized())
                {
                    threadLibraries.push_back(threadLibraryEntry.m_library.get());
                }
            });

        bool doesPSODataExist{ false };

        for (auto& [deviceIndex, devicePipelineLibraryDescriptor] : entry.m_pipelineLibraryDescriptor.m_devicePipelineLibraryDescriptors)
        {
            doesPSODataExist |= devicePipelineLibraryDescriptor.m_serializedData.get() != nullptr;
        }

        for (const RHI::PipelineLibrary* libraryBase : threadLibraries)
        {
            const PipelineLibrary* library = static_cast<const PipelineLibrary*>(libraryBase);
            doesPSODataExist |= library->IsMergeRequired();
        }

        if (doesPSODataExist)
        {
            Ptr<PipelineLibrary> pipelineLibrary = aznew PipelineLibrary;
            ResultCode resultCode = pipelineLibrary->Init(m_deviceMask, entry.m_pipelineLibraryDescriptor);

            if (resultCode == ResultCode::Success)
            {
                resultCode = pipelineLibrary->MergeInto(threadLibraries);

                if (resultCode == ResultCode::Success)
                {
                    return pipelineLibrary;
                }
            }
        }

        return nullptr;
    }

    void PipelineStateCache::Compact()
    {
        AZ_PROFILE_SCOPE(RHI, "PipelineStateCache: Compact");
        m_isRecording = false;
        {
            AZStd::lock_guard<AZStd::mutex> backgroundLock(m_backgroundMutex);
            if (m_idleFrameCount < IdleFramesBeforeOnDemand && ++m_idleFrameCount == IdleFramesBeforeOnDemand)
            {
                m_backgroundCondition.notify_one();
            }
        }
        AZStd::unique_lock<AZStd::shared_mutex> lock(m_mutex);

        // Merge the pending cache into the read-only cache.
        bool hasCompiledPipelineStates = false;
        for (size_t i = 0; i < m_globalLibrarySet.size(); ++i)
        {
            GlobalLibraryEntry& globalLibraryEntry = m_globalLibrarySet[i];

            AZStd::erase_if(
                globalLibraryEntry.m_backgroundCompiles,
                [&globalLibraryEntry](const AZStd::shared_ptr<BackgroundCompile>& compile)
                {
                    if (!compile->m_isDone)
                    {
                        return false;
                    }
                    // This does nothing when somebody could not wait and compiled the same one.
                    InsertPipelineState(globalLibraryEntry.m_pendingCache, compile->m_entry);
                    return true;
                });

            // Skip inactive libraries and ones that didn't compile anything this cycle.
            if (m_globalLibraryActiveBits[i] && !globalLibraryEntry.m_pendingCache.empty())
            {
                hasCompiledPipelineStates = true;

                // Allocate a temporary staging set, perform the merge, and then move it back into the read-only cache.
                PipelineStateSet mergeResult;
                mergeResult.reserve(globalLibraryEntry.m_readOnlyCache.size() + globalLibraryEntry.m_pendingCache.size());

                AZStd::merge(
                    globalLibraryEntry.m_readOnlyCache.begin(), globalLibraryEntry.m_readOnlyCache.end(),
                    globalLibraryEntry.m_pendingCache.begin(), globalLibraryEntry.m_pendingCache.end(),
                    AZStd::inserter(mergeResult, mergeResult.begin()));

                globalLibraryEntry.m_readOnlyCache.swap(mergeResult);
                globalLibraryEntry.m_pendingCache.clear();
            }
        }

        // If we had compilation events, then the thread-local caches are not empty and need to be cleared.
        if (hasCompiledPipelineStates)
        {
            const size_t libraryCount = m_globalLibrarySet.size();

            m_threadLibrarySet.ForEach([this, libraryCount](ThreadLibrarySet& threadLibrarySet)
            {
                for (size_t i = 0; i < libraryCount; ++i)
                {
                    if (m_globalLibraryActiveBits[i])
                    {
                        threadLibrarySet[i].m_threadLocalCache.clear();
                    }
                }
            });
        }

        ValidateCacheIntegrity();
    }

    const PipelineState* PipelineStateCache::FindPipelineState(
        const PipelineStateSet& pipelineStateSet, const PipelineStateDescriptor& descriptor)
    {
        auto pipelineStateIt = pipelineStateSet.find(PipelineStateEntry(descriptor.GetHash(), nullptr, descriptor));
        if (pipelineStateIt != pipelineStateSet.end())
        {
            return pipelineStateIt->m_pipelineState.get();
        }
        return nullptr;
    }

    bool PipelineStateCache::InsertPipelineState(PipelineStateSet& pipelineStateSet, PipelineStateEntry pipelineStateEntry)
    {
        auto ret = pipelineStateSet.insert(pipelineStateEntry);
        return ret.second;
    }

    const PipelineState* PipelineStateCache::AcquirePipelineState(
        PipelineLibraryHandle handle, const PipelineStateDescriptor& descriptor, const AZ::Name& name /*= AZ::Name()*/)
    {
        const PipelineState* pipelineState = AcquirePipelineStateInternal(handle, descriptor, name, false);
        // It can be known already as one that is compiled on demand.
        RequestPipelineState(pipelineState);
        return pipelineState;
    }

    const PipelineState* PipelineStateCache::AcquirePipelineStateOnDemand(
        PipelineLibraryHandle handle, const PipelineStateDescriptor& descriptor, const AZ::Name& name /*= AZ::Name()*/)
    {
        return AcquirePipelineStateInternal(handle, descriptor, name, true);
    }

    const PipelineState* PipelineStateCache::AcquirePipelineStateInternal(
        PipelineLibraryHandle handle, const PipelineStateDescriptor& descriptor, const AZ::Name& name, bool isOnDemand)
    {
        if (handle.IsNull())
        {
            return nullptr;
        }

        AZStd::shared_lock<AZStd::shared_mutex> lock(m_mutex);

        GlobalLibraryEntry& globalLibraryEntry = m_globalLibrarySet[handle.GetIndex()];
        PipelineStateHash pipelineStateHash = descriptor.GetHash();

        // Search the read-only cache first.
        if (const PipelineState* pipelineState = FindPipelineState(globalLibraryEntry.m_readOnlyCache, descriptor))
        {
            return pipelineState;
        }

        // Search the thread-local cache next.
        {
            ThreadLibrarySet& threadLibrarySet = m_threadLibrarySet.GetStorage();
            ThreadLibraryEntry& threadLibraryEntry = threadLibrarySet[handle.GetIndex()];
            PipelineStateSet& threadLocalCache = threadLibraryEntry.m_threadLocalCache;

            if (const PipelineState* pipelineState = FindPipelineState(threadLocalCache, descriptor))
            {
                return pipelineState;
            }

            // No entry in the thread-local set. Request a pipeline state from the pending cache and add
            // it to the thread-local cache to reduce contention on the pending cache.
            {
                // Lazy-init the library on first access.
                if (!threadLibraryEntry.m_library)
                {
                    Ptr<PipelineLibrary> pipelineLibrary = aznew PipelineLibrary;
                    RHI::ResultCode resultCode = pipelineLibrary->Init(m_deviceMask, globalLibraryEntry.m_pipelineLibraryDescriptor);
                    if (resultCode != RHI::ResultCode::Success)
                    {
                        AZ_Warning(
                            "PipelineStateCache",
                            false,
                            "Failed to initialize pipeline library. PipelineLibrary usage is disabled.");
                    }

                    // We store a valid pointer even if initialization failed, to avoid attempting
                    // to re-create it with every access.
                    threadLibraryEntry.m_library = AZStd::move(pipelineLibrary);
                }

                ConstPtr<PipelineState> pipelineState =
                    CompilePipelineState(globalLibraryEntry, threadLibraryEntry, descriptor, pipelineStateHash, name, isOnDemand);

                [[maybe_unused]] bool success =
                    InsertPipelineState(threadLocalCache, PipelineStateEntry(pipelineStateHash, pipelineState, descriptor));
                AZ_Assert(success, "PipelineStateEntry already exists in the thread cache.");

                return pipelineState.get();
            }
        }
    }

    const PipelineState* PipelineStateCache::AcquirePipelineStateInBackground(
        PipelineLibraryHandle handle, const PipelineStateDescriptor& descriptor, const AZ::Name& name /*= AZ::Name()*/)
    {
        if (handle.IsNull())
        {
            return nullptr;
        }

        AZStd::shared_lock<AZStd::shared_mutex> lock(m_mutex);
        GlobalLibraryEntry& globalLibraryEntry = m_globalLibrarySet[handle.GetIndex()];
        if (const PipelineState* pipelineState = FindPipelineState(globalLibraryEntry.m_readOnlyCache, descriptor))
        {
            RequestPipelineState(pipelineState);
            return pipelineState;
        }

        AZStd::shared_ptr<BackgroundCompile> compile;
        {
            AZStd::lock_guard<AZStd::mutex> pendingLock(globalLibraryEntry.m_pendingCacheMutex);
            if (const PipelineState* pipelineState = FindPipelineState(globalLibraryEntry.m_pendingCache, descriptor))
            {
                RequestPipelineState(pipelineState);
                return pipelineState;
            }
            Ptr<PipelineState> pipelineState = aznew PipelineState;
            PipelineStateEntry entry(descriptor.GetHash(), pipelineState, descriptor);
            for (const AZStd::shared_ptr<BackgroundCompile>& known : globalLibraryEntry.m_backgroundCompiles)
            {
                if (known->m_entry.m_hash == entry.m_hash && known->m_entry == entry)
                {
                    return nullptr;
                }
            }
            pipelineState->PreInitialize(m_deviceMask);
            compile = AZStd::make_shared<BackgroundCompile>(AZStd::move(entry), AZStd::move(pipelineState), name);
            globalLibraryEntry.m_backgroundCompiles.push_back(compile);
        }
        {
            AZStd::lock_guard<AZStd::mutex> queueLock(m_backgroundMutex);
            if (m_backgroundThreads.empty())
            {
                StartBackgroundThreads();
            }
            m_idleFrameCount = 0;
            m_backgroundQueue.push_back(AZStd::move(compile));
        }
        m_backgroundCondition.notify_one();
        return nullptr;
    }

    ConstPtr<PipelineState> PipelineStateCache::CompilePipelineState(
        GlobalLibraryEntry& globalLibraryEntry,
        ThreadLibraryEntry& threadLibraryEntry,
        const PipelineStateDescriptor& descriptor,
        PipelineStateHash pipelineStateHash,
        const AZ::Name& name,
        bool isOnDemand)
    {
        Ptr<PipelineState> pipelineState;
        isOnDemand = isOnDemand && m_isCompilingInParallel;

        PipelineStateSet& pendingCache = globalLibraryEntry.m_pendingCache;

        {
            AZStd::lock_guard<AZStd::mutex> lock(globalLibraryEntry.m_pendingCacheMutex);

            // Another thread may have started compiling this pipeline state. Check the pending cache.
            if (const PipelineState* pipeline = FindPipelineState(pendingCache, descriptor))
            {
                return pipeline;
            }

            // We need to create and insert the pipeline state into the locked cache. Create the pipeline state
            // but don't initialize it yet. We can safely allocate the 'empty' instance and cache it.
            pipelineState = aznew PipelineState;

            pipelineState->PreInitialize(m_deviceMask);
            pipelineState->m_isOnDemand = isOnDemand;

            [[maybe_unused]] bool success =
                InsertPipelineState(pendingCache, PipelineStateEntry(pipelineStateHash, pipelineState, descriptor));
            AZ_Assert(success, "PipelineStateEntry already exists in the pending cache.");
        }

        if (isOnDemand || (m_isCompilingInParallel && !m_isRecording))
        {
            auto compile = AZStd::make_shared<BackgroundCompile>(
                PipelineStateEntry(pipelineStateHash, pipelineState, descriptor), pipelineState, name);
            {
                AZStd::lock_guard<AZStd::mutex> lock(m_backgroundMutex);
                if (m_backgroundThreads.empty())
                {
                    StartBackgroundThreads();
                }
                m_idleFrameCount = 0;
                if (isOnDemand)
                {
                    m_onDemandQueue.push_back(AZStd::move(compile));
                    return pipelineState;
                }
                compile->m_isForFrame = true;
                ++m_frameCompileCount;
                m_frameQueue.push_back(AZStd::move(compile));
            }
            m_backgroundCondition.notify_one();
            m_frameQueueCondition.notify_one();
            return pipelineState;
        }

        [[maybe_unused]] ResultCode resultCode = ResultCode::InvalidArgument;

        // Increment the pending compile count on the global entry, which tracks how many pipeline states
        // are currently being compiled across all threads.
        if (Validation::IsEnabled())
        {
            ++globalLibraryEntry.m_pendingCompileCount;
        }

        // If the pipeline library failed to initialize, then we don't use it.
        PipelineLibrary* pipelineLibrary = threadLibraryEntry.m_library.get();
        if (!pipelineLibrary->IsInitialized())
        {
            pipelineLibrary = nullptr;
        }

        // We no longer have the lock, but we own compilation of the pipeline state. Use the
        // thread-local library to perform compilation without blocking other threads.
        resultCode = pipelineState->Init(m_deviceMask, descriptor, pipelineLibrary);

        pipelineState->SetName(name);

        if (Validation::IsEnabled())
        {
            --globalLibraryEntry.m_pendingCompileCount;
        }

        // NOTE: We can't return null on a failure, since other threads will return the entry without compiling
        // it. Instead, the pipeline state remains uninitialized.

        AZ_Error(
            "PipelineStateCache",
            resultCode == ResultCode::Success,
            "Failed to compile pipeline state. It will remain in an initialized state.");
        return AZStd::move(pipelineState);
    }

    PipelineStateEntry::PipelineStateEntry(
        PipelineStateHash hash, ConstPtr<PipelineState> pipelineState, const PipelineStateDescriptor& descriptor)
        : m_hash{ hash }
        , m_pipelineState{ AZStd::move(pipelineState) }
    {
        switch (descriptor.GetType())
        {
        case PipelineStateType::Dispatch:
            m_pipelineStateDescriptorVariant = static_cast<const AZ::RHI::PipelineStateDescriptorForDispatch&>(descriptor);
            break;

        case PipelineStateType::Draw:
            m_pipelineStateDescriptorVariant = static_cast<const AZ::RHI::PipelineStateDescriptorForDraw&>(descriptor);
            break;

        case PipelineStateType::RayTracing:
            m_pipelineStateDescriptorVariant = static_cast<const AZ::RHI::PipelineStateDescriptorForRayTracing&>(descriptor);
            break;
        }
    }

    bool PipelineStateEntry::operator == (const PipelineStateEntry& rhs) const
    {
        if(AZStd::get_if<AZ::RHI::PipelineStateDescriptorForDispatch>(&rhs.m_pipelineStateDescriptorVariant) &&
            AZStd::get_if<AZ::RHI::PipelineStateDescriptorForDispatch>(&m_pipelineStateDescriptorVariant))
        {
            const AZ::RHI::PipelineStateDescriptorForDispatch& lhsDesc = AZStd::get<PipelineStateDescriptorForDispatch>(m_pipelineStateDescriptorVariant);
            const AZ::RHI::PipelineStateDescriptorForDispatch& rhsDesc = AZStd::get<PipelineStateDescriptorForDispatch>(rhs.m_pipelineStateDescriptorVariant);

            return lhsDesc == rhsDesc;
        }
        else if(AZStd::get_if<AZ::RHI::PipelineStateDescriptorForDraw>(&rhs.m_pipelineStateDescriptorVariant) &&
            AZStd::get_if<AZ::RHI::PipelineStateDescriptorForDraw>(&m_pipelineStateDescriptorVariant))
        {
            const AZ::RHI::PipelineStateDescriptorForDraw& lhsDesc = AZStd::get<PipelineStateDescriptorForDraw>(m_pipelineStateDescriptorVariant);
            const AZ::RHI::PipelineStateDescriptorForDraw& rhsDesc = AZStd::get<PipelineStateDescriptorForDraw>(rhs.m_pipelineStateDescriptorVariant);

            return lhsDesc == rhsDesc;
        }
        else if(AZStd::get_if<AZ::RHI::PipelineStateDescriptorForRayTracing>(&rhs.m_pipelineStateDescriptorVariant) &&
            AZStd::get_if<AZ::RHI::PipelineStateDescriptorForRayTracing>(&m_pipelineStateDescriptorVariant))
        {
            const AZ::RHI::PipelineStateDescriptorForRayTracing& lhsDesc = AZStd::get<PipelineStateDescriptorForRayTracing>(m_pipelineStateDescriptorVariant);
            const AZ::RHI::PipelineStateDescriptorForRayTracing& rhsDesc = AZStd::get<PipelineStateDescriptorForRayTracing>(rhs.m_pipelineStateDescriptorVariant);

            return lhsDesc == rhsDesc;
        }

        return false;
    }
}
