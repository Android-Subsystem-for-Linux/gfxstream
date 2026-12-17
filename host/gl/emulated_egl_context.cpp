/*
* Copyright (C) 2011 The Android Open Source Project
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
#include "emulated_egl_context.h"

#include <assert.h>

#include "gles_version_detector.h"
#include "OpenGLESDispatch/EGLDispatch.h"
#include "OpenGLESDispatch/GLESv1Dispatch.h"
#include "gfxstream/common/logging.h"
#ifdef __ANDROID__
#include <unistd.h>

#include "OpenGLESDispatch/DispatchTables.h"
#include "color_buffer_gl.h"
#ifndef EGL_SYNC_NATIVE_FENCE_ANDROID
#define EGL_SYNC_NATIVE_FENCE_ANDROID 0x3144
#endif
#endif

#ifndef EGL_CONTEXT_OPENGL_NO_ERROR_KHR
#define EGL_CONTEXT_OPENGL_NO_ERROR_KHR 0x31B3
#endif

namespace gfxstream {
namespace host {
namespace gl {

std::unique_ptr<EmulatedEglContext> EmulatedEglContext::create(
        EGLDisplay display,
        EGLConfig config,
        EGLContext sharedContext,
        HandleType hndl,
        GLESApi version,
        bool noError) {
    return createImpl(display, config, sharedContext, hndl, version, nullptr, noError);
}

std::unique_ptr<EmulatedEglContext> EmulatedEglContext::createImpl(
        EGLDisplay display,
        EGLConfig config,
        EGLContext sharedContext,
        HandleType hndl,
        GLESApi version,
        gfxstream::Stream* stream,
        bool noError) {
    GLESApi clientVersion = version;
    int majorVersion = clientVersion;
    int minorVersion = 0;

    if (version == GLESApi_3_0) {
        majorVersion = 3;
        minorVersion = 0;
    } else if (version == GLESApi_3_1) {
        majorVersion = 3;
        minorVersion = 1;
    } else if (version == GLESApi_3_2) {
        majorVersion = 3;
        minorVersion = 2;
    }

    std::vector<EGLint> contextAttribs = {
        EGL_CONTEXT_CLIENT_VERSION, majorVersion,
        EGL_CONTEXT_MINOR_VERSION_KHR, minorVersion,
    };

    if (shouldEnableCoreProfile()) {
        contextAttribs.push_back(EGL_CONTEXT_OPENGL_PROFILE_MASK_KHR);
        contextAttribs.push_back(EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT_KHR);
    }

    if (noError) {
        contextAttribs.push_back(EGL_CONTEXT_OPENGL_NO_ERROR_KHR);
        contextAttribs.push_back(EGL_TRUE);
    }

    contextAttribs.push_back(EGL_NONE);

    EGLContext context;
    if (stream && s_egl.eglLoadContext) {
        context = s_egl.eglLoadContext(display, &contextAttribs[0], stream);
    } else {
        context = s_egl.eglCreateContext(
            display, config, sharedContext, &contextAttribs[0]);
    }
    if (context == EGL_NO_CONTEXT) {
        GFXSTREAM_ERROR("Failed to create context (EGL_NO_CONTEXT result)");
        return nullptr;
    }

    return std::unique_ptr<EmulatedEglContext>(
        new EmulatedEglContext(display, context, hndl, clientVersion, nullptr));
}

EmulatedEglContext::EmulatedEglContext(EGLDisplay display,
                                       EGLContext context,
                                       HandleType hndl,
                                       GLESApi version,
                                       void* emulatedGLES1Context) :
        mDisplay(display),
        mContext(context),
        mHndl(hndl),
        mVersion(version),
        mContextData() { }

EmulatedEglContext::~EmulatedEglContext() {
#ifdef __ANDROID__
    if (!mTrackedVideoSlots.empty()) {
        if (mContext != EGL_NO_CONTEXT && s_egl.eglGetCurrentContext) {
            EGLContext curCtx = s_egl.eglGetCurrentContext();
            if (curCtx == mContext) {
                flushTrackedVideoSlots(/*isFinish=*/false);
            } else if (s_egl.eglGetCurrentDisplay && s_egl.eglGetCurrentSurface &&
                       s_egl.eglMakeCurrent) {
                EGLDisplay prevDisp = s_egl.eglGetCurrentDisplay();
                EGLSurface prevDraw = s_egl.eglGetCurrentSurface(EGL_DRAW);
                EGLSurface prevRead = s_egl.eglGetCurrentSurface(EGL_READ);
                if (s_egl.eglMakeCurrent(mDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, mContext) ==
                    EGL_TRUE) {
                    flushTrackedVideoSlots(/*isFinish=*/false);
                    if (curCtx != EGL_NO_CONTEXT && prevDisp != EGL_NO_DISPLAY) {
                        s_egl.eglMakeCurrent(prevDisp, prevDraw, prevRead, curCtx);
                    } else {
                        s_egl.eglMakeCurrent(mDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE,
                                             EGL_NO_CONTEXT);
                    }
                }
            }
        }
        for (auto& slot : mTrackedVideoSlots) {
            if (slot) {
                slot->pendingReaders.fetch_sub(1, std::memory_order_acq_rel);
            }
        }
        mTrackedVideoSlots.clear();
    }
#endif
    if (mContext != EGL_NO_CONTEXT) {
        s_egl.eglDestroyContext(mDisplay, mContext);
    }
}

#ifdef __ANDROID__
void EmulatedEglContext::trackPooledVideoSlot(std::shared_ptr<PooledRgbaSlot> slot) {
    if (!slot) {
        return;
    }
    for (const auto& existing : mTrackedVideoSlots) {
        if (existing.get() == slot.get()) {
            return;
        }
    }
    slot->pendingReaders.fetch_add(1, std::memory_order_acq_rel);
    mTrackedVideoSlots.push_back(std::move(slot));
}

void EmulatedEglContext::flushTrackedVideoSlots(bool isFinish, int existingNativeFenceFd) {
    if (mTrackedVideoSlots.empty()) {
        return;
    }

    int fenceFd = -1;
    if (!isFinish) {
        if (existingNativeFenceFd >= 0) {
            fenceFd = dup(existingNativeFenceFd);
        }
        if (fenceFd < 0 && s_egl.eglCreateSyncKHR && s_egl.eglDupNativeFenceFDANDROID &&
            s_egl.eglDestroySyncKHR) {
            EGLSyncKHR sync =
                s_egl.eglCreateSyncKHR(mDisplay, EGL_SYNC_NATIVE_FENCE_ANDROID, nullptr);
            if (sync != EGL_NO_SYNC_KHR) {
                if (mVersion > GLESApi_CM) {
                    s_gles2.glFlush();
                } else {
                    s_gles1.glFlush();
                }
                fenceFd = s_egl.eglDupNativeFenceFDANDROID(mDisplay, sync);
                s_egl.eglDestroySyncKHR(mDisplay, sync);
            }
        }
        if (fenceFd < 0) {
            if (mVersion > GLESApi_CM) {
                s_gles2.glFinish();
            } else {
                s_gles1.glFinish();
            }
        }
    }

    for (auto& slot : mTrackedVideoSlots) {
        if (!slot) {
            continue;
        }
        if (fenceFd >= 0) {
            const int dupFd = dup(fenceFd);
            if (dupFd >= 0) {
                slot->recordReadFence(dupFd);
            } else {
                if (mVersion > GLESApi_CM) {
                    s_gles2.glFinish();
                } else {
                    s_gles1.glFinish();
                }
            }
        }
        // The blitter waits on slot->lastReadFenceFd (or glFinish already completed
        // above), so release this reader reference immediately to avoid starving the
        // pooled RGBA slot ring when a reader context goes idle.
        slot->pendingReaders.fetch_sub(1, std::memory_order_acq_rel);
    }
    mTrackedVideoSlots.clear();

    if (fenceFd >= 0) {
        close(fenceFd);
    }
}
#endif

void EmulatedEglContext::onSave(gfxstream::Stream* stream) {
    stream->putBe32(mHndl);
    stream->putBe32(static_cast<uint32_t>(mVersion));
    assert(s_egl.eglCreateContext);
    if (s_egl.eglSaveContext) {
        s_egl.eglSaveContext(mDisplay, mContext, static_cast<EGLStreamKHR>(stream));
    }
}

std::unique_ptr<EmulatedEglContext> EmulatedEglContext::onLoad(
        gfxstream::Stream* stream,
        EGLDisplay display) {
    HandleType hndl = static_cast<HandleType>(stream->getBe32());
    GLESApi version = static_cast<GLESApi>(stream->getBe32());

    return createImpl(display, (EGLConfig)0, EGL_NO_CONTEXT, hndl, version,
                      stream);
}

GLESApi EmulatedEglContext::clientVersion() const {
    return mVersion;
}

}  // namespace gl
}  // namespace host
}  // namespace gfxstream
