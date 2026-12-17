// Copyright 2026 The Android Open Source Project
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

#include "gfxstream/guest/GLSharedGroup.h"
#include "gfxstream/guest/SharedGroupThreadTracker.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

#ifndef GL_DYNAMIC_STORAGE_BIT_EXT
#define GL_DYNAMIC_STORAGE_BIT_EXT 0x0100
#endif
#ifndef GL_MAP_WRITE_BIT
#define GL_MAP_WRITE_BIT 0x0002
#endif
#ifndef GL_MAP_PERSISTENT_BIT_EXT
#define GL_MAP_PERSISTENT_BIT_EXT 0x0040
#endif
#ifndef GL_SAMPLER_EXTERNAL_OES
#define GL_SAMPLER_EXTERNAL_OES 0x8D66
#endif

namespace {

void expect(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::exit(1);
    }
}

class FakeExternalBlobMapping final : public gfxstream::guest::ExternalBlobMapping {
   public:
    FakeExternalBlobMapping(size_t size, std::atomic<int>* liveCount)
        : m_bytes(size, 0xAB), m_liveCount(liveCount) {
        if (m_liveCount) {
            m_liveCount->fetch_add(1, std::memory_order_relaxed);
        }
    }

    ~FakeExternalBlobMapping() override {
        if (m_liveCount) {
            m_liveCount->fetch_sub(1, std::memory_order_relaxed);
        }
    }

    void* ptr() const override {
        return m_bytes.empty() ? nullptr : const_cast<uint8_t*>(m_bytes.data());
    }

    size_t size() const override { return m_bytes.size(); }

   private:
    std::vector<uint8_t> m_bytes;
    std::atomic<int>* m_liveCount;
};

void testSingleThreadStaysFastPath() {
    gfxstream::guest::SharedGroupThreadTracker tracker;
    expect(!tracker.isMultiThreaded(), "fresh shared group must start single-threaded");
    tracker.noteThread(1001);
    expect(!tracker.isMultiThreaded(), "first owner thread must remain single-threaded");
    tracker.noteThread(1001);
    tracker.noteThread(1001);
    expect(!tracker.isMultiThreaded(), "repeated calls from same owner thread stay single-threaded");
}

void testZeroThreadIdNormalizedToNonZeroTag() {
    gfxstream::guest::SharedGroupThreadTracker tracker;
    tracker.noteThread(0);
    expect(!tracker.isMultiThreaded(), "thread id 0 must claim ownership without false multi-thread");
    tracker.noteThread(0);
    expect(!tracker.isMultiThreaded(), "repeated thread id 0 stays single-threaded");
    tracker.noteThread(2);
    expect(tracker.isMultiThreaded(), "distinct second thread must flip multi-threaded flag");
}

void testSecondThreadPermanentlyEnablesSyncFallback() {
    gfxstream::guest::GLSharedGroup group;
    group.noteThread(42);
    expect(!group.isMultiThreaded(), "owner thread 42 should stay single-threaded");
    group.noteThread(99);
    expect(group.isMultiThreaded(), "second thread 99 must flip multi-threaded flag");
    group.noteThread(42);
    expect(group.isMultiThreaded(), "returning to owner thread must keep multi-threaded sticky");
}

void testConcurrentThreadsFlipFlag() {
    gfxstream::guest::SharedGroupThreadTracker tracker;
    std::thread t1([&]() {
        for (int i = 0; i < 1000; ++i) {
            tracker.noteThread(10);
        }
    });
    std::thread t2([&]() {
        for (int i = 0; i < 1000; ++i) {
            tracker.noteThread(20);
        }
    });
    t1.join();
    t2.join();
    expect(tracker.isMultiThreaded(), "concurrent access from two threads must set multi-threaded");
}

void testExternalBufferStorageAndFailureGuard() {
    using gfxstream::guest::BufferData;
    using gfxstream::guest::GLSharedGroup;

    GLSharedGroup group;
    std::atomic<int> liveMappings{0};
    constexpr GLbitfield kFlags =
        GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT_EXT | GL_DYNAMIC_STORAGE_BIT_EXT;

    auto mapping = std::make_shared<FakeExternalBlobMapping>(64, &liveMappings);
    void* expectedPtr = mapping->ptr();
    expect(liveMappings.load() == 1, "expected 1 live fake mapping");

    group.setExternalBufferStorage(10, 64, kFlags, mapping);
    mapping.reset();
    expect(liveMappings.load() == 1, "GLSharedGroup must retain ExternalBlobMapping");

    BufferData* buf = group.getBufferData(10);
    expect(buf != nullptr, "external buffer 10 must exist");
    expect(buf->m_immutable, "external buffer 10 must be immutable");
    expect(buf->m_storageFlags == kFlags, "external buffer 10 must preserve storage flags");
    expect(buf->m_size == 64, "external buffer 10 must preserve size");
    expect(buf->isExternalPersistent(), "external buffer 10 must report external persistent");
    expect(buf->externalPtr() == expectedPtr, "externalPtr must match backing mapping");
    expect(buf->dataPtr() == expectedPtr, "dataPtr must match backing mapping");
    expect(buf->m_fixedBuffer.empty(), "external buffer must not allocate shadow buffer");

    // Failed mapHostBlob guard: null mapping or undersized mapping must remain immutable with
    // size 0 and null dataPtr so no guest path can dereference unbacked storage.
    group.setExternalBufferStorage(11, 0, kFlags, nullptr);
    BufferData* failedBuf = group.getBufferData(11);
    expect(failedBuf != nullptr, "failed external buffer 11 must still track immutability");
    expect(failedBuf->m_immutable, "failed external buffer 11 must be immutable");
    expect(failedBuf->m_size == 0, "failed external buffer 11 must leave m_size at 0");
    expect(!failedBuf->isExternalPersistent(), "failed buffer 11 must not report persistent");
    expect(failedBuf->dataPtr() == nullptr, "failed buffer 11 dataPtr must be null");

    auto smallMapping = std::make_shared<FakeExternalBlobMapping>(32, &liveMappings);
    group.setExternalBufferStorage(12, 64, kFlags, smallMapping);
    smallMapping.reset();
    BufferData* undersizedBuf = group.getBufferData(12);
    expect(undersizedBuf != nullptr, "undersized external buffer 12 must exist");
    expect(undersizedBuf->m_immutable && undersizedBuf->m_size == 0,
           "undersized external mapping must clamp m_size to 0");
    expect(!undersizedBuf->isExternalPersistent() && undersizedBuf->dataPtr() == nullptr,
           "undersized mapping must not be installed");
    expect(liveMappings.load() == 1, "undersized mapping must be released immediately");

    group.deleteBufferData(10);
    expect(group.getBufferData(10) == nullptr, "deleted buffer 10 must be removed");
    expect(liveMappings.load() == 0, "deleting external buffer must release mapping");
}

void testSubUpdateBufferDataValidationAndIndexRangeInvalidation() {
    using gfxstream::guest::BufferData;
    using gfxstream::guest::GLSharedGroup;

    GLSharedGroup group;
    const uint8_t patch[8] = {1, 2, 3, 4, 5, 6, 7, 8};

    // Unknown buffer.
    expect(group.subUpdateBufferData(999, 0, 4, patch) == GL_INVALID_VALUE,
           "subUpdate on unknown buffer must return GL_INVALID_VALUE");

    // Immutable buffer without GL_DYNAMIC_STORAGE_BIT_EXT rejects subUpdate.
    const uint8_t initial[16] = {};
    group.setBufferStorage(20, sizeof(initial), initial, GL_MAP_WRITE_BIT);
    expect(group.subUpdateBufferData(20, 0, 4, patch) == GL_INVALID_OPERATION,
           "subUpdate on non-dynamic immutable buffer must return GL_INVALID_OPERATION");

    // Shadow buffer bounds checks and IndexRangeCache invalidation.
    group.addBufferData(21, sizeof(initial), initial);
    expect(group.subUpdateBufferData(21, -1, 4, patch) == GL_INVALID_VALUE,
           "negative offset must return GL_INVALID_VALUE");
    expect(group.subUpdateBufferData(21, 0, -1, patch) == GL_INVALID_VALUE,
           "negative size must return GL_INVALID_VALUE");
    expect(group.subUpdateBufferData(21, 17, 0, patch) == GL_INVALID_VALUE,
           "offset past buffer size must return GL_INVALID_VALUE");
    expect(group.subUpdateBufferData(21, 10, 8, patch) == GL_INVALID_VALUE,
           "offset + size past buffer size must return GL_INVALID_VALUE");

    BufferData* shadow = group.getBufferData(21);
    expect(shadow != nullptr, "shadow buffer 21 must exist");
    shadow->m_indexRangeCache.addRange(GL_UNSIGNED_SHORT, 0, 3, false, 0, 2);
    shadow->m_indexRangeCache.addRange(GL_UNSIGNED_SHORT, 8, 4, false, 4, 7);

    expect(group.subUpdateBufferData(21, 0, 6, patch) == GL_NO_ERROR,
           "valid shadow subUpdate must succeed");
    expect(std::memcmp(shadow->m_fixedBuffer.data(), patch, 6) == 0,
           "shadow buffer bytes must be updated");

    int start = -1;
    int end = -1;
    expect(!shadow->m_indexRangeCache.findRange(GL_UNSIGNED_SHORT, 0, 3, false, &start, &end),
           "overwritten index range [0, 6) must be invalidated");
    expect(shadow->m_indexRangeCache.findRange(GL_UNSIGNED_SHORT, 8, 4, false, &start, &end) &&
               start == 4 && end == 7,
           "non-overlapping index range [8, 16) must remain cached");

    // External persistent buffer with GL_DYNAMIC_STORAGE_BIT_EXT accepts in-bounds updates
    // without touching m_fixedBuffer and rejects out-of-bounds updates.
    auto extMap = std::make_shared<FakeExternalBlobMapping>(16, nullptr);
    group.setExternalBufferStorage(22, 16,
                                   GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT_EXT |
                                       GL_DYNAMIC_STORAGE_BIT_EXT,
                                   extMap);
    expect(group.subUpdateBufferData(22, 0, 8, patch) == GL_NO_ERROR,
           "dynamic external persistent buffer must accept valid subUpdate");
    expect(group.subUpdateBufferData(22, 12, 8, patch) == GL_INVALID_VALUE,
           "dynamic external persistent buffer must reject out-of-bounds subUpdate");
    expect(group.getBufferData(22)->m_fixedBuffer.empty(),
           "external persistent subUpdate must not allocate shadow buffer");
}

void testUseProgramRefCountAndValidationCacheInvalidation() {
    using gfxstream::guest::GLSharedGroup;
    using gfxstream::guest::ProgramData;

    GLSharedGroup group;

    // Missing object -> GL_INVALID_VALUE; shader object -> GL_INVALID_OPERATION.
    expect(group.useProgram(0, 777).error == GL_INVALID_VALUE,
           "useProgram on unknown id must return GL_INVALID_VALUE");
    expect(group.addShaderData(10, GL_VERTEX_SHADER), "addShaderData(10) must succeed");
    expect(group.useProgram(0, 10).error == GL_INVALID_OPERATION,
           "useProgram on shader id must return GL_INVALID_OPERATION");

    group.addProgramData(1);
    group.initProgramData(1, 2, 1);
    group.setProgramIndexInfo(1, 0, 3, 1, GL_SAMPLER_2D, "uTex");
    group.setProgramIndexInfo(1, 1, 5, 1, GL_SAMPLER_EXTERNAL_OES, "uExt");
    group.setProgramIndexFlag(1, 1, ProgramData::INDEX_FLAG_SAMPLER_EXTERNAL);
    group.setProgramAttribInfo(1, 0, 0, 1, GL_FLOAT_VEC4, "aPos");
    group.setProgramLinkStatus(1, GL_TRUE);

    const auto r1 = group.useProgram(0, 1);
    expect(r1.error == GL_NO_ERROR, "useProgram(0, 1) must succeed");
    expect(r1.linkStatus == GL_TRUE, "linkStatus must be GL_TRUE");
    expect(r1.hasSamplers && r1.hasExternalSamplers,
           "program with sampler2D and samplerExternalOES must report both flags");
    expect(r1.uniformValidationInfo != nullptr && r1.attribValidationInfo != nullptr,
           "useProgram must populate cached validation info");

    // Repeated use of the same program hits the immutable shared validation cache.
    const auto r2 = group.useProgram(1, 1);
    expect(r2.error == GL_NO_ERROR, "useProgram(1, 1) must succeed");
    expect(r2.linkGeneration == r1.linkGeneration, "linkGeneration must stay unchanged");
    expect(r2.uniformValidationInfo.get() == r1.uniformValidationInfo.get(),
           "repeated useProgram must reuse cached uniform validation info");
    expect(r2.attribValidationInfo.get() == r1.attribValidationInfo.get(),
           "repeated useProgram must reuse cached attrib validation info");

    // Relinking bumps linkGeneration and invalidates cached validation objects.
    group.setProgramLinkStatus(1, GL_TRUE);
    const auto r3 = group.useProgram(1, 1);
    expect(r3.linkGeneration == r1.linkGeneration + 1, "relink must bump linkGeneration");
    expect(r3.uniformValidationInfo != nullptr &&
               r3.uniformValidationInfo.get() != r1.uniformValidationInfo.get(),
           "relink must rebuild cached uniform validation info");
    expect(r3.attribValidationInfo != nullptr &&
               r3.attribValidationInfo.get() != r1.attribValidationInfo.get(),
           "relink must rebuild cached attrib validation info");

    // Deleting an active program defers free until switched away via useProgram(1, 0).
    group.deleteProgramData(1);
    expect(group.isProgram(1), "active program must remain alive after deleteProgramData");
    const auto rUnbind = group.useProgram(1, 0);
    expect(rUnbind.error == GL_NO_ERROR, "useProgram(1, 0) must succeed");
    expect(!group.isProgram(1), "program must be destroyed once unbound");
}

void testShaderAttachDetachRefCounting() {
    using gfxstream::guest::GLSharedGroup;

    GLSharedGroup group;
    expect(group.addShaderData(20, GL_FRAGMENT_SHADER), "addShaderData(20) must succeed");
    group.addProgramData(2);
    expect(group.attachShader(2, 20), "attachShader(2, 20) must succeed");

    // glDeleteShader while attached keeps shader alive via program's reference.
    group.unrefShaderData(20);
    expect(group.isShader(20), "attached shader must stay alive after unrefShaderData");

    // Deleting the program releases its shader reference and destroys both objects.
    group.deleteProgramData(2);
    expect(!group.isProgram(2), "unreferenced program 2 must be deleted");
    expect(!group.isShader(20), "shader 20 must be deleted once last owning program dies");
}

}  // namespace

int main() {
    testSingleThreadStaysFastPath();
    testZeroThreadIdNormalizedToNonZeroTag();
    testSecondThreadPermanentlyEnablesSyncFallback();
    testConcurrentThreadsFlipFlag();
    testExternalBufferStorageAndFailureGuard();
    testSubUpdateBufferDataValidationAndIndexRangeInvalidation();
    testUseProgramRefCountAndValidationCacheInvalidation();
    testShaderAttachDetachRefCounting();
    return 0;
}
