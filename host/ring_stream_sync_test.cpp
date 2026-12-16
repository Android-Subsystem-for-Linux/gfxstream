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

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "gfxstream/host/address_space_graphics.h"
#include "gfxstream/host/address_space_graphics_types.h"
#include "gfxstream/host/ring_buffer.h"
#include "ring_stream.h"

namespace gfxstream {
namespace host {
namespace {

constexpr uint32_t kTestInitialStreamBufSize = 128 * 1024;
constexpr uint32_t kTestSmallAuxBufSize = 4096;
constexpr uint32_t kTestSmallFlushInterval = 1024;

AsgConsumerCreateInfo MakeCreateInfo(char* ringStorage, char* auxBuffer, uint32_t auxBufSize,
                                     uint32_t flushInterval) {
    AsgConsumerCreateInfo info = {};
    info.version = 1;
    info.ring_storage = ringStorage;
    info.buffer = auxBuffer;
    info.buffer_size = auxBufSize;
    info.buffer_flush_interval = flushInterval;
    info.callbacks.onUnavailableRead = []() { return AsgOnUnavailableReadStatus::kExit; };
    info.callbacks.getPtr = [](uint64_t) -> char* { return nullptr; };
    return info;
}

struct asg_context AttachGuestContext(char* ringStorage, char* auxBuffer, uint32_t auxBufSize) {
    struct asg_context ctx = {};
    ctx.to_host = reinterpret_cast<struct ring_buffer*>(
        ringStorage + offsetof(struct asg_ring_storage, to_host));
    ctx.to_host_large_xfer.ring = reinterpret_cast<struct ring_buffer*>(
        ringStorage + offsetof(struct asg_ring_storage, to_host_large_xfer));
    ctx.from_host_large_xfer.ring = reinterpret_cast<struct ring_buffer*>(
        ringStorage + offsetof(struct asg_ring_storage, from_host_large_xfer));
    ctx.buffer = auxBuffer;
    ctx.buffer_size = auxBufSize;
    ctx.host_state = reinterpret_cast<asg_host_state*>(&ctx.to_host->state);
    ctx.ring_config = reinterpret_cast<asg_ring_config*>(ctx.to_host->config);
    ring_buffer_init_view_only(&ctx.to_host_large_xfer.view,
                               reinterpret_cast<uint8_t*>(auxBuffer), auxBufSize);
    ring_buffer_init_view_only(&ctx.from_host_large_xfer.view,
                               reinterpret_cast<uint8_t*>(auxBuffer), auxBufSize);
    return ctx;
}

TEST(RingStreamSyncTest, GuestCrashMidType3TransferExitsCleanly) {
    std::vector<char> ringStorage(kAsgConsumerRingStorageSize, 0);
    std::vector<char> auxBuffer(kTestSmallAuxBufSize, 0);

    std::mutex mu;
    std::condition_variable cv;
    bool wakeup = false;
    bool exiting = false;
    std::atomic<bool> exitingFlag{false};

    auto info = MakeCreateInfo(ringStorage.data(), auxBuffer.data(), kTestSmallAuxBufSize,
                               kTestSmallFlushInterval);
    info.exiting = &exitingFlag;
    info.callbacks.onUnavailableRead = [&]() {
        std::unique_lock<std::mutex> lock(mu);
        cv.wait(lock, [&]() { return wakeup || exiting; });
        if (exiting) {
            return AsgOnUnavailableReadStatus::kExit;
        }
        wakeup = false;
        return AsgOnUnavailableReadStatus::kContinue;
    };

    RingStream stream(info, kTestInitialStreamBufSize);
    auto guestCtx = AttachGuestContext(ringStorage.data(), auxBuffer.data(), kTestSmallAuxBufSize);

    // Simulate a guest starting a 4096-byte Type-3 upload, writing 256 bytes,
    // and getting SIGKILLed before sending the remainder.
    const std::vector<uint8_t> firstChunk(256, 0x5A);
    __atomic_store_n(&guestCtx.ring_config->transfer_size, 4096u, __ATOMIC_RELEASE);
    __atomic_store_n(&guestCtx.ring_config->transfer_mode, 3u, __ATOMIC_RELEASE);
    ASSERT_EQ(ring_buffer_view_write(guestCtx.to_host_large_xfer.ring,
                                     &guestCtx.to_host_large_xfer.view, firstChunk.data(),
                                     firstChunk.size(), 1),
              1);

    std::atomic<bool> firstReadDone{false};
    std::atomic<size_t> secondReadResult{999};
    std::thread reader([&]() {
        std::vector<uint8_t> out(256, 0);
        EXPECT_EQ(stream.read(out.data(), out.size()), firstChunk.size());
        EXPECT_EQ(out, firstChunk);
        firstReadDone.store(true, std::memory_order_release);

        secondReadResult.store(stream.read(out.data(), out.size()), std::memory_order_release);
    });

    while (!firstReadDone.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));

    exitingFlag.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(mu);
        exiting = true;
    }
    cv.notify_all();

    reader.join();
    EXPECT_EQ(secondReadResult.load(std::memory_order_acquire), 0u);
    EXPECT_EQ(__atomic_load_n(guestCtx.host_state, __ATOMIC_ACQUIRE), ASG_HOST_STATE_EXIT);
}

TEST(RingStreamSyncTest, GuestCrashWithFullReplyRingExitsCommitBufferCleanly) {
    std::vector<char> ringStorage(kAsgConsumerRingStorageSize, 0);
    std::vector<char> auxBuffer(kTestSmallAuxBufSize, 0);

    std::atomic<bool> exitingFlag{false};
    auto info = MakeCreateInfo(ringStorage.data(), auxBuffer.data(), kTestSmallAuxBufSize,
                               kTestSmallFlushInterval);
    info.exiting = &exitingFlag;

    RingStream stream(info, kTestInitialStreamBufSize);
    auto guestCtx = AttachGuestContext(ringStorage.data(), auxBuffer.data(), kTestSmallAuxBufSize);

    const std::vector<uint8_t> oversizedReply(kTestSmallAuxBufSize * 2, 0xCC);
    std::atomic<bool> writerStarted{false};
    std::atomic<bool> writerFinished{false};
    std::thread writer([&]() {
        writerStarted.store(true, std::memory_order_release);
        stream.writeFully(oversizedReply.data(), oversizedReply.size());
        writerFinished.store(true, std::memory_order_release);
    });

    while (!writerStarted.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    EXPECT_FALSE(writerFinished.load(std::memory_order_acquire));

    exitingFlag.store(true, std::memory_order_release);
    __atomic_store_n(guestCtx.host_state, ASG_HOST_STATE_EXIT, __ATOMIC_RELEASE);

    writer.join();
    EXPECT_TRUE(writerFinished.load(std::memory_order_acquire));
}

TEST(RingStreamSyncTest, DekkerSeqCstNoLostWakeup) {
    std::vector<char> ringStorage(kAsgConsumerRingStorageSize, 0);
    std::vector<char> auxBuffer(kTestSmallAuxBufSize, 0);

    std::mutex mu;
    std::condition_variable cv;
    bool wakeup = false;
    bool exiting = false;
    std::atomic<bool> exitingFlag{false};

    auto info = MakeCreateInfo(ringStorage.data(), auxBuffer.data(), kTestSmallAuxBufSize,
                               kTestSmallFlushInterval);
    info.exiting = &exitingFlag;
    info.callbacks.onUnavailableRead = [&]() {
        std::unique_lock<std::mutex> lock(mu);
        cv.wait(lock, [&]() { return wakeup || exiting; });
        if (exiting) {
            return AsgOnUnavailableReadStatus::kExit;
        }
        wakeup = false;
        return AsgOnUnavailableReadStatus::kContinue;
    };

    RingStream stream(info, kTestInitialStreamBufSize);
    auto guestCtx = AttachGuestContext(ringStorage.data(), auxBuffer.data(), kTestSmallAuxBufSize);

    constexpr uint32_t kIterations = 2000;
    std::atomic<uint32_t> receivedCount{0};
    std::thread consumer([&]() {
        for (uint32_t i = 0; i < kIterations; ++i) {
            uint32_t val = 0;
            ASSERT_EQ(stream.read(&val, sizeof(val)), sizeof(val));
            EXPECT_EQ(val, i);
            receivedCount.fetch_add(1, std::memory_order_release);
        }
    });

    auto maybeNotify = [&]() {
        if (__atomic_load_n(guestCtx.host_state, __ATOMIC_SEQ_CST) == ASG_HOST_STATE_NEED_NOTIFY) {
            std::lock_guard<std::mutex> lock(mu);
            wakeup = true;
            cv.notify_one();
        }
    };

    const uint32_t slotCount = kTestSmallAuxBufSize / kTestSmallFlushInterval;
    const uint32_t maxOutstanding = slotCount - 1;
    for (uint32_t i = 0; i < kIterations; ++i) {
        while (ring_buffer_available_read(guestCtx.to_host, nullptr) >=
               maxOutstanding * sizeof(asg_type1_xfer)) {
            maybeNotify();
            std::this_thread::yield();
        }
        const uint32_t offset = (i % slotCount) * kTestSmallFlushInterval;
        std::memcpy(auxBuffer.data() + offset, &i, sizeof(i));
        const asg_type1_xfer xfer = {.offset = offset, .size = sizeof(i)};
        ASSERT_EQ(ring_buffer_write(guestCtx.to_host, &xfer, sizeof(xfer), 1), 1);
        maybeNotify();
        if ((i & 31U) == 0) {
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    }

    consumer.join();
    EXPECT_EQ(receivedCount.load(std::memory_order_acquire), kIterations);
}

TEST(RingStreamSyncTest, SnapshotPauseResumeAndCancelFlow) {
    std::vector<char> ringStorage(kAsgConsumerRingStorageSize, 0);
    std::vector<char> auxBuffer(kTestSmallAuxBufSize, 0);
    std::atomic<int> step{0};
    RingStream* streamPtr = nullptr;

    auto info = MakeCreateInfo(ringStorage.data(), auxBuffer.data(), kTestSmallAuxBufSize,
                               kTestSmallFlushInterval);
    info.callbacks.onUnavailableRead = [&]() {
        const int s = step.fetch_add(1);
        if (s == 0) {
            return AsgOnUnavailableReadStatus::kPauseForSnapshot;
        }
        if (s == 1) {
            streamPtr->resume();
            return AsgOnUnavailableReadStatus::kPauseForSnapshot;
        }
        if (s == 2) {
            auto guestCtx =
                AttachGuestContext(ringStorage.data(), auxBuffer.data(), kTestSmallAuxBufSize);
            constexpr uint32_t kPayload = 0x12345678u;
            std::memcpy(auxBuffer.data(), &kPayload, sizeof(kPayload));
            asg_type1_xfer xfer = {.offset = 0, .size = sizeof(kPayload)};
            ring_buffer_write(guestCtx.to_host, &xfer, sizeof(xfer), 1);
            return AsgOnUnavailableReadStatus::kContinue;
        }
        return AsgOnUnavailableReadStatus::kExit;
    };

    RingStream stream(info, kTestInitialStreamBufSize);
    streamPtr = &stream;

    stream.pausePreSnapshot();
    uint32_t word = 0;
    EXPECT_EQ(stream.read(&word, sizeof(word)), 0u);
    EXPECT_TRUE(stream.consumeAbortedReadForSnapshot());

    stream.resume();
    stream.pausePreSnapshot();
    EXPECT_EQ(stream.read(&word, sizeof(word)), sizeof(word));
    EXPECT_EQ(word, 0x12345678u);
    EXPECT_FALSE(stream.consumeAbortedReadForSnapshot());

    EXPECT_EQ(stream.read(&word, sizeof(word)), 0u);
    EXPECT_FALSE(stream.consumeAbortedReadForSnapshot());
}

}  // namespace
}  // namespace host
}  // namespace gfxstream
