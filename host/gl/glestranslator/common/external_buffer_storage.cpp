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

#include "common/external_buffer_storage.h"

#include <atomic>
#include <cinttypes>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include "gfxstream/common/logging.h"
#include "gfxstream/host/external_object_manager.h"

#ifdef __ANDROID__
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl31.h>
#include <android/hardware_buffer.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "common/gl_dispatch.h"
#endif

#ifndef GL_MAP_READ_BIT
#define GL_MAP_READ_BIT 0x0001
#endif
#ifndef GL_MAP_WRITE_BIT
#define GL_MAP_WRITE_BIT 0x0002
#endif
#ifndef GL_MAP_PERSISTENT_BIT_EXT
#define GL_MAP_PERSISTENT_BIT_EXT 0x0040
#endif
#ifndef GL_MAP_COHERENT_BIT_EXT
#define GL_MAP_COHERENT_BIT_EXT 0x0080
#endif
#ifndef GL_DYNAMIC_STORAGE_BIT_EXT
#define GL_DYNAMIC_STORAGE_BIT_EXT 0x0100
#endif
#ifndef GL_CLIENT_STORAGE_BIT_EXT
#define GL_CLIENT_STORAGE_BIT_EXT 0x0200
#endif
#ifndef GL_CLIENT_MAPPED_BUFFER_BARRIER_BIT_EXT
#define GL_CLIENT_MAPPED_BUFFER_BARRIER_BIT_EXT 0x00004000
#endif
#ifndef EGL_OPENGL_ES3_BIT
#define EGL_OPENGL_ES3_BIT 0x00000040
#endif

namespace gfxstream {
namespace host {
namespace gl {

bool validateBufferStorageFlags(GLbitfield flags) {
    constexpr GLbitfield kValidMask = GL_DYNAMIC_STORAGE_BIT_EXT | GL_MAP_READ_BIT |
                                      GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT_EXT |
                                      GL_MAP_COHERENT_BIT_EXT | GL_CLIENT_STORAGE_BIT_EXT;
    if ((flags & ~kValidMask) != 0) {
        return false;
    }
    if ((flags & GL_MAP_PERSISTENT_BIT_EXT) != 0 &&
        (flags & (GL_MAP_READ_BIT | GL_MAP_WRITE_BIT)) == 0) {
        return false;
    }
    if ((flags & GL_MAP_COHERENT_BIT_EXT) != 0 && (flags & GL_MAP_PERSISTENT_BIT_EXT) == 0) {
        return false;
    }
    return true;
}

#ifndef __ANDROID__

bool probeExternalBufferStorageSupport(const char* /*glExtensions*/) { return false; }

bool isExternalBufferStorageSupported() { return false; }

GLenum allocateAndBindExternalBuffer(GLenum /*target*/,
                                     GLsizeiptr /*size*/,
                                     GLbitfield /*flags*/,
                                     GLenum (*/*getNativeGlError*/)(),
                                     ExternalBufferAllocation* /*outAlloc*/) {
    return GL_INVALID_OPERATION;
}

void releaseExternalBufferAhb(void* /*ahb*/, uint64_t /*alignedSize*/) {}

#else  // __ANDROID__

namespace {

constexpr uint32_t kMaxActiveExternalBuffers = 64;
constexpr uint64_t kMaxTotalExternalBufferBytes = 256ULL * 1024ULL * 1024ULL;
constexpr uint64_t kMaxSingleExternalBufferBytes = 128ULL * 1024ULL * 1024ULL;
constexpr uint64_t kExternalBufferBlobIdBase = 0x4000000000000000ULL;

struct AndroidNativeHandleHeader {
    int version;
    int numFds;
    int numInts;
};

using PfnGetNativeHandle = const AndroidNativeHandleHeader* (*)(const AHardwareBuffer*);
using PfnEglGetNativeClientBufferANDROID = EGLClientBuffer (*)(const AHardwareBuffer*);
using PfnGlBufferStorageExternalEXT = void (*)(GLenum target,
                                               GLintptr offset,
                                               GLsizeiptr size,
                                               GLeglClientBufferEXT clientBuffer,
                                               GLbitfield flags);

std::once_flag sProbeOnce;
std::atomic<bool> sProbeSupported{false};
uint64_t sSelectedAhbUsage = 0;
PfnGetNativeHandle sGetNativeHandle = nullptr;
PfnEglGetNativeClientBufferANDROID sEglGetNativeClientBuffer = nullptr;
PfnGlBufferStorageExternalEXT sGlBufferStorageExternalEXT = nullptr;

std::mutex sQuotaMutex;
uint32_t sActiveBuffers = 0;
uint64_t sActiveBytes = 0;
std::atomic<uint64_t> sNextExternalBlobId{kExternalBufferBlobIdBase};

bool hasToken(const char* exts, const char* token) {
    if (!exts || !token || !token[0]) {
        return false;
    }
    const size_t tokenLen = std::strlen(token);
    const char* cur = exts;
    while (*cur != '\0') {
        while (*cur == ' ') {
            ++cur;
        }
        if (*cur == '\0') {
            break;
        }
        const char* end = cur;
        while (*end != '\0' && *end != ' ') {
            ++end;
        }
        if (static_cast<size_t>(end - cur) == tokenLen && std::memcmp(cur, token, tokenLen) == 0) {
            return true;
        }
        cur = end;
    }
    return false;
}

bool isDmabufFd(int fd, uint64_t* outSize) {
    char procPath[64];
    std::snprintf(procPath, sizeof(procPath), "/proc/self/fd/%d", fd);
    char linkBuf[256];
    const ssize_t n = readlink(procPath, linkBuf, sizeof(linkBuf) - 1);
    if (n <= 0) {
        return false;
    }
    linkBuf[n] = '\0';
    if (std::strstr(linkBuf, "dmabuf") == nullptr) {
        return false;
    }
    const off_t endPos = lseek(fd, 0, SEEK_END);
    (void)lseek(fd, 0, SEEK_SET);
    if (endPos <= 0) {
        return false;
    }
    if (outSize) {
        *outSize = static_cast<uint64_t>(endPos);
    }
    return true;
}

int extractPrimaryDmabufFd(AHardwareBuffer* ahb, uint64_t expectedBytes) {
    if (!ahb || !sGetNativeHandle) {
        return -1;
    }
    const AndroidNativeHandleHeader* nh = sGetNativeHandle(ahb);
    if (!nh || nh->numFds <= 0 || nh->numFds > 64) {
        return -1;
    }
    const int* fds = reinterpret_cast<const int*>(reinterpret_cast<const uint8_t*>(nh) +
                                                  sizeof(AndroidNativeHandleHeader));
    int chosen = -1;
    int largestFd = -1;
    uint64_t largestSize = 0;
    for (int i = 0; i < nh->numFds; ++i) {
        const int fd = fds[i];
        if (fd < 0) {
            continue;
        }
        uint64_t sz = 0;
        if (!isDmabufFd(fd, &sz)) {
            continue;
        }
        if (largestFd < 0 || sz > largestSize) {
            largestFd = fd;
            largestSize = sz;
        }
        if (sz >= expectedBytes) {
            chosen = fd;
            break;
        }
    }
    if (chosen < 0) {
        chosen = largestFd;
    }
    if (chosen < 0) {
        return -1;
    }
    return fcntl(chosen, F_DUPFD_CLOEXEC, 0);
}

struct NativeEglProcs {
    EGLDisplay (*eglGetCurrentDisplay)() = nullptr;
    EGLSurface (*eglGetCurrentSurface)(EGLint) = nullptr;
    EGLContext (*eglGetCurrentContext)() = nullptr;
    EGLDisplay (*eglGetDisplay)(EGLNativeDisplayType) = nullptr;
    EGLBoolean (*eglInitialize)(EGLDisplay, EGLint*, EGLint*) = nullptr;
    const char* (*eglQueryString)(EGLDisplay, EGLint) = nullptr;
    EGLBoolean (*eglChooseConfig)(EGLDisplay, const EGLint*, EGLConfig*, EGLint, EGLint*) = nullptr;
    EGLSurface (*eglCreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint*) = nullptr;
    EGLBoolean (*eglDestroySurface)(EGLDisplay, EGLSurface) = nullptr;
    EGLContext (*eglCreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint*) = nullptr;
    EGLBoolean (*eglDestroyContext)(EGLDisplay, EGLContext) = nullptr;
    EGLBoolean (*eglMakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext) = nullptr;
    __eglMustCastToProperFunctionPointerType (*eglGetProcAddress)(const char*) = nullptr;
};

template <typename Fn>
bool loadSym(void* lib, const char* name, Fn* out) {
    void* sym = dlsym(lib, name);
    if (!sym) {
        return false;
    }
    *out = reinterpret_cast<Fn>(sym);
    return true;
}

bool hasRequiredGlesDispatchProcs() {
    return GLDispatch::glGenBuffers && GLDispatch::glDeleteBuffers && GLDispatch::glBindBuffer &&
           GLDispatch::glBufferSubData && GLDispatch::glGenTextures &&
           GLDispatch::glDeleteTextures && GLDispatch::glBindTexture &&
           GLDispatch::glTexStorage2D && GLDispatch::glGenFramebuffers &&
           GLDispatch::glDeleteFramebuffers && GLDispatch::glBindFramebuffer &&
           GLDispatch::glFramebufferTexture2D && GLDispatch::glCheckFramebufferStatus &&
           GLDispatch::glViewport && GLDispatch::glClearColor && GLDispatch::glClear &&
           GLDispatch::glCreateShader && GLDispatch::glShaderSource &&
           GLDispatch::glCompileShader && GLDispatch::glGetShaderiv &&
           GLDispatch::glDeleteShader && GLDispatch::glCreateProgram &&
           GLDispatch::glAttachShader && GLDispatch::glLinkProgram &&
           GLDispatch::glGetProgramiv && GLDispatch::glDeleteProgram &&
           GLDispatch::glUseProgram && GLDispatch::glGenVertexArrays &&
           GLDispatch::glDeleteVertexArrays && GLDispatch::glBindVertexArray &&
           GLDispatch::glEnableVertexAttribArray && GLDispatch::glVertexAttribPointer &&
           GLDispatch::glDrawArrays && GLDispatch::glFinish && GLDispatch::glReadPixels &&
           GLDispatch::glBindBufferBase && GLDispatch::glDispatchCompute &&
           GLDispatch::glMemoryBarrier && GLDispatch::glGetError;
}

GLuint compileShader(GLenum type, const char* src) {
    GLuint shader = GLDispatch::glCreateShader(type);
    if (!shader) {
        return 0;
    }
    GLDispatch::glShaderSource(shader, 1, &src, nullptr);
    GLDispatch::glCompileShader(shader);
    GLint ok = 0;
    GLDispatch::glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        GLDispatch::glDeleteShader(shader);
        return 0;
    }
    return shader;
}

GLuint linkGraphicsProgram(const char* vsSrc, const char* fsSrc) {
    GLuint vs = compileShader(GL_VERTEX_SHADER, vsSrc);
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, fsSrc);
    if (!vs || !fs) {
        if (vs) GLDispatch::glDeleteShader(vs);
        if (fs) GLDispatch::glDeleteShader(fs);
        return 0;
    }
    GLuint prog = GLDispatch::glCreateProgram();
    GLDispatch::glAttachShader(prog, vs);
    GLDispatch::glAttachShader(prog, fs);
    GLDispatch::glLinkProgram(prog);
    GLDispatch::glDeleteShader(vs);
    GLDispatch::glDeleteShader(fs);
    GLint ok = 0;
    GLDispatch::glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        GLDispatch::glDeleteProgram(prog);
        return 0;
    }
    return prog;
}

GLuint linkComputeProgram(const char* csSrc) {
    GLuint cs = compileShader(GL_COMPUTE_SHADER, csSrc);
    if (!cs) {
        return 0;
    }
    GLuint prog = GLDispatch::glCreateProgram();
    GLDispatch::glAttachShader(prog, cs);
    GLDispatch::glLinkProgram(prog);
    GLDispatch::glDeleteShader(cs);
    GLint ok = 0;
    GLDispatch::glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        GLDispatch::glDeleteProgram(prog);
        return 0;
    }
    return prog;
}

struct ProbeVertex {
    float x;
    float y;
    float r;
    float g;
    float b;
    float a;
};

void fillFullscreenTriangle(ProbeVertex* out, float r, float g, float b, float a) {
    out[0] = {-1.0f, -1.0f, r, g, b, a};
    out[1] = {3.0f, -1.0f, r, g, b, a};
    out[2] = {-1.0f, 3.0f, r, g, b, a};
}

bool runCoherencyProbeForUsage(uint64_t ahbUsage) {
    constexpr uint32_t kProbeBytes = 65536;
    AHardwareBuffer_Desc desc = {};
    desc.width = kProbeBytes;
    desc.height = 1;
    desc.layers = 1;
    desc.format = AHARDWAREBUFFER_FORMAT_BLOB;
    desc.usage = ahbUsage;

    if (!AHardwareBuffer_isSupported(&desc)) {
        GFXSTREAM_INFO("External buffer probe: AHardwareBuffer_isSupported=0 for usage=0x%" PRIx64,
                       ahbUsage);
        return false;
    }

    AHardwareBuffer* ahb = nullptr;
    if (AHardwareBuffer_allocate(&desc, &ahb) != 0 || !ahb) {
        GFXSTREAM_INFO("External buffer probe: AHardwareBuffer_allocate failed for usage=0x%" PRIx64,
                       ahbUsage);
        return false;
    }

    int dmabufFd = -1;
    void* mapped = MAP_FAILED;
    GLuint buf = 0;
    GLuint vao = 0;
    GLuint tex = 0;
    GLuint fbo = 0;
    GLuint gfxProg = 0;
    GLuint compProg = 0;

    auto cleanup = [&]() {
        if (compProg) GLDispatch::glDeleteProgram(compProg);
        if (gfxProg) GLDispatch::glDeleteProgram(gfxProg);
        if (fbo) GLDispatch::glDeleteFramebuffers(1, &fbo);
        if (tex) GLDispatch::glDeleteTextures(1, &tex);
        if (vao) GLDispatch::glDeleteVertexArrays(1, &vao);
        if (buf) GLDispatch::glDeleteBuffers(1, &buf);
        if (mapped != MAP_FAILED) munmap(mapped, kProbeBytes);
        if (dmabufFd >= 0) close(dmabufFd);
        if (ahb) AHardwareBuffer_release(ahb);
    };

    dmabufFd = extractPrimaryDmabufFd(ahb, kProbeBytes);
    if (dmabufFd < 0) {
        GFXSTREAM_INFO("External buffer probe: failed to extract dmabuf fd for usage=0x%" PRIx64,
                       ahbUsage);
        cleanup();
        return false;
    }

    mapped = mmap(nullptr, kProbeBytes, PROT_READ | PROT_WRITE, MAP_SHARED, dmabufFd, 0);
    if (mapped == MAP_FAILED) {
        GFXSTREAM_INFO("External buffer probe: mmap failed for usage=0x%" PRIx64, ahbUsage);
        cleanup();
        return false;
    }

    EGLClientBuffer clientBuf = sEglGetNativeClientBuffer(ahb);
    if (!clientBuf) {
        GFXSTREAM_INFO("External buffer probe: eglGetNativeClientBufferANDROID returned null");
        cleanup();
        return false;
    }

    while (GLDispatch::glGetError() != GL_NO_ERROR) {
    }

    GLDispatch::glGenBuffers(1, &buf);
    GLDispatch::glBindBuffer(GL_ARRAY_BUFFER, buf);
    constexpr GLbitfield kStorageFlags = GL_DYNAMIC_STORAGE_BIT_EXT | GL_MAP_READ_BIT |
                                         GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT_EXT |
                                         GL_MAP_COHERENT_BIT_EXT;
    sGlBufferStorageExternalEXT(GL_ARRAY_BUFFER, 0, kProbeBytes, clientBuf, kStorageFlags);
    GLenum err = GLDispatch::glGetError();
    if (err != GL_NO_ERROR) {
        GFXSTREAM_INFO("External buffer probe: glBufferStorageExternalEXT failed err=0x%x "
                       "for usage=0x%" PRIx64,
                       err, ahbUsage);
        cleanup();
        return false;
    }

    static const char* kVsSrc =
        "#version 300 es\n"
        "layout(location = 0) in vec2 aPos;\n"
        "layout(location = 1) in vec4 aColor;\n"
        "out vec4 vColor;\n"
        "void main() {\n"
        "    vColor = aColor;\n"
        "    gl_Position = vec4(aPos, 0.0, 1.0);\n"
        "}\n";
    static const char* kFsSrc =
        "#version 300 es\n"
        "precision mediump float;\n"
        "in vec4 vColor;\n"
        "out vec4 fragColor;\n"
        "void main() {\n"
        "    fragColor = vColor;\n"
        "}\n";
    static const char* kCsSrc =
        "#version 310 es\n"
        "layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;\n"
        "layout(std430, binding = 0) coherent buffer ProbeBuf {\n"
        "    uint words[];\n"
        "};\n"
        "void main() {\n"
        "    words[1024] = 0xA55A1337u;\n"
        "    words[1025] = 0xCAFEBABEu;\n"
        "}\n";

    gfxProg = linkGraphicsProgram(kVsSrc, kFsSrc);
    compProg = linkComputeProgram(kCsSrc);
    if (!gfxProg || !compProg) {
        GFXSTREAM_INFO("External buffer probe: shader compilation failed");
        cleanup();
        return false;
    }

    GLDispatch::glGenTextures(1, &tex);
    GLDispatch::glBindTexture(GL_TEXTURE_2D, tex);
    GLDispatch::glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 4, 4);
    GLDispatch::glGenFramebuffers(1, &fbo);
    GLDispatch::glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    GLDispatch::glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    if (GLDispatch::glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        cleanup();
        return false;
    }

    GLDispatch::glGenVertexArrays(1, &vao);
    GLDispatch::glBindVertexArray(vao);
    GLDispatch::glBindBuffer(GL_ARRAY_BUFFER, buf);
    GLDispatch::glEnableVertexAttribArray(0);
    GLDispatch::glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(ProbeVertex),
                                      reinterpret_cast<const void*>(0));
    GLDispatch::glEnableVertexAttribArray(1);
    GLDispatch::glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(ProbeVertex),
                                      reinterpret_cast<const void*>(2 * sizeof(float)));

    GLDispatch::glViewport(0, 0, 4, 4);
    GLDispatch::glUseProgram(gfxProg);

    auto drawAndReadPixel = [&](uint8_t outPixel[4]) -> bool {
        GLDispatch::glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        GLDispatch::glClear(GL_COLOR_BUFFER_BIT);
        GLDispatch::glDrawArrays(GL_TRIANGLES, 0, 3);
        GLDispatch::glFinish();
        GLDispatch::glReadPixels(2, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, outPixel);
        return GLDispatch::glGetError() == GL_NO_ERROR;
    };

    // Test (a): 2-frame CPU direct-mmap write -> GPU VBO draw -> FBO readback.
    ProbeVertex verts[3];
    fillFullscreenTriangle(verts, 1.0f, 0.0f, 0.0f, 1.0f);
    std::memcpy(mapped, verts, sizeof(verts));
    std::atomic_thread_fence(std::memory_order_release);
    uint8_t px[4] = {};
    if (!drawAndReadPixel(px) || px[0] < 250 || px[1] > 5 || px[2] > 5 || px[3] < 250) {
        GFXSTREAM_INFO("External buffer probe (a1 RED) failed usage=0x%" PRIx64
                       " px=(%u,%u,%u,%u)",
                       ahbUsage, px[0], px[1], px[2], px[3]);
        cleanup();
        return false;
    }

    fillFullscreenTriangle(verts, 0.0f, 1.0f, 0.0f, 1.0f);
    std::memcpy(mapped, verts, sizeof(verts));
    std::atomic_thread_fence(std::memory_order_release);
    if (!drawAndReadPixel(px) || px[0] > 5 || px[1] < 250 || px[2] > 5 || px[3] < 250) {
        GFXSTREAM_INFO("External buffer probe (a2 GREEN) failed usage=0x%" PRIx64
                       " px=(%u,%u,%u,%u)",
                       ahbUsage, px[0], px[1], px[2], px[3]);
        cleanup();
        return false;
    }

    // Test (b): glBufferSubData on external AHB buffer -> GPU draw -> FBO readback.
    fillFullscreenTriangle(verts, 0.0f, 0.0f, 1.0f, 1.0f);
    GLDispatch::glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(verts), verts);
    if (!drawAndReadPixel(px) || px[0] > 5 || px[1] > 5 || px[2] < 250 || px[3] < 250) {
        GFXSTREAM_INFO("External buffer probe (b BLUE glBufferSubData) failed usage=0x%" PRIx64
                       " px=(%u,%u,%u,%u)",
                       ahbUsage, px[0], px[1], px[2], px[3]);
        cleanup();
        return false;
    }

    // Test (c): GPU compute coherent SSBO write -> CLIENT_MAPPED_BUFFER_BARRIER_BIT_EXT ->
    // glFinish() -> CPU direct-mmap readback on a previously CPU-touched cache line.
    volatile uint32_t* words = static_cast<volatile uint32_t*>(mapped) + 1024;
    words[0] = 0x11223344u;
    words[1] = 0x55667788u;
    const uint32_t warmRead = words[0] ^ words[1];
    (void)warmRead;
    std::atomic_thread_fence(std::memory_order_seq_cst);

    GLDispatch::glUseProgram(compProg);
    GLDispatch::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buf);
    GLDispatch::glDispatchCompute(1, 1, 1);
    GLDispatch::glMemoryBarrier(GL_CLIENT_MAPPED_BUFFER_BARRIER_BIT_EXT);
    GLDispatch::glFinish();
    if (GLDispatch::glGetError() != GL_NO_ERROR) {
        GFXSTREAM_INFO("External buffer probe (c compute) GL error for usage=0x%" PRIx64, ahbUsage);
        cleanup();
        return false;
    }
    std::atomic_thread_fence(std::memory_order_acquire);
    const uint32_t w0 = words[0];
    const uint32_t w1 = words[1];
    if (w0 != 0xA55A1337u || w1 != 0xCAFEBABEu) {
        GFXSTREAM_INFO("External buffer probe (c GPU->CPU coherency) failed usage=0x%" PRIx64
                       " got=(0x%08x, 0x%08x)",
                       ahbUsage, w0, w1);
        cleanup();
        return false;
    }

    cleanup();
    return true;
}

void runStartupProbeOnce(const char* glExtensions) {
    const char* disableEnv = std::getenv("ASL_DISABLE_EXTERNAL_BUFFER_STORAGE");
    if (disableEnv && std::strcmp(disableEnv, "1") == 0) {
        GFXSTREAM_INFO("External AHB GL_EXT_buffer_storage disabled by "
                       "ASL_DISABLE_EXTERNAL_BUFFER_STORAGE=1");
        return;
    }

    if (!hasToken(glExtensions, "GL_EXT_buffer_storage") ||
        !hasToken(glExtensions, "GL_EXT_external_buffer")) {
        GFXSTREAM_INFO("External AHB GL_EXT_buffer_storage unavailable: host GL extensions "
                       "missing GL_EXT_buffer_storage or GL_EXT_external_buffer");
        return;
    }

    void* nwLib = dlopen("libnativewindow.so", RTLD_LAZY | RTLD_LOCAL);
    if (!nwLib || !loadSym(nwLib, "AHardwareBuffer_getNativeHandle", &sGetNativeHandle)) {
        GFXSTREAM_INFO("External AHB GL_EXT_buffer_storage unavailable: "
                       "AHardwareBuffer_getNativeHandle not resolved");
        return;
    }

    void* eglLib = dlopen("libEGL.so", RTLD_LAZY | RTLD_LOCAL);
    if (!eglLib) {
        return;
    }
    NativeEglProcs egl = {};
    if (!loadSym(eglLib, "eglGetCurrentDisplay", &egl.eglGetCurrentDisplay) ||
        !loadSym(eglLib, "eglGetCurrentSurface", &egl.eglGetCurrentSurface) ||
        !loadSym(eglLib, "eglGetCurrentContext", &egl.eglGetCurrentContext) ||
        !loadSym(eglLib, "eglGetDisplay", &egl.eglGetDisplay) ||
        !loadSym(eglLib, "eglInitialize", &egl.eglInitialize) ||
        !loadSym(eglLib, "eglQueryString", &egl.eglQueryString) ||
        !loadSym(eglLib, "eglChooseConfig", &egl.eglChooseConfig) ||
        !loadSym(eglLib, "eglCreatePbufferSurface", &egl.eglCreatePbufferSurface) ||
        !loadSym(eglLib, "eglDestroySurface", &egl.eglDestroySurface) ||
        !loadSym(eglLib, "eglCreateContext", &egl.eglCreateContext) ||
        !loadSym(eglLib, "eglDestroyContext", &egl.eglDestroyContext) ||
        !loadSym(eglLib, "eglMakeCurrent", &egl.eglMakeCurrent) ||
        !loadSym(eglLib, "eglGetProcAddress", &egl.eglGetProcAddress)) {
        return;
    }

    const EGLDisplay prevDpy = egl.eglGetCurrentDisplay();
    const EGLSurface prevDraw = egl.eglGetCurrentSurface(EGL_DRAW);
    const EGLSurface prevRead = egl.eglGetCurrentSurface(EGL_READ);
    const EGLContext prevCtx = egl.eglGetCurrentContext();

    EGLDisplay dpy = prevDpy;
    if (dpy == EGL_NO_DISPLAY) {
        dpy = egl.eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (dpy == EGL_NO_DISPLAY || !egl.eglInitialize(dpy, nullptr, nullptr)) {
            return;
        }
    }

    const char* eglExts = egl.eglQueryString(dpy, EGL_EXTENSIONS);
    if (!hasToken(eglExts, "EGL_ANDROID_get_native_client_buffer")) {
        GFXSTREAM_INFO("External AHB GL_EXT_buffer_storage unavailable: "
                       "EGL_ANDROID_get_native_client_buffer missing");
        return;
    }

    sEglGetNativeClientBuffer = reinterpret_cast<PfnEglGetNativeClientBufferANDROID>(
        egl.eglGetProcAddress("eglGetNativeClientBufferANDROID"));
    sGlBufferStorageExternalEXT = reinterpret_cast<PfnGlBufferStorageExternalEXT>(
        egl.eglGetProcAddress("glBufferStorageExternalEXT"));
    if (!sEglGetNativeClientBuffer || !sGlBufferStorageExternalEXT) {
        GFXSTREAM_INFO("External AHB GL_EXT_buffer_storage unavailable: "
                       "eglGetNativeClientBufferANDROID or glBufferStorageExternalEXT null");
        return;
    }

    if (!hasRequiredGlesDispatchProcs()) {
        return;
    }

    const EGLint cfgAttribs[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_NONE,
    };
    EGLConfig cfg = nullptr;
    EGLint numCfg = 0;
    if (!egl.eglChooseConfig(dpy, cfgAttribs, &cfg, 1, &numCfg) || numCfg < 1) {
        return;
    }

    const EGLint pbAttribs[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    EGLSurface scratchSurf = egl.eglCreatePbufferSurface(dpy, cfg, pbAttribs);
    if (scratchSurf == EGL_NO_SURFACE) {
        return;
    }

    const EGLint ctxAttribs32[] = {
        EGL_CONTEXT_MAJOR_VERSION, 3,
        EGL_CONTEXT_MINOR_VERSION, 2,
        EGL_NONE,
    };
    const EGLint ctxAttribs31[] = {
        EGL_CONTEXT_MAJOR_VERSION, 3,
        EGL_CONTEXT_MINOR_VERSION, 1,
        EGL_NONE,
    };
    EGLContext scratchCtx = egl.eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctxAttribs32);
    if (scratchCtx == EGL_NO_CONTEXT) {
        scratchCtx = egl.eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctxAttribs31);
    }
    if (scratchCtx == EGL_NO_CONTEXT) {
        egl.eglDestroySurface(dpy, scratchSurf);
        return;
    }

    struct ScopedRestoreEgl {
        const NativeEglProcs& egl;
        EGLDisplay dpy;
        EGLDisplay prevDpy;
        EGLSurface prevDraw;
        EGLSurface prevRead;
        EGLContext prevCtx;
        EGLSurface scratchSurf;
        EGLContext scratchCtx;
        ~ScopedRestoreEgl() {
            if (prevDpy != EGL_NO_DISPLAY) {
                egl.eglMakeCurrent(prevDpy, prevDraw, prevRead, prevCtx);
            } else {
                egl.eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            }
            egl.eglDestroyContext(dpy, scratchCtx);
            egl.eglDestroySurface(dpy, scratchSurf);
        }
    } restoreGuard{egl, dpy, prevDpy, prevDraw, prevRead, prevCtx, scratchSurf, scratchCtx};

    if (!egl.eglMakeCurrent(dpy, scratchSurf, scratchSurf, scratchCtx)) {
        return;
    }

    // Prefer cached CPU usage if hardware IO-coherency passes all 3 probe checks;
    // otherwise fall back to RARELY (uncached/WC on most Android grallocs).
    const uint64_t candidates[] = {
        AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER | AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN |
            AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN,
        AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER | AHARDWAREBUFFER_USAGE_CPU_READ_RARELY |
            AHARDWAREBUFFER_USAGE_CPU_WRITE_RARELY,
    };
    for (uint64_t usage : candidates) {
        if (runCoherencyProbeForUsage(usage)) {
            sSelectedAhbUsage = usage;
            sProbeSupported.store(true, std::memory_order_release);
            GFXSTREAM_INFO("External AHB GL_EXT_buffer_storage probe PASSED (usage=0x%" PRIx64 ")",
                           usage);
            return;
        }
    }

    GFXSTREAM_WARNING("External AHB GL_EXT_buffer_storage probe FAILED; disabling "
                      "GL_EXT_buffer_storage");
}

}  // namespace

bool probeExternalBufferStorageSupport(const char* glExtensions) {
    std::call_once(sProbeOnce, [glExtensions]() { runStartupProbeOnce(glExtensions); });
    return sProbeSupported.load(std::memory_order_acquire);
}

bool isExternalBufferStorageSupported() {
    return sProbeSupported.load(std::memory_order_acquire);
}

GLenum allocateAndBindExternalBuffer(GLenum target,
                                     GLsizeiptr size,
                                     GLbitfield flags,
                                     GLenum (*getNativeGlError)(),
                                     ExternalBufferAllocation* outAlloc) {
    if (!outAlloc || !isExternalBufferStorageSupported() || !sEglGetNativeClientBuffer ||
        !sGlBufferStorageExternalEXT) {
        return GL_INVALID_OPERATION;
    }
    if (size <= 0) {
        return GL_INVALID_VALUE;
    }
    if (!validateBufferStorageFlags(flags)) {
        return GL_INVALID_VALUE;
    }

    const uint32_t virtioCtxId = gfxstream::host::getCurrentVirtioGpuContextId();
    if (virtioCtxId == 0) {
        GFXSTREAM_ERROR("allocateAndBindExternalBuffer: missing virtio-gpu context ID");
        return GL_INVALID_OPERATION;
    }

    static const uint64_t kPageSize = []() {
        const long sysPage = sysconf(_SC_PAGESIZE);
        return (sysPage > 4096) ? static_cast<uint64_t>(sysPage) : 4096ULL;
    }();
    const uint64_t reqSize = static_cast<uint64_t>(size);
    if (reqSize > kMaxSingleExternalBufferBytes) {
        return GL_OUT_OF_MEMORY;
    }
    const uint64_t alignedSize = (reqSize + kPageSize - 1ULL) & ~(kPageSize - 1ULL);
    if (alignedSize == 0 || alignedSize > kMaxSingleExternalBufferBytes ||
        alignedSize > static_cast<uint64_t>(UINT32_MAX)) {
        return GL_OUT_OF_MEMORY;
    }

    {
        std::lock_guard<std::mutex> lock(sQuotaMutex);
        if (sActiveBuffers >= kMaxActiveExternalBuffers ||
            sActiveBytes + alignedSize > kMaxTotalExternalBufferBytes) {
            GFXSTREAM_WARNING("External buffer storage quota exceeded: active=%u/%u "
                              "bytes=%" PRIu64 "+%" PRIu64 "/%" PRIu64,
                              sActiveBuffers, kMaxActiveExternalBuffers, sActiveBytes, alignedSize,
                              kMaxTotalExternalBufferBytes);
            return GL_OUT_OF_MEMORY;
        }
        ++sActiveBuffers;
        sActiveBytes += alignedSize;
    }

    auto rollbackQuota = [&]() {
        std::lock_guard<std::mutex> lock(sQuotaMutex);
        if (sActiveBuffers > 0) --sActiveBuffers;
        if (sActiveBytes >= alignedSize) {
            sActiveBytes -= alignedSize;
        } else {
            sActiveBytes = 0;
        }
    };

    AHardwareBuffer_Desc desc = {};
    desc.width = static_cast<uint32_t>(alignedSize);
    desc.height = 1;
    desc.layers = 1;
    desc.format = AHARDWAREBUFFER_FORMAT_BLOB;
    desc.usage = sSelectedAhbUsage;

    AHardwareBuffer* ahb = nullptr;
    if (AHardwareBuffer_allocate(&desc, &ahb) != 0 || !ahb) {
        rollbackQuota();
        return GL_OUT_OF_MEMORY;
    }

    EGLClientBuffer clientBuf = sEglGetNativeClientBuffer(ahb);
    if (!clientBuf) {
        AHardwareBuffer_release(ahb);
        rollbackQuota();
        return GL_OUT_OF_MEMORY;
    }

    // Always set GL_MAP_COHERENT_BIT_EXT on the native external buffer when
    // GL_MAP_PERSISTENT_BIT_EXT is requested: guest flush/unmap are zero-RPC
    // fences without host glFlushMappedBufferRange, and the startup probe has
    // verified coherent AHB access. Original guest flags remain stored on GLESbuffer.
    const GLbitfield nativeFlags =
        ((flags & GL_MAP_PERSISTENT_BIT_EXT) != 0) ? (flags | GL_MAP_COHERENT_BIT_EXT) : flags;
    sGlBufferStorageExternalEXT(target, 0, size, clientBuf, nativeFlags);
    const GLenum glErr = getNativeGlError ? getNativeGlError() : GL_NO_ERROR;
    if (glErr != GL_NO_ERROR) {
        AHardwareBuffer_release(ahb);
        rollbackQuota();
        return glErr;
    }

    const uint64_t blobId = sNextExternalBlobId.fetch_add(1, std::memory_order_relaxed);
    // Transfer one owned AHardwareBuffer reference to ExternalObjectManager.
    // The initial ref from AHardwareBuffer_allocate stays owned by GLESbuffer.
    AHardwareBuffer_acquire(ahb);
    const uint32_t caching =
        ((sSelectedAhbUsage & AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN) ==
         AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN)
            ? MAP_CACHE_CACHED
            : MAP_CACHE_WC;
    ExternalObjectManager::get()->addBlobDescriptorInfo(
        virtioCtxId, blobId,
        static_cast<ExternalHandleType>(reinterpret_cast<uintptr_t>(ahb)),
        STREAM_HANDLE_TYPE_PLATFORM_AHB, caching, std::nullopt);

    outAlloc->ahb = ahb;
    outAlloc->alignedSize = alignedSize;
    outAlloc->blobId = blobId;
    return GL_NO_ERROR;
}

void releaseExternalBufferAhb(void* ahb, uint64_t alignedSize) {
    if (!ahb) {
        return;
    }
    AHardwareBuffer_release(static_cast<AHardwareBuffer*>(ahb));
    std::lock_guard<std::mutex> lock(sQuotaMutex);
    if (sActiveBuffers > 0) --sActiveBuffers;
    if (sActiveBytes >= alignedSize) {
        sActiveBytes -= alignedSize;
    } else {
        sActiveBytes = 0;
    }
}

#endif  // __ANDROID__

}  // namespace gl
}  // namespace host
}  // namespace gfxstream
