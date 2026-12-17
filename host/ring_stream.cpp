// Copyright (C) 2019 The Android Open Source Project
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

#include "ring_stream.h"

#include <assert.h>
#include <memory.h>

#include <algorithm>
#include <chrono>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "gfxstream/host/dma_device.h"
#include "gfxstream/common/logging.h"
#include "gfxstream/host/stream_utils.h"
#include "gfxstream/system/System.h"
#include "render-utils/dma_device.h"
#include "render-utils/stream.h"

namespace gfxstream {
namespace {

inline void CpuRelax() {
#if defined(_WIN32)
    YieldProcessor();
#elif defined(__aarch64__)
    __asm__ __volatile__("yield" ::: "memory");
#elif defined(__x86_64__) || defined(__i386__)
    __asm__ __volatile__("pause" ::: "memory");
#else
    ring_buffer_yield();
#endif
}

struct asg_context CreateContext(const AsgConsumerCreateInfo& info) {
    struct asg_context context = asg_context_create(info.ring_storage, info.buffer, info.buffer_size);

    context.ring_config->buffer_size = info.buffer_size;
    context.ring_config->flush_interval = info.buffer_flush_interval;
    context.ring_config->host_consumed_pos = 0;
    context.ring_config->guest_write_pos = 0;
    context.ring_config->transfer_mode = 1;
    context.ring_config->transfer_size = 0;
    context.ring_config->in_error = 0;
    __atomic_thread_fence(__ATOMIC_RELEASE);

    return context;
}

void SaveRingConfig(Stream* stream, const struct asg_ring_config& config) {
    stream->putBe32(config.buffer_size);
    stream->putBe32(config.flush_interval);
    stream->putBe32(config.host_consumed_pos);
    stream->putBe32(config.guest_write_pos);
    stream->putBe32(config.transfer_mode);
    stream->putBe32(config.transfer_size);
    stream->putBe32(config.in_error);
}

constexpr uint32_t kMaxRingStreamIoBufferBytes = 64u * 1024u * 1024u;

bool ReadExact(Stream* stream, void* dst, size_t size) {
    const ssize_t got = stream->read(dst, size);
    return got >= 0 && static_cast<size_t>(got) == size;
}

void WriteExact(Stream* stream, const void* src, size_t size) {
    const ssize_t written = stream->write(src, size);
    if (written != static_cast<ssize_t>(size)) {
        stream->addError("WriteExact: expected %zu, got %zd", size, written);
    }
}

bool ReadBe32Exact(Stream* stream, uint32_t* out) {
    uint8_t bytes[4] = {};
    if (!ReadExact(stream, bytes, sizeof(bytes))) {
        return false;
    }
    *out = (static_cast<uint32_t>(bytes[0]) << 24) |
           (static_cast<uint32_t>(bytes[1]) << 16) |
           (static_cast<uint32_t>(bytes[2]) << 8) |
           static_cast<uint32_t>(bytes[3]);
    return true;
}

bool LoadBoundedBuffer(Stream* stream, RenderChannel::Buffer* buffer, uint32_t maxBytes) {
    uint32_t len = 0;
    if (!ReadBe32Exact(stream, &len)) {
        GFXSTREAM_ERROR("LoadBoundedBuffer: truncated length prefix.");
        return false;
    }
    if (len > maxBytes) {
        GFXSTREAM_ERROR("LoadBoundedBuffer: length %u exceeds max %u.", len, maxBytes);
        return false;
    }
    buffer->clear();
    if (len == 0) {
        return true;
    }
    buffer->resize_noinit(len);
    if (!ReadExact(stream, buffer->data(), len)) {
        GFXSTREAM_ERROR("LoadBoundedBuffer: truncated payload (%u bytes).", len);
        buffer->clear();
        return false;
    }
    return true;
}

bool LoadRingConfig(Stream* stream, struct asg_ring_config* config) {
    struct asg_ring_config staged = {};
    if (!ReadBe32Exact(stream, &staged.buffer_size) ||
        !ReadBe32Exact(stream, &staged.flush_interval) ||
        !ReadBe32Exact(stream, &staged.host_consumed_pos) ||
        !ReadBe32Exact(stream, &staged.guest_write_pos) ||
        !ReadBe32Exact(stream, &staged.transfer_mode) ||
        !ReadBe32Exact(stream, &staged.transfer_size) ||
        !ReadBe32Exact(stream, &staged.in_error)) {
        return false;
    }
    *config = staged;
    return true;
}

void SaveAsgContext(Stream* stream, const struct asg_context& context) {
    WriteExact(stream, context.to_host, sizeof(struct ring_buffer));
    WriteExact(stream, context.to_host_large_xfer.ring, sizeof(struct ring_buffer));
    WriteExact(stream, context.from_host_large_xfer.ring, sizeof(struct ring_buffer));
    // context.buffer points to the shared ASG auxiliary transfer buffer
    // (1 MiB, separate from the 12 KiB asg_ring_storage serialized above),
    // which is already saved and restored by the owning backing store
    // (goldfish_address_space on legacy goldfish, and VirtioGpuFrontend
    // RingBlob on virtio-gpu, both after quiescing ASG render threads).
    // Writing 0 here avoids duplicating 1 MiB per ASG stream inside the
    // GoldfishGpu snapshot meta blob / gfxstream_asg.bin.
    stream->putBe32(0);
}

bool LoadAsgContext(Stream* stream, struct asg_context* context, uint32_t max_buffer_size) {
    struct ring_buffer stagedToHost = {};
    struct ring_buffer stagedToHostLarge = {};
    struct ring_buffer stagedFromHostLarge = {};
    if (!ReadExact(stream, &stagedToHost, sizeof(stagedToHost)) ||
        !ReadExact(stream, &stagedToHostLarge, sizeof(stagedToHostLarge)) ||
        !ReadExact(stream, &stagedFromHostLarge, sizeof(stagedFromHostLarge))) {
        GFXSTREAM_ERROR("LoadAsgContext: truncated ring_buffer state in snapshot.");
        return false;
    }
    uint32_t loaded_buffer_size = 0;
    if (!ReadBe32Exact(stream, &loaded_buffer_size)) {
        GFXSTREAM_ERROR("LoadAsgContext: truncated buffer_size in snapshot.");
        return false;
    }
    // context->buffer was allocated by the host with max_buffer_size bytes;
    // reject any snapshot whose embedded buffer_size exceeds max_buffer_size
    // rather than clamping and desynchronizing subsequent stream reads.
    if (loaded_buffer_size > max_buffer_size) {
        GFXSTREAM_ERROR("LoadAsgContext: snapshot buffer_size %u exceeds allocated %u.",
                        loaded_buffer_size, max_buffer_size);
        return false;
    }
    std::vector<uint8_t> stagedBuffer;
    if (loaded_buffer_size > 0) {
        stagedBuffer.resize(loaded_buffer_size);
        if (!ReadExact(stream, stagedBuffer.data(), loaded_buffer_size)) {
            GFXSTREAM_ERROR("LoadAsgContext: truncated buffer payload (%u bytes) in snapshot.",
                            loaded_buffer_size);
            return false;
        }
    }

    context->buffer_size = max_buffer_size;
    *context->to_host = stagedToHost;
    *context->to_host_large_xfer.ring = stagedToHostLarge;
    *context->from_host_large_xfer.ring = stagedFromHostLarge;
    if (loaded_buffer_size > 0) {
        std::memcpy(context->buffer, stagedBuffer.data(), loaded_buffer_size);
    }
    return true;
}

}  // namespace

RingStream::RingStream(const AsgConsumerCreateInfo& info, size_t bufsize) :
    IOStream(bufsize),
    mContext(CreateContext(info)),
    mSavedRingConfig(*mContext.ring_config),
    mCallbacks(info.callbacks),
    mInitialBufSize(bufsize),
    mBufSize(info.buffer_size),
    mExiting(info.exiting) {}

RingStream::~RingStream() {
    notifyGuestUnconditional();
}

void RingStream::maybeNotifyGuest() {
    if (!mCallbacks.notifyGuest) {
        return;
    }
    // Dekker SEQ_CST pair with guest AddressSpaceStream::waitHost():
    // ring updates precede this fence; guest stores NEED_NOTIFY before rechecking ring state.
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (__atomic_load_n(mContext.guest_state, __ATOMIC_ACQUIRE) == ASG_GUEST_STATE_NEED_NOTIFY) {
        if (__atomic_exchange_n(mContext.guest_state, ASG_GUEST_STATE_ACTIVE, __ATOMIC_ACQ_REL) ==
            ASG_GUEST_STATE_NEED_NOTIFY) {
            mGuestJustNotified = true;
            mCallbacks.notifyGuest();
        }
    }
}

void RingStream::notifyGuestUnconditional() {
    if (mCallbacks.notifyGuest) {
        __atomic_store_n(mContext.guest_state, ASG_GUEST_STATE_ACTIVE, __ATOMIC_RELEASE);
        mCallbacks.notifyGuest();
    }
}

void RingStream::reloadRingConfig() {
    *mContext.ring_config = mSavedRingConfig;
}

void* RingStream::allocBuffer(size_t minSize) {
    if (mWriteBuffer.size() < minSize) {
        // The size is guest-controlled (decoder reply buffers), so report allocation
        // failure to the caller instead of letting SmallVector abort the process.
        if (!mWriteBuffer.try_reserve(minSize)) {
            GFXSTREAM_ERROR("%s: failed to allocate %zu byte write buffer", __func__, minSize);
            return nullptr;
        }
        mWriteBuffer.resize(minSize);
    }
    if (minSize > 0) {
        memset(mWriteBuffer.data(), 0, minSize);
    }
    return mWriteBuffer.data();
}

int RingStream::commitBuffer(size_t size) {
    size_t sent = 0;
    auto data = mWriteBuffer.data();

    size_t iters = 0;
    size_t backedOffIters = 0;
    uint32_t sleepUs = 50;
    bool sleeping = false;
    std::chrono::steady_clock::time_point spinStart{};
    bool spinStarted = false;
    constexpr size_t kSpinPauseIters = 64;
    constexpr auto kUserspaceSpinBudget = std::chrono::microseconds(200);
    constexpr uint32_t kMaxSleepUs = 1000;
    while (sent < size) {
        auto avail = ring_buffer_available_write(
            mContext.from_host_large_xfer.ring,
            &mContext.from_host_large_xfer.view);

        // Check if the guest process crashed or host is tearing down.
        if (!avail) {
            if (isExiting() ||
                __atomic_load_n(mContext.host_state, __ATOMIC_ACQUIRE) == ASG_HOST_STATE_EXIT) {
                return sent;
            }
            ++iters;
            if (iters <= kSpinPauseIters) {
                CpuRelax();
            } else if (!sleeping) {
                if (!spinStarted) {
                    spinStart = std::chrono::steady_clock::now();
                    spinStarted = true;
                } else if ((iters & 31U) == 0 &&
                           (std::chrono::steady_clock::now() - spinStart) >=
                               kUserspaceSpinBudget) {
                    sleeping = true;
                }
                CpuRelax();
            } else {
                gfxstream::base::sleepUs(sleepUs);
                ++backedOffIters;
                if ((backedOffIters & 7U) == 0 && sleepUs < kMaxSleepUs) {
                    sleepUs = std::min(sleepUs * 2, kMaxSleepUs);
                }
            }
            continue;
        }

        iters = 0;
        sleepUs = 50;
        sleeping = false;
        spinStarted = false;

        auto remaining = size - sent;
        auto todo = remaining < avail ? remaining : avail;

        ring_buffer_view_write(
            mContext.from_host_large_xfer.ring,
            &mContext.from_host_large_xfer.view,
            data + sent, todo, 1);

        maybeNotifyGuest();

        sent += todo;
    }

    if (backedOffIters > 0) {
        GFXSTREAM_WARNING(
            "Backed off %zu times to avoid overloading the guest system. This "
            "may indicate resource constraints or performance issues.",
            backedOffIters);
    }
    return sent;
}

bool RingStream::shouldAbortForSnapshot() const {
    std::lock_guard<std::mutex> lock(mSnapshotStateMutex);
    return mShouldExitForSnapshot && mInSnapshotOperation;
}

void RingStream::onPauseForSnapshot() {
    std::lock_guard<std::mutex> lock(mSnapshotStateMutex);
    if (mInSnapshotOperation) {
        mShouldExitForSnapshot = true;
    }
}

void RingStream::onResumeAfterSnapshot() {
    std::lock_guard<std::mutex> lock(mSnapshotStateMutex);
    mShouldExitForSnapshot = false;
}

const unsigned char* RingStream::readRaw(void* buf, size_t* inout_len) {
    mAbortedReadForSnapshot.store(false, std::memory_order_release);
    size_t wanted = *inout_len;
    size_t count = 0U;
    auto dst = static_cast<char*>(buf);

    uint32_t ringAvailable = 0;

    constexpr uint32_t kFastSpinBatch = 32;
    // Stay in userspace spin across consecutive intra-frame command batches
    // (avoiding CONTEXT_PING ioctls + eventfd wakeups on every 4 KiB flush),
    // and extend once after waking a sleeping guest so the guest's next command
    // arrives without double-sleep ping-pong; then sleep immediately on idle.
    constexpr auto kUserspaceSpinBudget = std::chrono::microseconds(200);
    constexpr auto kPostWakeSpinBudget = std::chrono::microseconds(600);
    const auto spinBudget = mGuestJustNotified ? kPostWakeSpinBudget : kUserspaceSpinBudget;
    mGuestJustNotified = false;
    uint32_t spins = 0;
    bool spinTimerStarted = false;
    std::chrono::steady_clock::time_point spinStart;

    if (isExiting()) {
        __atomic_store_n(mContext.host_state, ASG_HOST_STATE_EXIT, __ATOMIC_RELEASE);
        notifyGuestUnconditional();
        return nullptr;
    }

    __atomic_store_n(mContext.host_state, ASG_HOST_STATE_CAN_CONSUME, __ATOMIC_RELEASE);

    while (count < wanted) {

        if (mReadBufferLeft) {
            size_t avail = std::min<size_t>(wanted - count, mReadBufferLeft);
            memcpy(dst + count,
                    mReadBuffer.data() + (mReadBuffer.size() - mReadBufferLeft),
                    avail);
            count += avail;
            mReadBufferLeft -= avail;
            continue;
        }

        mReadBuffer.clear();

        // no read buffer left...
        if (count > 0) {  // There is some data to return.
            break;
        }

        if (isExiting()) {
            __atomic_store_n(mContext.host_state, ASG_HOST_STATE_EXIT, __ATOMIC_RELEASE);
            notifyGuestUnconditional();
            mAbortedReadForSnapshot.store(false, std::memory_order_release);
            return nullptr;
        }

        if (__atomic_load_n(&mContext.ring_config->in_error, __ATOMIC_ACQUIRE) != 0) {
            __atomic_store_n(mContext.host_state, ASG_HOST_STATE_EXIT, __ATOMIC_RELEASE);
            notifyGuestUnconditional();
            mAbortedReadForSnapshot.store(false, std::memory_order_release);
            return nullptr;
        }

        if (shouldAbortForSnapshot()) {
            mAbortedReadForSnapshot.store(true, std::memory_order_release);
            return nullptr;
        }

        ringAvailable =
            ring_buffer_available_read(mContext.to_host, 0);

        auto current = dst + count;
        auto ptrEnd = dst + wanted;

        if (ringAvailable) {
            mUnavailableReadCount = 0;
            spins = 0;
            spinTimerStarted = false;
            uint32_t transferMode =
                __atomic_load_n(&mContext.ring_config->transfer_mode, __ATOMIC_ACQUIRE);
            switch (transferMode) {
                case 1:
                    type1Read(ringAvailable, dst, &count, &current, ptrEnd);
                    break;
                case 2:
                    type2Read(ringAvailable, &count, &current, ptrEnd);
                    break;
                case 3:
                default:
                    GFXSTREAM_ERROR("Invalid transfer mode %u with ringAvailable=%u\n",
                                    transferMode, ringAvailable);
                    __atomic_store_n(&mContext.ring_config->in_error, 1, __ATOMIC_RELEASE);
                    __atomic_store_n(mContext.host_state, ASG_HOST_STATE_EXIT, __ATOMIC_RELEASE);
                    notifyGuestUnconditional();
                    mAbortedReadForSnapshot.store(false, std::memory_order_release);
                    return nullptr;
            }
        } else {
            const uint32_t transferSize =
                __atomic_load_n(&mContext.ring_config->transfer_size, __ATOMIC_ACQUIRE);
            const uint32_t ringLargeXferAvailable =
                transferSize > 0
                    ? ring_buffer_available_read(
                          mContext.to_host_large_xfer.ring,
                          &mContext.to_host_large_xfer.view)
                    : 0;
            if (ringLargeXferAvailable) {
                mUnavailableReadCount = 0;
                spins = 0;
                spinTimerStarted = false;
                type3Read(ringLargeXferAvailable, transferSize,
                          &count, &current, ptrEnd);
                continue;
            }
            if (++spins < kFastSpinBatch) {
                CpuRelax();
                continue;
            }
            spins = 0;

            if (isExiting()) {
                __atomic_store_n(mContext.host_state, ASG_HOST_STATE_EXIT, __ATOMIC_RELEASE);
                notifyGuestUnconditional();
                mAbortedReadForSnapshot.store(false, std::memory_order_release);
                return nullptr;
            }

            if (shouldAbortForSnapshot()) {
                mAbortedReadForSnapshot.store(true, std::memory_order_release);
                return nullptr;
            }

            const auto now = std::chrono::steady_clock::now();
            if (!spinTimerStarted) {
                spinStart = now;
                spinTimerStarted = true;
                CpuRelax();
                continue;
            }
            if ((now - spinStart) < spinBudget) {
                CpuRelax();
                continue;
            }
            spinTimerStarted = false;

            // Dekker SEQ_CST handshake: publish NEED_NOTIFY before rechecking
            // both rings so a concurrent guest write cannot miss waking us.
            __atomic_store_n(mContext.host_state, ASG_HOST_STATE_NEED_NOTIFY,
                             __ATOMIC_SEQ_CST);

            if (isExiting()) {
                __atomic_store_n(mContext.host_state, ASG_HOST_STATE_EXIT, __ATOMIC_RELEASE);
                notifyGuestUnconditional();
                mAbortedReadForSnapshot.store(false, std::memory_order_release);
                return nullptr;
            }

            if (shouldAbortForSnapshot()) {
                mAbortedReadForSnapshot.store(true, std::memory_order_release);
                return nullptr;
            }

            // Short-circuit on to_host first; when checking Type-3, keep the
            // to_host_large_xfer write_pos (SEQ_CST) read before transfer_size
            // (ACQUIRE) so guest transfer_size(RELEASE) -> write_pos(SEQ_CST) ->
            // fence(SEQ_CST) -> host_state(ACQUIRE) pairs soundly under C++11 Dekker.
            const bool hasPending =
                ring_buffer_available_read(mContext.to_host, 0) != 0 ||
                (ring_buffer_available_read(
                     mContext.to_host_large_xfer.ring,
                     &mContext.to_host_large_xfer.view) != 0 &&
                 __atomic_load_n(&mContext.ring_config->transfer_size, __ATOMIC_ACQUIRE) > 0);
            if (hasPending) {
                __atomic_store_n(mContext.host_state, ASG_HOST_STATE_CAN_CONSUME,
                                 __ATOMIC_RELEASE);
                mUnavailableReadCount = 0;
                continue;
            }

            bool sleeping = false;
            do {
                sleeping = false;
                const AsgOnUnavailableReadStatus status = mCallbacks.onUnavailableRead();
                switch (status) {
                    case AsgOnUnavailableReadStatus::kContinue: {
                        mUnavailableReadCount = 0;
                        break;
                    }
                    case AsgOnUnavailableReadStatus::kExit: {
                        __atomic_store_n(mContext.host_state, ASG_HOST_STATE_EXIT,
                                         __ATOMIC_RELEASE);
                        notifyGuestUnconditional();
                        mShouldExit.store(true, std::memory_order_release);
                        mAbortedReadForSnapshot.store(false, std::memory_order_release);
                        return nullptr;
                    }
                    case AsgOnUnavailableReadStatus::kSleep: {
                        sleeping = true;
                        break;
                    }
                    case AsgOnUnavailableReadStatus::kPauseForSnapshot: {
                        onPauseForSnapshot();
                        if (shouldAbortForSnapshot()) {
                            mAbortedReadForSnapshot.store(true, std::memory_order_release);
                            return nullptr;
                        }
                        break;
                    }
                    case AsgOnUnavailableReadStatus::kResumeAfterSnapshot: {
                        onResumeAfterSnapshot();
                        break;
                    }
                }
            } while (sleeping);
            __atomic_store_n(mContext.host_state, ASG_HOST_STATE_CAN_CONSUME, __ATOMIC_RELEASE);
            continue;
        }
    }

    *inout_len = count;
    ++mXmits;
    mTotalRecv += count;

    __atomic_store_n(mContext.host_state, ASG_HOST_STATE_RENDERING, __ATOMIC_RELEASE);
    return (const unsigned char*)buf;
}

void RingStream::type1Read(
    uint32_t available,
    char* begin,
    size_t* count, char** current, const char* ptrEnd) {

    uint32_t xferTotal = available / sizeof(struct asg_type1_xfer);
    if (xferTotal == 0) {
        return;
    }

    if (mType1Xfers.size() < xferTotal) {
        mType1Xfers.resize(xferTotal * 2);
    }

    auto xfersPtr = mType1Xfers.data();

    if (ring_buffer_copy_contents(
            mContext.to_host, 0, xferTotal * sizeof(struct asg_type1_xfer),
            (uint8_t*)xfersPtr) != 0) {
        return;
    }

    uint32_t consumedXfers = 0;
    uint32_t consumedBytes = 0;
    const uint32_t buffer_size = mContext.buffer_size;

    for (uint32_t i = 0; i < xferTotal; ++i) {
        const asg_type1_xfer& xfer = xfersPtr[i];

        // Guest controls offset/size via shared memory; validate against the
        // host-allocated auxiliary buffer before dereferencing.
        if (xfer.offset >= buffer_size || xfer.size > buffer_size - xfer.offset) {
            GFXSTREAM_ERROR("Invalid type1 xfer: offset %u, size %u, buffer_size %u\n",
                            xfer.offset, xfer.size, buffer_size);
            __atomic_store_n(&mContext.ring_config->in_error, 1, __ATOMIC_RELEASE);
            notifyGuestUnconditional();
            break;
        }

        if (xfer.size > static_cast<size_t>(ptrEnd - *current)) {
            // Save in a temp buffer or we'll get stuck
            if (begin == *current && i == 0) {
                const char* src = mContext.buffer + xfer.offset;
                mReadBuffer.resize_noinit(xfer.size);
                memcpy(mReadBuffer.data(), src, xfer.size);
                mReadBufferLeft = xfer.size;
                consumedXfers = 1;
                consumedBytes = xfer.size;
            }
            break;
        }
        const char* src = mContext.buffer + xfer.offset;
        memcpy(*current, src, xfer.size);
        *current += xfer.size;
        *count += xfer.size;
        ++consumedXfers;
        consumedBytes += xfer.size;
    }

    if (consumedXfers > 0) {
        ring_buffer_advance_read(
            mContext.to_host, consumedXfers * sizeof(struct asg_type1_xfer), 1);
        __atomic_fetch_add(&mContext.ring_config->host_consumed_pos, consumedBytes,
                           __ATOMIC_RELEASE);
        maybeNotifyGuest();
    }
}

void RingStream::type2Read(
    uint32_t available,
    size_t* count, char** current,const char* ptrEnd) {

    GFXSTREAM_FATAL("nyi. abort");

    uint32_t xferTotal = available / sizeof(struct asg_type2_xfer);

    if (mType2Xfers.size() < xferTotal) {
        mType2Xfers.resize(xferTotal * 2);
    }

    auto xfersPtr = mType2Xfers.data();

    ring_buffer_copy_contents(
        mContext.to_host, 0, available, (uint8_t*)xfersPtr);

    for (uint32_t i = 0; i < xferTotal; ++i) {

        if (*current + xfersPtr[i].size > ptrEnd) return;

        const char* src =
            mCallbacks.getPtr(xfersPtr[i].physAddr);

        memcpy(*current, src, xfersPtr[i].size);

        ring_buffer_advance_read(
            mContext.to_host, sizeof(struct asg_type1_xfer), 1);

        *current += xfersPtr[i].size;
        *count += xfersPtr[i].size;
    }
}

void RingStream::type3Read(
    uint32_t available,
    uint32_t transferSize,
    size_t* count, char** current, const char* ptrEnd) {

    uint32_t maxCanRead = ptrEnd - *current;
    uint32_t ringAvail = available;
    uint32_t actuallyRead = std::min(ringAvail, std::min(transferSize, maxCanRead));

    // Decrement transfer_size before letting the guest proceed in ring_buffer funcs or we will race
    // to the next time the guest sets transfer_size
    __atomic_fetch_sub(&mContext.ring_config->transfer_size, actuallyRead, __ATOMIC_RELEASE);

    ring_buffer_read_fully_with_abort(
            mContext.to_host_large_xfer.ring,
            &mContext.to_host_large_xfer.view,
            *current, actuallyRead,
            1, &mContext.ring_config->in_error);

    maybeNotifyGuest();

    *current += actuallyRead;
    *count += actuallyRead;
}

void* RingStream::getDmaForReading(uint64_t guest_paddr) {
    return gfxstream::host::g_gfxstream_dma_get_host_addr(guest_paddr);
}

void RingStream::unlockDma(uint64_t guest_paddr) {
    gfxstream::host::g_gfxstream_dma_unlock(guest_paddr);
}

int RingStream::writeFully(const void* buf, size_t len) {
    if (len == 0) {
        return 0;
    }
    void* dstBuf = alloc(len);
    if (!dstBuf) {
        return -1;
    }
    memcpy(dstBuf, buf, len);
    flush();
    return 0;
}

const unsigned char *RingStream::readFully( void *buf, size_t len) {
    GFXSTREAM_FATAL("not intended for use with RingStream");
    return nullptr;
}

void RingStream::onSave(gfxstream::Stream* stream) {
    stream->putBe32(mReadBufferLeft);
    if (mReadBufferLeft > 0) {
        WriteExact(stream, mReadBuffer.data() + mReadBuffer.size() - mReadBufferLeft,
                   mReadBufferLeft);
    }

    if (m_buf != nullptr) {
        if (!gfxstream::host::saveBuffer(stream, mWriteBuffer)) {
            stream->addError("RingStream::onSave: failed to save mWriteBuffer");
        }
    } else {
        stream->putBe32(0);
    }

    stream->putBe32(mUnavailableReadCount);

    mSavedRingConfig = *mContext.ring_config;

    SaveRingConfig(stream, mSavedRingConfig);

    SaveAsgContext(stream, mContext);
}

unsigned char* RingStream::onLoad(gfxstream::Stream* stream) {
    auto resetOnLoadError = [this, stream]() -> unsigned char* {
        mReadBuffer.clear();
        mWriteBuffer.clear();
        mReadBufferLeft = 0;
        m_bufsize = mInitialBufSize;
        m_free = 0;
        if (stream) {
            stream->addError("RingStream::onLoad failed");
        }
        return nullptr;
    };

    if (!stream) {
        return resetOnLoadError();
    }

    const uint32_t maxReadBufBytes = std::max<uint32_t>(mBufSize, kMaxRingStreamIoBufferBytes);
    RenderChannel::Buffer stagedReadBuffer;
    RenderChannel::Buffer stagedWriteBuffer;
    uint32_t stagedUnavailableReadCount = 0;
    struct asg_ring_config stagedRingConfig = {};
    if (!LoadBoundedBuffer(stream, &stagedReadBuffer, maxReadBufBytes) ||
        !LoadBoundedBuffer(stream, &stagedWriteBuffer, kMaxRingStreamIoBufferBytes) ||
        !ReadBe32Exact(stream, &stagedUnavailableReadCount) ||
        !LoadRingConfig(stream, &stagedRingConfig)) {
        return resetOnLoadError();
    }
    if (stagedRingConfig.buffer_size > mBufSize) {
        stagedRingConfig.buffer_size = mBufSize;
    }

    if (!LoadAsgContext(stream, &mContext, mBufSize)) {
        return resetOnLoadError();
    }

    mReadBuffer = std::move(stagedReadBuffer);
    mReadBufferLeft = mReadBuffer.size();
    mWriteBuffer = std::move(stagedWriteBuffer);
    mUnavailableReadCount = stagedUnavailableReadCount;
    mSavedRingConfig = stagedRingConfig;

    if (!mWriteBuffer.empty()) {
        m_bufsize = std::min(m_bufsize, mWriteBuffer.size());
        m_free = std::min(m_free, m_bufsize);
    } else {
        m_bufsize = mInitialBufSize;
        m_free = 0;
    }

    return mWriteBuffer.empty() ? nullptr : reinterpret_cast<unsigned char*>(mWriteBuffer.data());
}

}  // namespace gfxstream
