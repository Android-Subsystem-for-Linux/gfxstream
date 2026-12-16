/*
 * Copyright (C) 2026 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#pragma once

#include <atomic>
#include <cstdint>

namespace gfxstream {
namespace guest {

// Tracks whether a GLSharedGroup has ever been made current on more than one thread.
// Transitions monotonically from single-threaded to multi-threaded so GL2Encoder can
// keep single-thread buffer uploads asynchronous and fall back to synchronous updates
// once a second thread touches the share group.
class SharedGroupThreadTracker {
   public:
    void noteThread(uint64_t threadId) {
        if (m_multiThreaded.load(std::memory_order_relaxed)) {
            return;
        }
        const uint64_t tag = threadId != 0 ? threadId : 1;
        uint64_t expected = 0;
        if (m_ownerThread.compare_exchange_strong(expected, tag, std::memory_order_acq_rel,
                                                  std::memory_order_acquire)) {
            return;
        }
        if (expected != tag) {
            m_multiThreaded.store(true, std::memory_order_release);
        }
    }

    bool isMultiThreaded() const {
        return m_multiThreaded.load(std::memory_order_acquire);
    }

   private:
    std::atomic<uint64_t> m_ownerThread{0};
    std::atomic<bool> m_multiThreaded{false};
};

}  // namespace guest
}  // namespace gfxstream
