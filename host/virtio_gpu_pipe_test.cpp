// Copyright (C) 2026 The Android Open Source Project
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//      http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "virtio_gpu_pipe.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <thread>

#include "gfxstream/host/buffer_queue.h"
#include "gfxstream/synchronization/Lock.h"

namespace gfxstream::base {
// Lightweight host clock implementation for standalone unit tests without pulling
// platform-specific UI/ObjC System backends.
uint64_t getUnixTimeUs() {
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<microseconds>(system_clock::now().time_since_epoch()).count());
}
}  // namespace gfxstream::base

namespace {

using gfxstream::RenderChannel;
using gfxstream::host::BufferQueue;
using gfxstream::host::BufferQueueResult;
using gfxstream::host::VirtioGpuPipe;
using gfxstream::host::VirtioGpuRenderThreadPipe;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::abort();                                                        \
        }                                                                        \
    } while (0)

class QueueBackedChannel final : public RenderChannel {
   public:
    explicit QueueBackedChannel(int capacity)
        : mFromGuest(capacity, mLock), mToGuest(capacity, mLock) {}

    void setEventCallback(EventCallback&&) override {}
    void setWantedEvents(State) override {}
    State state() const override { return State::Empty; }

    IoResult tryWrite(Buffer&& buffer) override {
        gfxstream::base::AutoLock lock(mLock);
        return toIoResult(mFromGuest.tryPushLocked(std::move(buffer)));
    }

    void waitUntilWritable() override {
        gfxstream::base::AutoLock lock(mLock);
        mFromGuest.waitUntilPushableLocked();
    }

    IoResult tryRead(Buffer* buffer) override {
        gfxstream::base::AutoLock lock(mLock);
        return toIoResult(mToGuest.tryPopLocked(buffer));
    }

    IoResult readBefore(Buffer* buffer, Duration waitUntilUs) override {
        gfxstream::base::AutoLock lock(mLock);
        return toIoResult(mToGuest.popLockedBefore(buffer, waitUntilUs));
    }

    void waitUntilReadable() override {
        gfxstream::base::AutoLock lock(mLock);
        mToGuest.waitUntilPopableLocked();
    }

    void stop() override {
        gfxstream::base::AutoLock lock(mLock);
        mFromGuest.closeLocked();
        mToGuest.closeLocked();
    }

    void onSave(gfxstream::Stream*) override {}

    bool pushReplyFromHost(const char* data, size_t len) {
        Buffer buf;
        buf.resize_noinit(len);
        std::memcpy(buf.data(), data, len);
        gfxstream::base::AutoLock lock(mLock);
        return mToGuest.tryPushLocked(std::move(buf)) == BufferQueueResult::Ok;
    }

    bool popRequestOnHost(Buffer* out) {
        gfxstream::base::AutoLock lock(mLock);
        return mFromGuest.tryPopLocked(out) == BufferQueueResult::Ok;
    }

   private:
    static IoResult toIoResult(BufferQueueResult r) {
        switch (r) {
            case BufferQueueResult::Ok:
                return IoResult::Ok;
            case BufferQueueResult::TryAgain:
                return IoResult::TryAgain;
            case BufferQueueResult::Timeout:
                return IoResult::Timeout;
            case BufferQueueResult::Error:
                return IoResult::Error;
        }
        return IoResult::Error;
    }

    gfxstream::base::Lock mLock;
    BufferQueue<Buffer> mFromGuest;
    BufferQueue<Buffer> mToGuest;
};

void testBufferQueueWaitUntilPushableDoesNotHangWhenClosed() {
    gfxstream::base::Lock lock;
    BufferQueue<int> q(2, lock);
    {
        gfxstream::base::AutoLock guard(lock);
        CHECK(q.tryPushLocked(1) == BufferQueueResult::Ok);
        CHECK(q.tryPushLocked(2) == BufferQueueResult::Ok);
        CHECK(!q.canPushLocked());
    }

    std::atomic<bool> returned{false};
    std::thread waiter([&]() {
        gfxstream::base::AutoLock guard(lock);
        q.waitUntilPushableLocked();
        returned.store(true);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    {
        gfxstream::base::AutoLock guard(lock);
        q.closeLocked();
    }
    waiter.join();
    CHECK(returned.load());

    // Calling waitUntilPushableLocked and waitUntilPopableLocked on an
    // already-closed queue must return immediately.
    {
        gfxstream::base::AutoLock guard(lock);
        q.waitUntilPushableLocked();
        q.waitUntilPopableLocked();
    }

    // Blocking waitUntilPopableLocked on an empty open queue must wake on closeLocked().
    BufferQueue<std::string> emptyQ(2, lock);
    std::atomic<bool> popWoke{false};
    std::thread popWaiter([&]() {
        gfxstream::base::AutoLock guard(lock);
        emptyQ.waitUntilPopableLocked();
        popWoke.store(true);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    {
        gfxstream::base::AutoLock guard(lock);
        emptyQ.closeLocked();
    }
    popWaiter.join();
    CHECK(popWoke.load());
}

void testConcurrentWriteWhileReadBlocked() {
    auto channel = std::make_shared<QueueBackedChannel>(4);
    auto pipe = VirtioGpuRenderThreadPipe::CreateWithChannel(1, channel);
    CHECK(pipe != nullptr);

    char readOut[16] = {};
    std::atomic<int> readRc{-1};
    std::thread reader([&]() { readRc.store(pipe->TransferFromHost(readOut, sizeof(readOut))); });

    // Let reader enter blocking readBefore().
    std::this_thread::sleep_for(std::chrono::milliseconds(15));

    // Concurrent TransferToHost must NOT be blocked by TransferFromHost's mReadMutex.
    const auto t0 = std::chrono::steady_clock::now();
    const char payload[] = "ping-cmd";
    CHECK(pipe->TransferToHost(payload, sizeof(payload)) == 0);
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - t0)
                               .count();
    CHECK(elapsedMs < 100);

    RenderChannel::Buffer received;
    CHECK(channel->popRequestOnHost(&received));
    CHECK(received.size() == sizeof(payload));
    CHECK(std::memcmp(received.data(), payload, sizeof(payload)) == 0);

    const char reply[16] = "0123456789abcde";
    CHECK(channel->pushReplyFromHost(reply, sizeof(reply)));
    reader.join();
    CHECK(readRc.load() == 0);
    CHECK(std::memcmp(readOut, reply, sizeof(reply)) == 0);
}

void testCloseWakesBlockedReaderAndFullQueueWriter() {
    // 1. Blocked reader wakes with EIO on Close().
    {
        auto channel = std::make_shared<QueueBackedChannel>(2);
        auto pipe = VirtioGpuRenderThreadPipe::CreateWithChannel(2, channel);
        char buf[8] = {};
        std::atomic<int> rc{-1};
        std::thread reader([&]() { rc.store(pipe->TransferFromHost(buf, sizeof(buf))); });
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        pipe->Close();
        reader.join();
        CHECK(rc.load() == -EIO);
    }

    // 2. Full mFromGuest queue + blocked TransferToHost wakes with -EIO on Close().
    {
        auto channel = std::make_shared<QueueBackedChannel>(2);
        auto pipe = VirtioGpuRenderThreadPipe::CreateWithChannel(3, channel);
        CHECK(pipe->TransferToHost("aa", 2) == 0);
        CHECK(pipe->TransferToHost("bb", 2) == 0);

        std::atomic<int> writeRc{-1};
        std::thread writer([&]() { writeRc.store(pipe->TransferToHost("cc", 2)); });
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        pipe->Close();
        writer.join();
        CHECK(writeRc.load() == -EIO);
    }
}

void testVirtioGpuPipeCloseBeforeLazyInit() {
    VirtioGpuPipe pipe(/*renderer=*/nullptr, 42);
    pipe.Close();
    // Must fail fast with -EIO without touching null renderer or spawning a RenderThread.
    CHECK(pipe.TransferToHost("pipe:opengles", 13) == -EIO);
    char out[4] = {};
    CHECK(pipe.TransferFromHost(out, sizeof(out)) == -EIO);
}

}  // namespace

int main() {
    testBufferQueueWaitUntilPushableDoesNotHangWhenClosed();
    testConcurrentWriteWhileReadBlocked();
    testCloseWakesBlockedReaderAndFullQueueWriter();
    testVirtioGpuPipeCloseBeforeLazyInit();
    return 0;
}
