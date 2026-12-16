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

TEST(RingStreamSyncTest, Type1ReadBatchesMultipleXfersAcrossRingWrap) {
    std::vector<char> ringStorage(kAsgConsumerRingStorageSize, 0);
    std::vector<char> auxBuffer(kTestSmallAuxBufSize, 0);

    auto info = MakeCreateInfo(ringStorage.data(), auxBuffer.data(), kTestSmallAuxBufSize,
                               kTestSmallFlushInterval);
    RingStream stream(info, kTestInitialStreamBufSize);
    auto guestCtx = AttachGuestContext(ringStorage.data(), auxBuffer.data(), kTestSmallAuxBufSize);

    // Push 320 xfers in 20 batches of 16, exceeding the 256-entry ring buffer to
    // exercise wrap-around copying and single batched readRaw() delivery.
    constexpr uint32_t kBatchSize = 16;
    constexpr uint32_t kBatches = 20;
    constexpr uint32_t kChunkBytes = 16;
    static_assert(kBatchSize * kChunkBytes <= kTestSmallAuxBufSize);

    uint32_t seq = 0;
    uint32_t expectedConsumed = 0;
    for (uint32_t batch = 0; batch < kBatches; ++batch) {
        std::vector<uint8_t> expected(kBatchSize * kChunkBytes);
        for (uint32_t i = 0; i < kBatchSize; ++i) {
            const uint32_t offset = i * kChunkBytes;
            const uint32_t word = seq++;
            for (uint32_t w = 0; w < kChunkBytes / sizeof(uint32_t); ++w) {
                const uint32_t value = (word << 4) | w;
                std::memcpy(auxBuffer.data() + offset + w * sizeof(uint32_t), &value, sizeof(value));
                std::memcpy(expected.data() + offset + w * sizeof(uint32_t), &value, sizeof(value));
            }
            const asg_type1_xfer xfer = {.offset = offset, .size = kChunkBytes};
            ASSERT_EQ(ring_buffer_write(guestCtx.to_host, &xfer, sizeof(xfer), 1), 1);
        }

        std::vector<uint8_t> actual(expected.size(), 0);
        EXPECT_EQ(stream.read(actual.data(), actual.size()), expected.size());
        EXPECT_EQ(actual, expected);
        expectedConsumed += expected.size();
        EXPECT_EQ(__atomic_load_n(&guestCtx.ring_config->host_consumed_pos, __ATOMIC_ACQUIRE),
                  expectedConsumed);
        EXPECT_EQ(ring_buffer_available_read(guestCtx.to_host, nullptr), 0u);
    }
}

TEST(RingStreamSyncTest, Type1ReadMidBatchOverflowCommitsConsumedOnly) {
    std::vector<char> ringStorage(kAsgConsumerRingStorageSize, 0);
    std::vector<char> auxBuffer(kTestSmallAuxBufSize, 0);

    auto info = MakeCreateInfo(ringStorage.data(), auxBuffer.data(), kTestSmallAuxBufSize,
                               kTestSmallFlushInterval);
    RingStream stream(info, kTestInitialStreamBufSize);
    auto guestCtx = AttachGuestContext(ringStorage.data(), auxBuffer.data(), kTestSmallAuxBufSize);

    std::memset(auxBuffer.data() + 0, 0x11, 64);
    std::memset(auxBuffer.data() + 64, 0x22, 64);
    std::memset(auxBuffer.data() + 128, 0x33, 128);

    const asg_type1_xfer xfers[3] = {
        {.offset = 0, .size = 64},
        {.offset = 64, .size = 64},
        {.offset = 128, .size = 128},
    };
    for (const auto& xfer : xfers) {
        ASSERT_EQ(ring_buffer_write(guestCtx.to_host, &xfer, sizeof(xfer), 1), 1);
    }

    // Request 160 bytes: first two xfers (128 B) fit, third (128 B) must stay queued.
    std::vector<uint8_t> first(160, 0);
    EXPECT_EQ(stream.read(first.data(), first.size()), 128u);
    EXPECT_EQ(std::vector<uint8_t>(first.begin(), first.begin() + 64),
              std::vector<uint8_t>(64, 0x11));
    EXPECT_EQ(std::vector<uint8_t>(first.begin() + 64, first.begin() + 128),
              std::vector<uint8_t>(64, 0x22));
    EXPECT_EQ(__atomic_load_n(&guestCtx.ring_config->host_consumed_pos, __ATOMIC_ACQUIRE), 128u);
    EXPECT_EQ(ring_buffer_available_read(guestCtx.to_host, nullptr), sizeof(asg_type1_xfer));

    std::vector<uint8_t> second(128, 0);
    EXPECT_EQ(stream.read(second.data(), second.size()), 128u);
    EXPECT_EQ(second, std::vector<uint8_t>(128, 0x33));
    EXPECT_EQ(__atomic_load_n(&guestCtx.ring_config->host_consumed_pos, __ATOMIC_ACQUIRE), 256u);
    EXPECT_EQ(ring_buffer_available_read(guestCtx.to_host, nullptr), 0u);
}

TEST(RingStreamSyncTest, Type1ReadOversizedFirstXferUsesReadBuffer) {
    std::vector<char> ringStorage(kAsgConsumerRingStorageSize, 0);
    std::vector<char> auxBuffer(kTestSmallAuxBufSize, 0);

    auto info = MakeCreateInfo(ringStorage.data(), auxBuffer.data(), kTestSmallAuxBufSize,
                               kTestSmallFlushInterval);
    RingStream stream(info, kTestInitialStreamBufSize);
    auto guestCtx = AttachGuestContext(ringStorage.data(), auxBuffer.data(), kTestSmallAuxBufSize);

    std::vector<uint8_t> expected(256);
    for (size_t i = 0; i < expected.size(); ++i) {
        expected[i] = static_cast<uint8_t>(i);
    }
    std::memcpy(auxBuffer.data(), expected.data(), expected.size());
    const asg_type1_xfer xfer = {.offset = 0, .size = static_cast<uint32_t>(expected.size())};
    ASSERT_EQ(ring_buffer_write(guestCtx.to_host, &xfer, sizeof(xfer), 1), 1);

    std::vector<uint8_t> actual;
    for (int chunk = 0; chunk < 4; ++chunk) {
        std::vector<uint8_t> part(64, 0);
        ASSERT_EQ(stream.read(part.data(), part.size()), part.size());
        actual.insert(actual.end(), part.begin(), part.end());
        EXPECT_EQ(__atomic_load_n(&guestCtx.ring_config->host_consumed_pos, __ATOMIC_ACQUIRE),
                  256u);
        EXPECT_EQ(ring_buffer_available_read(guestCtx.to_host, nullptr), 0u);
    }
    EXPECT_EQ(actual, expected);
}

TEST(RingStreamSyncTest, Type1ReadInvalidXferMidBatchCommitsPrecedingValidXfers) {
    std::vector<char> ringStorage(kAsgConsumerRingStorageSize, 0);
    std::vector<char> auxBuffer(kTestSmallAuxBufSize, 0);

    auto info = MakeCreateInfo(ringStorage.data(), auxBuffer.data(), kTestSmallAuxBufSize,
                               kTestSmallFlushInterval);
    RingStream stream(info, kTestInitialStreamBufSize);
    auto guestCtx = AttachGuestContext(ringStorage.data(), auxBuffer.data(), kTestSmallAuxBufSize);

    std::memset(auxBuffer.data() + 0, 0xAA, 32);
    std::memset(auxBuffer.data() + 32, 0xBB, 32);

    const asg_type1_xfer xfers[3] = {
        {.offset = 0, .size = 32},
        {.offset = 32, .size = 32},
        {.offset = kTestSmallAuxBufSize, .size = 16},
    };
    for (const auto& xfer : xfers) {
        ASSERT_EQ(ring_buffer_write(guestCtx.to_host, &xfer, sizeof(xfer), 1), 1);
    }

    std::vector<uint8_t> out(128, 0);
    EXPECT_EQ(stream.read(out.data(), out.size()), 64u);
    EXPECT_EQ(std::vector<uint8_t>(out.begin(), out.begin() + 32), std::vector<uint8_t>(32, 0xAA));
    EXPECT_EQ(std::vector<uint8_t>(out.begin() + 32, out.begin() + 64),
              std::vector<uint8_t>(32, 0xBB));
    EXPECT_EQ(__atomic_load_n(&guestCtx.ring_config->in_error, __ATOMIC_ACQUIRE), 1u);
    EXPECT_EQ(__atomic_load_n(&guestCtx.ring_config->host_consumed_pos, __ATOMIC_ACQUIRE), 64u);
    EXPECT_EQ(ring_buffer_available_read(guestCtx.to_host, nullptr), sizeof(asg_type1_xfer));

    // Subsequent read must observe in_error and exit cleanly instead of spinning forever.
    EXPECT_EQ(stream.read(out.data(), out.size()), 0u);
    EXPECT_EQ(__atomic_load_n(guestCtx.host_state, __ATOMIC_ACQUIRE), ASG_HOST_STATE_EXIT);
}

TEST(RingStreamSyncTest, InvalidTransferModeWithPendingRingDataExitsWithoutSpinning) {
    std::vector<char> ringStorage(kAsgConsumerRingStorageSize, 0);
    std::vector<char> auxBuffer(kTestSmallAuxBufSize, 0);

    auto info = MakeCreateInfo(ringStorage.data(), auxBuffer.data(), kTestSmallAuxBufSize,
                               kTestSmallFlushInterval);
    RingStream stream(info, kTestInitialStreamBufSize);
    auto guestCtx = AttachGuestContext(ringStorage.data(), auxBuffer.data(), kTestSmallAuxBufSize);

    const asg_type1_xfer xfer = {.offset = 0, .size = 16};
    ASSERT_EQ(ring_buffer_write(guestCtx.to_host, &xfer, sizeof(xfer), 1), 1);
    __atomic_store_n(&guestCtx.ring_config->transfer_mode, 3u, __ATOMIC_RELEASE);

    std::vector<uint8_t> out(64, 0);
    EXPECT_EQ(stream.read(out.data(), out.size()), 0u);
    EXPECT_EQ(__atomic_load_n(&guestCtx.ring_config->in_error, __ATOMIC_ACQUIRE), 1u);
    EXPECT_EQ(__atomic_load_n(guestCtx.host_state, __ATOMIC_ACQUIRE), ASG_HOST_STATE_EXIT);
}

}  // namespace
}  // namespace host
}  // namespace gfxstream
