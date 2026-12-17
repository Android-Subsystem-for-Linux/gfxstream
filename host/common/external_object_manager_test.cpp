// Copyright (C) 2026 The Android Open Source Project
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "gfxstream/host/external_object_manager.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

namespace {

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::abort();                                                      \
        }                                                                      \
    } while (0)

#ifndef _WIN32
int makePipeReadFd() {
    int fds[2] = {-1, -1};
    CHECK(pipe(fds) == 0);
    close(fds[1]);
    return fds[0];
}

bool isFdOpen(int fd) {
    errno = 0;
    return fcntl(fd, F_GETFD) != -1;
}

bool isFdClosed(int fd) {
    errno = 0;
    return fcntl(fd, F_GETFD) == -1 && errno == EBADF;
}
#endif

void testThreadLocalVirtioGpuCtxId() {
    using gfxstream::host::getCurrentVirtioGpuContextId;
    using gfxstream::host::setCurrentVirtioGpuContextId;

    CHECK(getCurrentVirtioGpuContextId() == 0);
    setCurrentVirtioGpuContextId(42);
    CHECK(getCurrentVirtioGpuContextId() == 42);

    uint32_t workerInitial = 999;
    uint32_t workerAfter = 0;
    std::thread worker([&]() {
        workerInitial = getCurrentVirtioGpuContextId();
        setCurrentVirtioGpuContextId(77);
        workerAfter = getCurrentVirtioGpuContextId();
        setCurrentVirtioGpuContextId(0);
    });
    worker.join();

    CHECK(workerInitial == 0);
    CHECK(workerAfter == 77);
    CHECK(getCurrentVirtioGpuContextId() == 42);
    setCurrentVirtioGpuContextId(0);
    CHECK(getCurrentVirtioGpuContextId() == 0);
}

void testReleaseAndContextBlobCleanup() {
    using gfxstream::host::ExternalHandleType;
    using gfxstream::host::ExternalObjectManager;

    ExternalObjectManager mgr;
    constexpr uint32_t kCtxA = 101;
    constexpr uint32_t kCtxB = 202;
    constexpr uint64_t kBlob1 = 0x4000000000000001ULL;
    constexpr uint64_t kBlob2 = 0x4000000000000002ULL;
    constexpr uint64_t kBlob3 = 0x4000000000000003ULL;

    mgr.addBlobDescriptorInfo(kCtxA, kBlob1, ExternalHandleType{0},
                              STREAM_HANDLE_TYPE_PLATFORM_AHB, MAP_CACHE_CACHED, std::nullopt);
    mgr.addBlobDescriptorInfo(kCtxA, kBlob2, ExternalHandleType{0},
                              STREAM_HANDLE_TYPE_PLATFORM_AHB, MAP_CACHE_CACHED, std::nullopt);
    mgr.addBlobDescriptorInfo(kCtxB, kBlob3, ExternalHandleType{0},
                              STREAM_HANDLE_TYPE_PLATFORM_AHB, MAP_CACHE_CACHED, std::nullopt);

    // Explicit release removes only the matching (ctx, blobId).
    CHECK(mgr.releaseBlobDescriptorInfo(kCtxA, kBlob1));
    CHECK(!mgr.releaseBlobDescriptorInfo(kCtxA, kBlob1));
    CHECK(!mgr.removeBlobDescriptorInfo(kCtxA, kBlob1).has_value());

    // Context teardown removes remaining blobs for kCtxA while leaving kCtxB intact.
    mgr.removeBlobDescriptorsForContext(kCtxA);
    CHECK(!mgr.removeBlobDescriptorInfo(kCtxA, kBlob2).has_value());
    CHECK(mgr.removeBlobDescriptorInfo(kCtxB, kBlob3).has_value());
    CHECK(!mgr.removeBlobDescriptorInfo(kCtxB, kBlob3).has_value());
}

#ifndef _WIN32
void testBlobDescriptorManagedFdLifecycle() {
    using gfxstream::host::ExternalObjectManager;

    ExternalObjectManager mgr;
    constexpr uint32_t kCtxA = 10;
    constexpr uint32_t kCtxB = 20;

    const int fdRelease = makePipeReadFd();
    const int fdTransfer = makePipeReadFd();
    const int fdCtxA = makePipeReadFd();
    const int fdCtxB = makePipeReadFd();
    CHECK(isFdOpen(fdRelease));
    CHECK(isFdOpen(fdTransfer));
    CHECK(isFdOpen(fdCtxA));
    CHECK(isFdOpen(fdCtxB));

    mgr.addBlobDescriptorInfo(kCtxA, 1, ManagedDescriptor(fdRelease), STREAM_HANDLE_TYPE_MEM_DMABUF,
                              MAP_CACHE_CACHED, std::nullopt);
    mgr.addBlobDescriptorInfo(kCtxA, 2, ManagedDescriptor(fdTransfer), STREAM_HANDLE_TYPE_MEM_SHM,
                              MAP_CACHE_WC, std::nullopt);
    mgr.addBlobDescriptorInfo(kCtxA, 3, ManagedDescriptor(fdCtxA), STREAM_HANDLE_TYPE_MEM_OPAQUE_FD,
                              MAP_CACHE_UNCACHED, std::nullopt);
    mgr.addBlobDescriptorInfo(kCtxB, 1, ManagedDescriptor(fdCtxB), STREAM_HANDLE_TYPE_MEM_DMABUF,
                              MAP_CACHE_CACHED, std::nullopt);

    // Explicit release must close the underlying ManagedDescriptor FD immediately.
    CHECK(mgr.releaseBlobDescriptorInfo(kCtxA, 1));
    CHECK(isFdClosed(fdRelease));
    CHECK(!mgr.releaseBlobDescriptorInfo(kCtxA, 1));

    // Removal transfers ownership: FD stays open until the returned object is destroyed.
    {
        auto removed = mgr.removeBlobDescriptorInfo(kCtxA, 2);
        CHECK(removed.has_value());
        CHECK(removed->descriptorInfo.streamHandleType == STREAM_HANDLE_TYPE_MEM_SHM);
        CHECK(removed->caching == MAP_CACHE_WC);
        CHECK(isFdOpen(fdTransfer));
    }
    CHECK(isFdClosed(fdTransfer));

    // Context teardown closes remaining kCtxA FDs while leaving kCtxB untouched.
    mgr.removeBlobDescriptorsForContext(kCtxA);
    CHECK(isFdClosed(fdCtxA));
    CHECK(isFdOpen(fdCtxB));
    CHECK(!mgr.removeBlobDescriptorInfo(kCtxA, 3).has_value());

    {
        auto removedB = mgr.removeBlobDescriptorInfo(kCtxB, 1);
        CHECK(removedB.has_value());
        CHECK(isFdOpen(fdCtxB));
    }
    CHECK(isFdClosed(fdCtxB));
}

void testSyncDescriptorLifecycleAndContextCleanup() {
    using gfxstream::host::ExternalObjectManager;

    ExternalObjectManager mgr;
    constexpr uint32_t kCtxA = 30;
    constexpr uint32_t kCtxB = 40;

    const int syncA1 = makePipeReadFd();
    const int syncA2 = makePipeReadFd();
    const int syncB1 = makePipeReadFd();

    mgr.addSyncDescriptorInfo(kCtxA, 100, ManagedDescriptor(syncA1),
                              STREAM_HANDLE_TYPE_SIGNAL_SYNC_FD);
    mgr.addSyncDescriptorInfo(kCtxA, 101, ManagedDescriptor(syncA2),
                              STREAM_HANDLE_TYPE_SIGNAL_SYNC_FD);
    mgr.addSyncDescriptorInfo(kCtxB, 100, ManagedDescriptor(syncB1),
                              STREAM_HANDLE_TYPE_SIGNAL_EVENT_FD);

    // Single-consumption remove preserves streamHandleType and keeps FD open until destruction.
    {
        auto removed = mgr.removeSyncDescriptorInfo(kCtxA, 100);
        CHECK(removed.has_value());
        CHECK(removed->streamHandleType == STREAM_HANDLE_TYPE_SIGNAL_SYNC_FD);
        CHECK(isFdOpen(syncA1));
    }
    CHECK(isFdClosed(syncA1));
    CHECK(!mgr.removeSyncDescriptorInfo(kCtxA, 100).has_value());

    // Context teardown closes unconsumed kCtxA sync FDs and preserves kCtxB.
    mgr.removeSyncDescriptorsForContext(kCtxA);
    CHECK(isFdClosed(syncA2));
    CHECK(isFdOpen(syncB1));
    CHECK(!mgr.removeSyncDescriptorInfo(kCtxA, 101).has_value());

    {
        auto removedB = mgr.removeSyncDescriptorInfo(kCtxB, 100);
        CHECK(removedB.has_value());
        CHECK(removedB->streamHandleType == STREAM_HANDLE_TYPE_SIGNAL_EVENT_FD);
        CHECK(isFdOpen(syncB1));
    }
    CHECK(isFdClosed(syncB1));
}
#endif

void testHostMemMappingsAndSymmetricKeyDisambiguation() {
    using gfxstream::host::ExternalObjectManager;

    ExternalObjectManager mgr;
    int sentinelA = 0;
    int sentinelB = 0;

    // Keys (1, 2) and (2, 1) collide under XOR pair_hash and must remain distinct.
    mgr.addMapping(1, 2, &sentinelA, MAP_CACHE_CACHED);
    mgr.addMapping(2, 1, &sentinelB, MAP_CACHE_WC);

    auto m1 = mgr.removeMapping(1, 2);
    CHECK(m1.has_value());
    CHECK(m1->addr == &sentinelA);
    CHECK(m1->caching == MAP_CACHE_CACHED);
    CHECK(!mgr.removeMapping(1, 2).has_value());

    auto m2 = mgr.removeMapping(2, 1);
    CHECK(m2.has_value());
    CHECK(m2->addr == &sentinelB);
    CHECK(m2->caching == MAP_CACHE_WC);
    CHECK(!mgr.removeMapping(2, 1).has_value());
}

void testExternalAhbResolverAndReleaseFenceCallbacks() {
    using gfxstream::host::ExternalAhbInfo;
    using gfxstream::host::ExternalObjectManager;

    ExternalObjectManager mgr;
    ExternalAhbInfo info{};

    // No resolver registered.
    CHECK(!mgr.resolveExternalAhb(7, &info));
    CHECK(!mgr.resolveExternalAhb(7, nullptr));

    struct ResolverState {
        ExternalObjectManager* mgr = nullptr;
        int calls = 0;
        uint32_t lastHandle = 0;
        int sentinel = 0;
    } resolverState{&mgr};

    auto resolver = [](void* opaque, uint32_t handle, ExternalAhbInfo* out) -> bool {
        auto* st = static_cast<ResolverState*>(opaque);
        ++st->calls;
        st->lastHandle = handle;
        // Reentrantly touch ExternalObjectManager to prove mMutex is not held across callback.
        st->mgr->addMapping(999, handle, &st->sentinel, MAP_CACHE_CACHED);
        auto mapped = st->mgr->removeMapping(999, handle);
        CHECK(mapped.has_value() && mapped->addr == &st->sentinel);

        out->ahb = &st->sentinel;
        out->width = 1920;
        out->height = 1080;
        out->drmFourcc = 0x3231564EU;  // NV12
        out->acquireFenceFd = 17;
        return true;
    };

    mgr.setExternalAhbResolver(resolver, &resolverState);
    // Null out pointer must short-circuit without invoking resolver.
    CHECK(!mgr.resolveExternalAhb(55, nullptr));
    CHECK(resolverState.calls == 0);

    CHECK(mgr.resolveExternalAhb(55, &info));
    CHECK(resolverState.calls == 1);
    CHECK(resolverState.lastHandle == 55);
    CHECK(info.ahb == &resolverState.sentinel);
    CHECK(info.width == 1920);
    CHECK(info.height == 1080);
    CHECK(info.drmFourcc == 0x3231564EU);
    CHECK(info.acquireFenceFd == 17);

    mgr.setExternalAhbResolver(nullptr, nullptr);
    CHECK(!mgr.resolveExternalAhb(55, &info));
    CHECK(resolverState.calls == 1);

#ifndef _WIN32
    // Unregistered release-fence callback must close valid FDs instead of leaking them.
    const int orphanFd = makePipeReadFd();
    CHECK(isFdOpen(orphanFd));
    mgr.notifyExternalAhbReleaseFence(88, orphanFd);
    CHECK(isFdClosed(orphanFd));

    struct ReleaseState {
        ExternalObjectManager* mgr = nullptr;
        int calls = 0;
        uint32_t lastHandle = 0;
        int lastFd = -1;
    } releaseState{&mgr};

    auto releaseCb = [](void* opaque, uint32_t handle, int fenceFd) {
        auto* st = static_cast<ReleaseState*>(opaque);
        ++st->calls;
        st->lastHandle = handle;
        st->lastFd = fenceFd;
        CHECK(isFdOpen(fenceFd));
        // Reentrantly clear callback to verify mMutex was released before dispatch.
        st->mgr->setExternalAhbReleaseFenceCallback(nullptr, nullptr);
        close(fenceFd);
    };

    mgr.setExternalAhbReleaseFenceCallback(releaseCb, &releaseState);
    // Negative FDs must be ignored without invoking callback.
    mgr.notifyExternalAhbReleaseFence(88, -1);
    CHECK(releaseState.calls == 0);

    const int deliveredFd = makePipeReadFd();
    mgr.notifyExternalAhbReleaseFence(88, deliveredFd);
    CHECK(releaseState.calls == 1);
    CHECK(releaseState.lastHandle == 88);
    CHECK(releaseState.lastFd == deliveredFd);
    CHECK(isFdClosed(deliveredFd));
#endif
}

#ifndef _WIN32
void testConcurrentBlobAndSyncOperations() {
    using gfxstream::host::ExternalObjectManager;

    ExternalObjectManager mgr;
    constexpr int kThreads = 4;
    constexpr uint64_t kItersPerThread = 64;
    std::vector<std::thread> workers;
    workers.reserve(kThreads);

    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&mgr, t]() {
            const uint32_t ctxId = static_cast<uint32_t>(1000 + t);
            for (uint64_t i = 0; i < kItersPerThread; ++i) {
                const int blobFd = makePipeReadFd();
                const int syncFd = makePipeReadFd();
                mgr.addBlobDescriptorInfo(ctxId, i, ManagedDescriptor(blobFd),
                                          STREAM_HANDLE_TYPE_MEM_DMABUF, MAP_CACHE_CACHED,
                                          std::nullopt);
                mgr.addSyncDescriptorInfo(ctxId, i, ManagedDescriptor(syncFd),
                                          STREAM_HANDLE_TYPE_SIGNAL_SYNC_FD);
                if ((i & 1ULL) == 0) {
                    CHECK(mgr.releaseBlobDescriptorInfo(ctxId, i));
                    CHECK(mgr.removeSyncDescriptorInfo(ctxId, i).has_value());
                }
            }
            mgr.removeBlobDescriptorsForContext(ctxId);
            mgr.removeSyncDescriptorsForContext(ctxId);
            for (uint64_t i = 0; i < kItersPerThread; ++i) {
                CHECK(!mgr.removeBlobDescriptorInfo(ctxId, i).has_value());
                CHECK(!mgr.removeSyncDescriptorInfo(ctxId, i).has_value());
            }
        });
    }

    for (auto& w : workers) {
        w.join();
    }
}
#endif

}  // namespace

int main() {
    testThreadLocalVirtioGpuCtxId();
    testReleaseAndContextBlobCleanup();
#ifndef _WIN32
    testBlobDescriptorManagedFdLifecycle();
    testSyncDescriptorLifecycleAndContextCleanup();
#endif
    testHostMemMappingsAndSymmetricKeyDisambiguation();
    testExternalAhbResolverAndReleaseFenceCallbacks();
#ifndef _WIN32
    testConcurrentBlobAndSyncOperations();
#endif
    return 0;
}
