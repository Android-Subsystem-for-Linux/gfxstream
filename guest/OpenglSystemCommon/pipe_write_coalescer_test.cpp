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

#include "PipeWriteCoalescer.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

namespace {

void expect(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::exit(1);
    }
}

struct MockPipe {
    std::vector<unsigned char> mapped;
    std::vector<std::pair<size_t, size_t>> transfers;
    std::vector<unsigned char> received;
    int waits = 0;
    int failNextTransfer = 0;

    explicit MockPipe(size_t cap) : mapped(cap, 0) {}

    int transfer(size_t offset, size_t len) {
        if (failNextTransfer != 0) {
            int err = failNextTransfer;
            failNextTransfer = 0;
            return err;
        }
        transfers.emplace_back(offset, len);
        received.insert(received.end(), mapped.begin() + static_cast<ptrdiff_t>(offset),
                        mapped.begin() + static_cast<ptrdiff_t>(offset + len));
        return 0;
    }

    void wait() { ++waits; }
};

void testCoalescesBelowThresholdUntilExplicitFlush() {
    MockPipe pipe(1024);
    gfxstream::guest::PipeWriteCoalescer coalescer(/*capacity=*/1024, /*flushThreshold=*/256);

    const std::vector<unsigned char> a(64, 0x11);
    const std::vector<unsigned char> b(100, 0x22);
    const std::vector<unsigned char> c(91, 0x33);

    expect(coalescer.write(pipe.mapped.data(), a.data(), a.size(),
                           [&](size_t o, size_t l) { return pipe.transfer(o, l); },
                           [&]() { pipe.wait(); }) == 64,
           "write a should return 64");
    expect(coalescer.write(pipe.mapped.data(), b.data(), b.size(),
                           [&](size_t o, size_t l) { return pipe.transfer(o, l); },
                           [&]() { pipe.wait(); }) == 100,
           "write b should return 100");
    expect(coalescer.write(pipe.mapped.data(), c.data(), c.size(),
                           [&](size_t o, size_t l) { return pipe.transfer(o, l); },
                           [&]() { pipe.wait(); }) == 91,
           "write c should return 91");

    expect(pipe.transfers.empty(), "writes totaling 255 < 256 must not flush yet");
    expect(pipe.waits == 0, "no wait should occur before buffer fills or read");
    expect(coalescer.pendingBytes() == 255, "pending bytes should equal 255");

    expect(coalescer.flushStaged([&](size_t o, size_t l) { return pipe.transfer(o, l); }) == 0,
           "explicit flushStaged should succeed");
    expect(pipe.transfers.size() == 1, "explicit flush must coalesce all 3 writes into 1 transfer");
    expect(pipe.transfers[0].first == 0 && pipe.transfers[0].second == 255,
           "coalesced transfer must span [0, 255)");
    expect(pipe.received.size() == 255 && pipe.received[0] == 0x11 && pipe.received[64] == 0x22 &&
               pipe.received[164] == 0x33,
           "received bytes must preserve order and contents");

    expect(coalescer.flushStaged([&](size_t o, size_t l) { return pipe.transfer(o, l); }) == 0,
           "second flushStaged must be a no-op");
    expect(pipe.transfers.size() == 1, "empty flushStaged must not emit a transfer");
}

void testFlushesAtThresholdAndWrapsCapacity() {
    MockPipe pipe(512);
    gfxstream::guest::PipeWriteCoalescer coalescer(/*capacity=*/512, /*flushThreshold=*/256);

    std::vector<unsigned char> payload(700);
    for (size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<unsigned char>(i & 0xff);
    }

    // First chunk of 200 stays staged; second chunk of 100 crosses 256 threshold without wait.
    expect(coalescer.write(pipe.mapped.data(), payload.data(), 200,
                           [&](size_t o, size_t l) { return pipe.transfer(o, l); },
                           [&]() { pipe.wait(); }) == 200,
           "write 200");
    expect(pipe.transfers.empty(), "200 < 256 must stay staged");

    expect(coalescer.write(pipe.mapped.data(), payload.data() + 200, 100,
                           [&](size_t o, size_t l) { return pipe.transfer(o, l); },
                           [&]() { pipe.wait(); }) == 100,
           "write 100");
    expect(pipe.transfers.size() == 1, "crossing 256 threshold must trigger transfer");
    expect(pipe.transfers[0].first == 0 && pipe.transfers[0].second == 300,
           "first threshold transfer must be [0, 300)");
    expect(pipe.waits == 0, "threshold flush below capacity must not wait");
    expect(coalescer.flushedPos() == 300 && coalescer.stagedPos() == 300,
           "cursor must advance to 300 without overlapping prior un-waited bytes");

    // Writing remaining 400 fills [300, 512) -> transfer(300, 212) + wait() -> stages [0, 188).
    expect(coalescer.write(pipe.mapped.data(), payload.data() + 300, 400,
                           [&](size_t o, size_t l) { return pipe.transfer(o, l); },
                           [&]() { pipe.wait(); }) == 400,
           "write 400 wrapping capacity");
    expect(pipe.transfers.size() == 2, "filling capacity must flush tail [300, 512)");
    expect(pipe.transfers[1].first == 300 && pipe.transfers[1].second == 212,
           "tail transfer must be [300, 512)");
    expect(pipe.waits == 1, "filling capacity must call wait once");
    expect(coalescer.flushedPos() == 0 && coalescer.stagedPos() == 188,
           "remaining 188 bytes must stay staged at offset 0");

    // Host read prepares by flushing [0, 188) and waiting before transferFromHost.
    expect(coalescer.prepareRead([&](size_t o, size_t l) { return pipe.transfer(o, l); },
                                 [&]() { pipe.wait(); }) == 0,
           "prepareRead should succeed");
    expect(pipe.transfers.size() == 3, "prepareRead must flush staged tail");
    expect(pipe.transfers[2].first == 0 && pipe.transfers[2].second == 188,
           "prepareRead transfer must be [0, 188)");
    expect(pipe.waits == 2, "prepareRead must wait after flushing");
    expect(coalescer.flushedPos() == 0 && coalescer.stagedPos() == 0,
           "prepareRead must reset cursors to 0");
    expect(pipe.received == payload, "concatenated host transfers must match original 700-byte payload");
}

void testTransferErrorLeavesFlushedPosUnchanged() {
    MockPipe pipe(512);
    gfxstream::guest::PipeWriteCoalescer coalescer(/*capacity=*/512, /*flushThreshold=*/128);
    const std::vector<unsigned char> data(128, 0x5a);
    pipe.failNextTransfer = -5;

    const ssize_t ret = coalescer.write(pipe.mapped.data(), data.data(), data.size(),
                                        [&](size_t o, size_t l) { return pipe.transfer(o, l); },
                                        [&]() { pipe.wait(); });
    expect(ret == 128, "partial/staged write returns bytes copied into staging buffer");
    expect(coalescer.flushedPos() == 0 && coalescer.stagedPos() == 128,
           "failed transfer must keep pending bytes unstamped so retry flushes them");

    expect(coalescer.flushStaged([&](size_t o, size_t l) { return pipe.transfer(o, l); }) == 0,
           "retry flush must succeed");
    expect(pipe.transfers.size() == 1 && pipe.received == data,
           "retry flush must deliver the previously unstamped bytes");
}

}  // namespace

int main() {
    testCoalescesBelowThresholdUntilExplicitFlush();
    testFlushesAtThresholdAndWrapsCapacity();
    testTransferErrorLeavesFlushedPosUnchanged();
    return 0;
}
