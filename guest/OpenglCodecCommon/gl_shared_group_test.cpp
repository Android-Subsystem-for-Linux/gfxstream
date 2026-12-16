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

#include "gfxstream/guest/SharedGroupThreadTracker.h"

#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {

void expect(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::exit(1);
    }
}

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
    gfxstream::guest::SharedGroupThreadTracker tracker;
    tracker.noteThread(42);
    expect(!tracker.isMultiThreaded(), "owner thread 42 should stay single-threaded");
    tracker.noteThread(99);
    expect(tracker.isMultiThreaded(), "second thread 99 must flip multi-threaded flag");
    tracker.noteThread(42);
    expect(tracker.isMultiThreaded(), "returning to owner thread must keep multi-threaded sticky");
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

}  // namespace

int main() {
    testSingleThreadStaysFastPath();
    testZeroThreadIdNormalizedToNonZeroTag();
    testSecondThreadPermanentlyEnablesSyncFallback();
    testConcurrentThreadsFlipFlag();
    return 0;
}
