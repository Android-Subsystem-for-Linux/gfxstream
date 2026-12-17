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

#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::abort();                                                      \
        }                                                                      \
    } while (0)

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

}  // namespace

int main() {
    testThreadLocalVirtioGpuCtxId();
    testReleaseAndContextBlobCleanup();
    return 0;
}
