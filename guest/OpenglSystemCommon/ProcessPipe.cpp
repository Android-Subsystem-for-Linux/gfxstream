/*
* Copyright (C) 2016 The Android Open Source Project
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

#include "ProcessPipe.h"

#include <errno.h>
#include <pthread.h>

#include <atomic>
#include <limits>
#include <mutex>

#include "HostConnection.h"

#ifndef __Fuchsia__
#include <qemu_pipe_bp.h>

#include "QemuPipeStream.h"
#include "VirtioGpuPipeStream.h"
#include "gfxstream/common/logging.h"

static QemuPipeStream* sQemuPipeStream = nullptr;
static VirtioGpuPipeStream* sVirtioGpuPipeStream = nullptr;

#endif  // !__Fuchsia__
// sProcUID is a unique ID per process assigned by the host.
// It is different from getpid().
static std::atomic<uint64_t> sProcUID{0};

namespace {

static std::mutex sNeedInitMutex;
static bool sNeedInit = true;

}  // namespace

static bool processPipeDoInit(int streamHandle, HostConnectionType connType,
                              uint32_t noRenderControlEnc) {
    // No need to setup auxiliary pipe stream in this case
    if (noRenderControlEnc) return true;

#if defined(__Fuchsia__)
    (void)streamHandle;
    (void)connType;
    // Note: sProcUID is not initialized.
    GFXSTREAM_ERROR("Fuchsia: requires noRenderControlEnc");
    abort();
#else
    switch (connType) {
        // TODO: Move those over too
        case HOST_CONNECTION_QEMU_PIPE:
        case HOST_CONNECTION_ADDRESS_SPACE:
            sQemuPipeStream = new QemuPipeStream();
            sProcUID.store(sQemuPipeStream->processPipeInit(), std::memory_order_release);
            return true;
        case HOST_CONNECTION_VIRTIO_GPU_PIPE: {
            sVirtioGpuPipeStream = new VirtioGpuPipeStream(4096, streamHandle);
            sProcUID.store(sVirtioGpuPipeStream->processPipeInit(), std::memory_order_release);
            return true;
        }
        case HOST_CONNECTION_VIRTIO_GPU_ADDRESS_SPACE: {
            // Virtio-GPU ASG tracks process lifetime and puid via the host virtio-gpu
            // context ID, so creating an auxiliary VirtioGpuPipeStream is unnecessary.
            sProcUID.store(std::numeric_limits<uint64_t>::max(), std::memory_order_release);
            return true;
        }
        default:
            return false;
    }
#endif
}

bool processPipeInit(int streamHandle, HostConnectionType connType, uint32_t noRenderControlEnc) {
    std::lock_guard<std::mutex> lock(sNeedInitMutex);
    if (sNeedInit) {
        sNeedInit = false;
        return processPipeDoInit(streamHandle, connType, noRenderControlEnc);
    }
    return true;
}

uint64_t getPuid() { return sProcUID.load(std::memory_order_acquire); }
