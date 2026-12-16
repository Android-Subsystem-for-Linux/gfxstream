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

#include <cstddef>
#include <cstring>
#include <sys/types.h>

namespace gfxstream {
namespace guest {

// Coalesces small pipe writes into a mapped virtio-gpu transfer buffer and issues
// transferToHost calls only when the staged delta reaches the flush threshold,
// the buffer fills, or an explicit flush / host read occurs.
class PipeWriteCoalescer {
   public:
    PipeWriteCoalescer(size_t capacity, size_t flushThreshold)
        : m_capacity(capacity), m_flushThreshold(flushThreshold) {}

    size_t flushedPos() const { return m_flushedPos; }
    size_t stagedPos() const { return m_stagedPos; }
    size_t pendingBytes() const { return m_stagedPos - m_flushedPos; }

    void resetAfterWait() {
        m_flushedPos = 0;
        m_stagedPos = 0;
    }

    template <typename FlushFn>
    int flushStaged(FlushFn&& transferToHost) {
        if (m_stagedPos == m_flushedPos) {
            return 0;
        }
        const size_t pending = m_stagedPos - m_flushedPos;
        const int ret = transferToHost(m_flushedPos, pending);
        if (ret != 0) {
            return ret;
        }
        m_flushedPos = m_stagedPos;
        return 0;
    }

    template <typename FlushFn, typename WaitFn>
    int prepareRead(FlushFn&& transferToHost, WaitFn&& waitHost) {
        const int ret = flushStaged(transferToHost);
        if (ret != 0) {
            return ret;
        }
        if (m_flushedPos > 0) {
            waitHost();
            resetAfterWait();
        }
        return 0;
    }

    template <typename FlushFn, typename WaitFn>
    ssize_t write(unsigned char* mapped, const void* buffer, size_t len, FlushFn&& transferToHost,
                  WaitFn&& waitHost) {
        size_t todo = len;
        size_t done = 0;
        const unsigned char* readPtr = reinterpret_cast<const unsigned char*>(buffer);

        while (done < len) {
            size_t avail = m_capacity - m_stagedPos;
            if (avail == 0) {
                const int ret = flushStaged(transferToHost);
                if (ret != 0) {
                    return done > 0 ? static_cast<ssize_t>(done) : static_cast<ssize_t>(ret);
                }
                waitHost();
                resetAfterWait();
                avail = m_capacity;
            }

            const size_t toStage = todo < avail ? todo : avail;
            std::memcpy(mapped + m_stagedPos, readPtr, toStage);
            m_stagedPos += toStage;
            done += toStage;
            readPtr += toStage;
            todo -= toStage;

            if ((m_stagedPos - m_flushedPos) >= m_flushThreshold || m_stagedPos == m_capacity) {
                const int ret = flushStaged(transferToHost);
                if (ret != 0) {
                    return done > 0 ? static_cast<ssize_t>(done) : static_cast<ssize_t>(ret);
                }
                if (m_stagedPos == m_capacity) {
                    waitHost();
                    resetAfterWait();
                }
            }
        }

        return static_cast<ssize_t>(len);
    }

   private:
    size_t m_capacity;
    size_t m_flushThreshold;
    size_t m_flushedPos = 0;
    size_t m_stagedPos = 0;
};

}  // namespace guest
}  // namespace gfxstream
