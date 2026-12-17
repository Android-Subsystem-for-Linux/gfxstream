// Copyright (C) 2026 The Android Open Source Project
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

#ifndef COMMON_EXTERNAL_BUFFER_STORAGE_H
#define COMMON_EXTERNAL_BUFFER_STORAGE_H

#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

#include <cstdint>

namespace gfxstream {
namespace host {
namespace gl {

// One-time hardware coherency probe for cross-process AHardwareBuffer-backed
// GL_EXT_buffer_storage. Safe to call repeatedly; results are cached via
// std::call_once. Always returns false on non-Android hosts or when
// ASL_DISABLE_EXTERNAL_BUFFER_STORAGE=1 is set.
bool probeExternalBufferStorageSupport(const char* glExtensions);

// Returns true iff the one-time probe succeeded.
bool isExternalBufferStorageSupported();

// Validates GL_EXT_buffer_storage <flags>.
bool validateBufferStorageFlags(GLbitfield flags);

struct ExternalBufferAllocation {
    void* ahb = nullptr;
    uint64_t alignedSize = 0;
    uint64_t blobId = 0;
};

// Allocates a page-aligned AHardwareBuffer(BLOB), binds it to the currently
// bound native GL buffer on |target| via glBufferStorageExternalEXT(offset=0,
// size=|size|, flags=|flags|), and registers a transfer ref in
// ExternalObjectManager for the current virtio-gpu context.
// Returns GL_NO_ERROR on success or a GL error code (e.g. GL_OUT_OF_MEMORY,
// GL_INVALID_OPERATION, GL_INVALID_VALUE) on failure with no leaked resources.
GLenum allocateAndBindExternalBuffer(GLenum target,
                                     GLsizeiptr size,
                                     GLbitfield flags,
                                     GLenum (*getNativeGlError)(),
                                     ExternalBufferAllocation* outAlloc);

// Releases the host AHardwareBuffer ref held by GLESbuffer and returns its
// bytes to the global quota.
void releaseExternalBufferAhb(void* ahb, uint64_t alignedSize);

}  // namespace gl
}  // namespace host
}  // namespace gfxstream

#endif  // COMMON_EXTERNAL_BUFFER_STORAGE_H
