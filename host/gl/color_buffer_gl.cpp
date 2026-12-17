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
#include "color_buffer_gl.h"

#include <GLES2/gl2ext.h>
#include <stdio.h>
#include <string.h>
#ifdef __ANDROID__
#include <android/hardware_buffer.h>
#include <dlfcn.h>
#include <errno.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <deque>
#include <mutex>
#include <vector>
#ifndef EGL_NATIVE_BUFFER_ANDROID
#define EGL_NATIVE_BUFFER_ANDROID 0x3140
#endif
#ifndef EGL_SYNC_NATIVE_FENCE_ANDROID
#define EGL_SYNC_NATIVE_FENCE_ANDROID 0x3144
#endif
#ifndef EGL_SYNC_NATIVE_FENCE_FD_ANDROID
#define EGL_SYNC_NATIVE_FENCE_FD_ANDROID 0x3145
#endif
#ifndef EGL_OPENGL_ES3_BIT
#define EGL_OPENGL_ES3_BIT 0x00000040
#endif
#ifndef EGL_SYNC_FLUSH_COMMANDS_BIT_KHR
#define EGL_SYNC_FLUSH_COMMANDS_BIT_KHR 0x0001
#endif
#endif

#include <cmath>
#include <limits>
#include <glm/gtc/type_ptr.hpp>

#include "OpenGLESDispatch/DispatchTables.h"
#include "OpenGLESDispatch/EGLDispatch.h"
#include "common/gl_utils.h"
#include "debug_gl.h"
#include "gfxstream/host/renderer_operations.h"
#include "render_thread_info_gl.h"
#include "texture_draw.h"
#include "texture_resize.h"
#include "yuv_converter.h"

namespace gfxstream {
namespace host {
namespace gl {
namespace {

using gfxstream::base::ManagedDescriptor;

// Lazily create and bind a framebuffer object to the current host context.
// |fbo| is the address of the framebuffer object name.
// |tex| is the name of a texture that is attached to the framebuffer object
// on creation only. I.e. all rendering operations will target it.
// returns true in case of success, false on failure.
bool bindFbo(GLuint* fbo, GLuint tex, bool ensureTextureAttached) {
    if (*fbo) {
        // fbo already exist - just bind
        s_gles2.glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
        if (ensureTextureAttached) {
            s_gles2.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0_OES,
                                           GL_TEXTURE_2D, tex, 0);
        }
        return true;
    }

    s_gles2.glGenFramebuffers(1, fbo);
    s_gles2.glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
    s_gles2.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0_OES,
                                   GL_TEXTURE_2D, tex, 0);

    return true;
}

void unbindFbo() {
    s_gles2.glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

std::optional<GLenum> GetSizedInternalFormat(GfxstreamFormat format) {
    switch (format) {
        case GfxstreamFormat::B4G4R4A4_UNORM:
            return GL_RGBA8;
        case GfxstreamFormat::B5G5R5A1_UNORM:
            return GL_RGBA8;
        case GfxstreamFormat::B8G8R8A8_UNORM:
            return GL_BGRA8_EXT;
        case GfxstreamFormat::BLOB:
            return GL_R8;
        case GfxstreamFormat::D16_UNORM:
            return GL_DEPTH_COMPONENT16;
        case GfxstreamFormat::D24_UNORM_S8_UINT:
            return GL_DEPTH24_STENCIL8;
        case GfxstreamFormat::D24_UNORM:
            return GL_DEPTH_COMPONENT24;
        case GfxstreamFormat::D32_FLOAT_S8_UINT:
            return GL_DEPTH32F_STENCIL8;
        case GfxstreamFormat::D32_FLOAT:
            return GL_DEPTH_COMPONENT32F;
        case GfxstreamFormat::NV12:
            return std::nullopt;
        case GfxstreamFormat::NV21:
            return std::nullopt;
        case GfxstreamFormat::P010:
            return std::nullopt;
        case GfxstreamFormat::R10G10B10A2_UNORM:
            return GL_RGB10_A2;
        case GfxstreamFormat::R16_UNORM:
            return GL_R16_EXT;
        case GfxstreamFormat::R16G16B16_FLOAT:
            return GL_RGB16F;
        case GfxstreamFormat::R16G16B16A16_FLOAT:
            return GL_RGBA16F;
        case GfxstreamFormat::R5G6B5_UNORM:
            return GL_RGB565;
        case GfxstreamFormat::R8_UNORM:
            return GL_R8;
        case GfxstreamFormat::R8G8_UNORM:
            return GL_RG8;
        case GfxstreamFormat::R8G8B8_UNORM:
            return GL_RGB8;
        case GfxstreamFormat::R8G8B8A8_UNORM:
            return GL_RGBA8;
        case GfxstreamFormat::R8G8B8X8_UNORM:
            return GL_RGBA8;
        case GfxstreamFormat::S8_UINT:
            return std::nullopt;
        case GfxstreamFormat::UNKNOWN:
            return std::nullopt;
        case GfxstreamFormat::YV21:
            return std::nullopt;
        case GfxstreamFormat::YV12:
            return std::nullopt;
        case GfxstreamFormat::A1B5G5R5_UNORM:
            return std::nullopt;
        case GfxstreamFormat::A8_UNORM:
            return std::nullopt;
        default:
            return std::nullopt;
    }
}

std::optional<GLenum> GetPixelComponents(GfxstreamFormat format) {
    switch (format) {
        case GfxstreamFormat::B4G4R4A4_UNORM:
            return GL_RGBA;
        case GfxstreamFormat::B5G5R5A1_UNORM:
            return GL_RGBA;
        case GfxstreamFormat::B8G8R8A8_UNORM:
            return GL_BGRA_EXT;
        case GfxstreamFormat::BLOB:
            return GL_RED;
        case GfxstreamFormat::D16_UNORM:
            return GL_DEPTH_COMPONENT;
        case GfxstreamFormat::D24_UNORM_S8_UINT:
            return GL_DEPTH_STENCIL;
        case GfxstreamFormat::D24_UNORM:
            return GL_DEPTH_COMPONENT;
        case GfxstreamFormat::D32_FLOAT_S8_UINT:
            return GL_DEPTH_STENCIL;
        case GfxstreamFormat::D32_FLOAT:
            return GL_DEPTH_COMPONENT;
        case GfxstreamFormat::NV12:
            return std::nullopt;
        case GfxstreamFormat::NV21:
            return std::nullopt;
        case GfxstreamFormat::P010:
            return std::nullopt;
        case GfxstreamFormat::R10G10B10A2_UNORM:
            return GL_RGBA;
        case GfxstreamFormat::R16_UNORM:
            return GL_RED;
        case GfxstreamFormat::R16G16B16_FLOAT:
            return GL_RGB;
        case GfxstreamFormat::R16G16B16A16_FLOAT:
            return GL_RGBA;
        case GfxstreamFormat::R5G6B5_UNORM:
            return GL_RGB;
        case GfxstreamFormat::R8_UNORM:
            return GL_RED;
        case GfxstreamFormat::R8G8_UNORM:
            return GL_RG;
        case GfxstreamFormat::R8G8B8_UNORM:
            return GL_RGB;
        case GfxstreamFormat::R8G8B8A8_UNORM:
            return GL_RGBA;
        case GfxstreamFormat::R8G8B8X8_UNORM:
            return GL_RGBA;
        case GfxstreamFormat::S8_UINT:
            return GL_STENCIL_INDEX;
        case GfxstreamFormat::UNKNOWN:
            return std::nullopt;
        case GfxstreamFormat::YV21:
            return std::nullopt;
        case GfxstreamFormat::YV12:
            return std::nullopt;
        case GfxstreamFormat::A1B5G5R5_UNORM:
            return std::nullopt;
        case GfxstreamFormat::A8_UNORM:
            return std::nullopt;
        default:
            return std::nullopt;
    }
}

std::optional<GLenum> GetPixelDataType(GfxstreamFormat format) {
    switch (format) {
        case GfxstreamFormat::B4G4R4A4_UNORM:
            return GL_UNSIGNED_SHORT_4_4_4_4;
        case GfxstreamFormat::B5G5R5A1_UNORM:
            return GL_UNSIGNED_SHORT_5_5_5_1;
        case GfxstreamFormat::B8G8R8A8_UNORM:
            return GL_UNSIGNED_BYTE;
        case GfxstreamFormat::BLOB:
            return GL_UNSIGNED_BYTE;
        case GfxstreamFormat::D16_UNORM:
            return GL_UNSIGNED_SHORT;
        case GfxstreamFormat::D24_UNORM_S8_UINT:
            return GL_UNSIGNED_INT_24_8;
        case GfxstreamFormat::D24_UNORM:
            return GL_UNSIGNED_INT_24_8;
        case GfxstreamFormat::D32_FLOAT_S8_UINT:
            return GL_FLOAT_32_UNSIGNED_INT_24_8_REV;
        case GfxstreamFormat::D32_FLOAT:
            return GL_FLOAT;
        case GfxstreamFormat::NV12:
            return std::nullopt;
        case GfxstreamFormat::NV21:
            return std::nullopt;
        case GfxstreamFormat::P010:
            return std::nullopt;
        case GfxstreamFormat::R10G10B10A2_UNORM:
            return GL_UNSIGNED_INT_2_10_10_10_REV;
        case GfxstreamFormat::R16_UNORM:
            return GL_UNSIGNED_SHORT;
        case GfxstreamFormat::R16G16B16_FLOAT:
            return GL_HALF_FLOAT;
        case GfxstreamFormat::R16G16B16A16_FLOAT:
            return GL_HALF_FLOAT;
        case GfxstreamFormat::R5G6B5_UNORM:
            return GL_UNSIGNED_SHORT_5_6_5;
        case GfxstreamFormat::R8_UNORM:
            return GL_UNSIGNED_BYTE;
        case GfxstreamFormat::R8G8_UNORM:
            return GL_UNSIGNED_BYTE;
        case GfxstreamFormat::R8G8B8_UNORM:
            return GL_UNSIGNED_BYTE;
        case GfxstreamFormat::R8G8B8A8_UNORM:
            return GL_UNSIGNED_BYTE;
        case GfxstreamFormat::R8G8B8X8_UNORM:
            return GL_UNSIGNED_BYTE;
        case GfxstreamFormat::S8_UINT:
            return GL_UNSIGNED_INT_24_8;
        case GfxstreamFormat::UNKNOWN:
            return std::nullopt;
        case GfxstreamFormat::YV21:
            return std::nullopt;
        case GfxstreamFormat::YV12:
            return std::nullopt;
        case GfxstreamFormat::A1B5G5R5_UNORM:
            return std::nullopt;
        case GfxstreamFormat::A8_UNORM:
            return std::nullopt;
        default:
            return std::nullopt;
    }
}

struct FormatOpenglParams {
    // Used for texture specification (e.g. `glTexImage2D()`).
    GLint internalFormat;
    GLenum pixelDataComponents;
    GLenum pixelDataType;
    int bpp = 0;
};

std::optional<FormatOpenglParams> GetFormatOpenglParameters(GfxstreamFormat format) {
    // YUV formats are handled by internally having an RGBA texture and
    // performing additional conversions when performing transfers.
    if (IsYuvFormat(format)) {
        return GetFormatOpenglParameters(GfxstreamFormat::R8G8B8A8_UNORM);
    }

    auto internalFormatOpt = GetSizedInternalFormat(format);
    if (!internalFormatOpt) {
        return std::nullopt;
    }
    const GLint internalFormat = *internalFormatOpt;

    auto pixelDataComponentsOpt = GetPixelComponents(format);
    if (!pixelDataComponentsOpt) {
        return std::nullopt;
    }
    const GLenum pixelDataComponents = *pixelDataComponentsOpt;

    auto pixelDataTypeOpt = GetPixelDataType(format);
    if (!pixelDataTypeOpt) {
        return std::nullopt;
    }
    const GLenum pixelDataType = *pixelDataTypeOpt;

    auto bppOpt = GetBpp(format);
    if (!bppOpt) {
        return std::nullopt;
    }
    const int bpp = *bppOpt;

    return FormatOpenglParams{
        .internalFormat = internalFormat,
        .pixelDataComponents = pixelDataComponents,
        .pixelDataType = pixelDataType,
        .bpp = bpp,
    };
}

}  // namespace

// static
std::unique_ptr<ColorBufferGl> ColorBufferGl::create(
        EGLDisplay p_display, int p_width, int p_height,
        gfxstream::host::GfxstreamFormat format, HandleType hndl, ContextHelper* helper,
        TextureDraw* textureDraw, bool fastBlitSupported, const gfxstream::host::FeatureSet& features,
        PixelReadFormats& pixelReadFormats) {
    auto formatOpenglParamsOpt = GetFormatOpenglParameters(format);
    if (!formatOpenglParamsOpt) {
        const std::string formatString = ToString(format);
        GFXSTREAM_ERROR("ColorBufferGl::create(format:%s) unsupported.", formatString.c_str());
        return nullptr;
    }
    FormatOpenglParams& formatOpenglParams = *formatOpenglParamsOpt;

    const unsigned long bufsize = ((unsigned long)formatOpenglParams.bpp) * p_width * p_height;

    // This constructor is private, so std::make_unique can't be used.
    std::unique_ptr<ColorBufferGl> cb{new ColorBufferGl(p_display, hndl, p_width, p_height, helper,
                                                        textureDraw, pixelReadFormats)};

    cb->m_format = format;
    cb->m_fastBlitSupported = fastBlitSupported;
    cb->m_numBytes = (size_t)bufsize;

    RecursiveScopedContextBind context(helper);
    if (!context.isOk()) {
        return nullptr;
    }

    GL_SCOPED_DEBUG_GROUP("ColorBufferGl::create(handle:%d)", hndl);

    GLint prevUnpackAlignment;
    s_gles2.glGetIntegerv(GL_UNPACK_ALIGNMENT, &prevUnpackAlignment);
    s_gles2.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

    GLenum placeholderInternalFormat = formatOpenglParams.internalFormat;
    GLenum placeholderPixelComponents = formatOpenglParams.pixelDataComponents;
    GLenum placeholderPixelType = formatOpenglParams.pixelDataType;
#ifdef __ANDROID__
    // Native Android EGL drivers reject eglCreateImageKHR(EGL_GL_TEXTURE_2D_KHR)
    // on GL_BGRA8_EXT textures. Use standard GL_RGBA8/GL_RGBA for placeholder
    // textures (m_tex and m_blitTex); real AHB backing is imported separately.
    if (format == GfxstreamFormat::B8G8R8A8_UNORM) {
        placeholderInternalFormat = GL_RGBA8;
        placeholderPixelComponents = GL_RGBA;
        placeholderPixelType = GL_UNSIGNED_BYTE;
    }
#endif
    cb->m_usesRgbaBacking = (placeholderInternalFormat == GL_RGBA8);

    s_gles2.glGenTextures(1, &cb->m_tex);
    s_gles2.glBindTexture(GL_TEXTURE_2D, cb->m_tex);
    s_gles2.glTexImage2D(GL_TEXTURE_2D,
                         /*level=*/0,
                         /*internalFormat=*/placeholderInternalFormat,
                         p_width,
                         p_height,
                         /*border=*/0,
                         placeholderPixelComponents,
                         placeholderPixelType,
                         /*pixel data=*/nullptr);
    s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    // Swizzle B/R channel for BGR10_A2 images.
    if (format == GfxstreamFormat::B10G10R10A2_UNORM) {
        s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
        s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
        cb->m_BRSwizzle = true;
    }

    //
    // create another texture for that colorbuffer for blit
    //
    s_gles2.glGenTextures(1, &cb->m_blitTex);
    s_gles2.glBindTexture(GL_TEXTURE_2D, cb->m_blitTex);
    s_gles2.glTexImage2D(GL_TEXTURE_2D,
                         /*level=*/0,
                         /*internalFormat=*/placeholderInternalFormat,
                         p_width,
                         p_height,
                         /*border=*/0,
                         placeholderPixelComponents,
                         placeholderPixelType,
                         /*pixel data=*/nullptr);
    s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    // Swizzle B/R channel for BGR10_A2 images.
    if (format == GfxstreamFormat::B10G10R10A2_UNORM) {
        s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
        s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
        cb->m_BRSwizzle = true;
    }

    cb->m_blitEGLImage = s_egl.eglCreateImageKHR(
            p_display, s_egl.eglGetCurrentContext(), EGL_GL_TEXTURE_2D_KHR,
            (EGLClientBuffer)SafePointerFromUInt(cb->m_blitTex), NULL);

    cb->m_resizer = new TextureResize(p_width, p_height);

    if (IsYuvFormat(format)) {
        cb->m_yuv_converter.reset(new YUVConverter(p_width, p_height, format));
    }

    // desktop GL only: use GL_UNSIGNED_INT_8_8_8_8_REV for faster readback.
    if (get_gfxstream_renderer() == SELECTED_RENDERER_HOST &&
        !features.EglOnEgl.enabled()) {
#define GL_UNSIGNED_INT_8_8_8_8           0x8035
#define GL_UNSIGNED_INT_8_8_8_8_REV       0x8367
        cb->m_asyncReadbackType = GL_UNSIGNED_INT_8_8_8_8_REV;
    }

    cb->m_eglImage =
        s_egl.eglCreateImageKHR(p_display, s_egl.eglGetCurrentContext(), EGL_GL_TEXTURE_2D_KHR,
                                (EGLClientBuffer)SafePointerFromUInt(cb->m_tex), NULL);

    s_gles2.glPixelStorei(GL_UNPACK_ALIGNMENT, prevUnpackAlignment);

    s_gles2.glFinish();

    return cb;
}

ColorBufferGl::ColorBufferGl(EGLDisplay display, HandleType hndl, GLuint width, GLuint height,
                             ContextHelper* helper, TextureDraw* textureDraw,
                             PixelReadFormats& pixelReadFormats)
    : m_width(width),
      m_height(height),
      m_display(display),
      m_helper(helper),
      m_textureDraw(textureDraw),
      m_pixelReadFormats(pixelReadFormats),
      mHndl(hndl) {}

ColorBufferGl::~ColorBufferGl() {
    RecursiveScopedContextBind context(m_helper);

    // b/284523053
    // Swiftshader logspam on exit. But it doesn't happen with SwANGLE.
    if (!context.isOk()) {
        GFXSTREAM_DEBUG("Failed to bind context when releasing color buffers\n");
        return;
    }

    if (m_blitEGLImage) {
        s_egl.eglDestroyImageKHR(m_display, m_blitEGLImage);
    }
    if (m_eglImage) {
        s_egl.eglDestroyImageKHR(m_display, m_eglImage);
    }

    if (m_fbo) {
        s_gles2.glDeleteFramebuffers(1, &m_fbo);
    }

    if (m_yuv_conversion_fbo) {
        s_gles2.glDeleteFramebuffers(1, &m_yuv_conversion_fbo);
    }

    if (m_scaleRotationFbo) {
        s_gles2.glDeleteFramebuffers(1, &m_scaleRotationFbo);
    }

    m_yuv_converter.reset();

    GLuint tex[2] = {m_tex, m_blitTex};
    s_gles2.glDeleteTextures(2, tex);

    if (m_memoryObject) {
        s_gles2.glDeleteMemoryObjectsEXT(1, &m_memoryObject);
    }

    delete m_resizer;
}


static void convertRgbaPixels(void* dst, const void* src, uint32_t w, uint32_t h, GfxstreamFormat format) {
    const size_t pixelCount = static_cast<size_t>(w) * static_cast<size_t>(h);
    const uint32_t* srcPixels = reinterpret_cast<const uint32_t*>(src);

    if (format == GfxstreamFormat::R8G8B8_UNORM) {
        uint8_t* dstBytes = reinterpret_cast<uint8_t*>(dst);
        for (size_t i = 0; i < pixelCount; ++i) {
            const uint32_t pixel = *(srcPixels++);
            *(dstBytes++) = (pixel & 0xff);
            *(dstBytes++) = ((pixel >> 8) & 0xff);
            *(dstBytes++) = ((pixel >> 16) & 0xff);
        }
    } else if (format == GfxstreamFormat::R5G6B5_UNORM) {
        // A8B8G8R8 TO R5G6B5
        // Check validity with
        // testBasicBufferImportAndRenderingExternalFormat[AHARDWAREBUFFER_FORMAT_R5G6B5_UNORM]
        uint16_t* dstPixel = reinterpret_cast<uint16_t*>(dst);
        for (size_t i = 0; i < pixelCount; ++i) {
            const uint32_t pixel = *(srcPixels++);
            // uint16_t r5 = (uint16_t)((pixel & 0xff) >> 3);
            // uint16_t g6 = (uint16_t)(((pixel >> 8) & 0xff) >> 2);
            // uint16_t b5 = (uint16_t) (((pixel >> 16) & 0xff) >> 3);
            // *(dstPixel++) = (r5 << 11) | (g6 << 5) | b5;
            *(dstPixel++) =
                ((pixel & 0xf8) << 8) // r5 (upper 5-bits of r8 channel) shifted to upper bits 11-15
                | ((pixel & 0xfc00) >> 5)  // g6 (upper 6-bits of g8 channel) shifted to bits 5-10
                | ((pixel & 0xf80000) >> 19); // b5 (upper 5-bits of b8 channel) shifted to bits 0-4
        }
    } else if (format == GfxstreamFormat::B8G8R8A8_UNORM) {
        uint32_t* dstPixels = reinterpret_cast<uint32_t*>(dst);
        for (size_t i = 0; i < pixelCount; ++i) {
            const uint32_t pixel = *(srcPixels++);
            *(dstPixels++) = (pixel & 0xff00ff00) |
                             ((pixel & 0x00ff0000) >> 16) |
                             ((pixel & 0x000000ff) << 16);
        }
    }
}

bool ColorBufferGl::isReadbackToFormatSupported(GfxstreamFormat outputFormat) {
    const GfxstreamFormat sourceFormat =
        m_usesRgbaBacking ? GfxstreamFormat::R8G8B8A8_UNORM : m_format;
    auto colorBufferParamsOpt = GetFormatOpenglParameters(sourceFormat);
    if (!colorBufferParamsOpt) {
        const std::string formatString = ToString(sourceFormat);
        GFXSTREAM_ERROR(
            "ColorBufferGl::isReadbackToFormatSupported(source:%s): source format unsupported.",
            formatString.c_str());
        return false;
    }
    const FormatOpenglParams& colorBufferParams = *colorBufferParamsOpt;

    auto outputParamsOpt = GetFormatOpenglParameters(outputFormat);
    if (!outputParamsOpt) {
        const std::string formatString = ToString(outputFormat);
        GFXSTREAM_ERROR(
            "ColorBufferGl::isReadbackToFormatSupported(source:%s, output:%s): output format "
            "unsupported.",
            ToString(sourceFormat).c_str(), formatString.c_str());
        return false;
    }
    const FormatOpenglParams& outputParams = *outputParamsOpt;

    return m_pixelReadFormats.isSupported(
        colorBufferParams.internalFormat,
        colorBufferParams.pixelDataComponents,
        colorBufferParams.pixelDataType,
        outputParams.pixelDataComponents,
        outputParams.pixelDataType);
}

bool ColorBufferGl::readPixels(int x, int y, int width, int height, GfxstreamFormat pixelFormat,
                               void* pixels, uint32_t pixelsSize) {
    RecursiveScopedContextBind context(m_helper);
    if (!context.isOk()) {
        return false;
    }

    GL_SCOPED_DEBUG_GROUP("ColorBufferGl::readPixels(handle:%d fbo:%d tex:%d)", mHndl, m_fbo,
                          m_tex);

    auto formatParamsOpt = GetFormatOpenglParameters(pixelFormat);
    if (!formatParamsOpt) {
        const std::string formatString = ToString(pixelFormat);
        GFXSTREAM_ERROR("Format %s unsupported.", formatString.c_str());
        return false;
    }
    const FormatOpenglParams& formatParams = *formatParamsOpt;

    if (width < 0 || height < 0 || formatParams.bpp <= 0) {
        GFXSTREAM_ERROR("Invalid dimensions (%d x %d) for glReadPixels().", width, height);
        return false;
    }

    const size_t w = static_cast<size_t>(width);
    const size_t h = static_cast<size_t>(height);
    const size_t bpp = static_cast<size_t>(formatParams.bpp);
    if (w > 0 && h > (static_cast<size_t>(pixelsSize) / bpp) / w) {
        GFXSTREAM_ERROR("Insufficiently sized buffer for glReadPixels().");
        return false;
    }

    waitSync();

    if (!bindFbo(&m_fbo, m_tex, m_needFboReattach)) {
        return false;
    }

    m_needFboReattach = false;
    GLint prevAlignment = 0;
    bool res = true;
    s_gles2.glGetIntegerv(GL_PACK_ALIGNMENT, &prevAlignment);
    s_gles2.glPixelStorei(GL_PACK_ALIGNMENT, 1);

    const bool forceSwBgraReadback =
        m_usesRgbaBacking && pixelFormat == GfxstreamFormat::B8G8R8A8_UNORM;
    if (!forceSwBgraReadback && isReadbackToFormatSupported(pixelFormat)) {
        s_gles2.glReadPixels(x, y, width, height, formatParams.pixelDataComponents,
                             formatParams.pixelDataType, pixels);
    } else {
        // Software readback. All GL drivers support RGBA readback. We try our best here to
        // support conversions from RGBA to some commonly requested formats.
        if (pixelFormat == GfxstreamFormat::R5G6B5_UNORM ||
            pixelFormat == GfxstreamFormat::R8G8B8_UNORM) {
            std::vector<uint8_t> tmpPixels(static_cast<size_t>(width) *
                                           static_cast<size_t>(height) * 4);
            s_gles2.glReadPixels(x, y, width, height, GL_RGBA, GL_UNSIGNED_BYTE, tmpPixels.data());
            convertRgbaPixels(pixels, tmpPixels.data(), static_cast<uint32_t>(width),
                              static_cast<uint32_t>(height), pixelFormat);
        } else if (pixelFormat == GfxstreamFormat::B8G8R8A8_UNORM) {
            s_gles2.glReadPixels(x, y, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
            convertRgbaPixels(pixels, pixels, static_cast<uint32_t>(width),
                              static_cast<uint32_t>(height), pixelFormat);
        } else {
            GFXSTREAM_ERROR(
                "UNIMPLEMENTED: GLES driver doesn't support readback for "
                "(components=0x%x type=0x%x) and no software conversion implemented.",
                formatParams.pixelDataComponents, formatParams.pixelDataType);
            res = false;
        }
    }
    s_gles2.glPixelStorei(GL_PACK_ALIGNMENT, prevAlignment);
    unbindFbo();
    return res;
}

bool ColorBufferGl::readPixelsScaled(int width, int height, int rotation, const Rect& rect,
                                     GfxstreamFormat pixelsFormat, void* pixels,
                                     const std::optional<std::array<float, 16>>& colorTransform) {
    RecursiveScopedContextBind context(m_helper);
    if (!context.isOk()) {
        return false;
    }
    if (width < 0 || height < 0) {
        GFXSTREAM_ERROR("readPixelsScaled failed. Negative dimensions [%d x %d]", width, height);
        return false;
    }
    bool useSnipping = rect.size.w != 0 || rect.size.h != 0;
    // Boundary check
    if (useSnipping &&
        (rect.pos.x < 0 || rect.pos.y < 0 || rect.size.w < 0 || rect.size.h < 0 ||
         rect.pos.x > width - rect.size.w || rect.pos.y > height - rect.size.h)) {
        GFXSTREAM_ERROR(
            "readPixelsScaled failed. Out-of-bound rectangle: (%d, %d) [%d x %d]"
            " with screen [%d x %d]",
            rect.pos.x, rect.pos.y, rect.size.w, rect.size.h, width, height);
        return false;
    }

    auto pixelDataComponentsOpt = GetPixelComponents(pixelsFormat);
    if (!pixelDataComponentsOpt) {
        const std::string formatString = ToString(pixelsFormat);
        GFXSTREAM_ERROR("Unsupported format %s", formatString.c_str());
        return false;
    }
    GLenum pixelDataComponents = *pixelDataComponentsOpt;

    auto pixelDataTypeOpt = GetPixelDataType(pixelsFormat);
    if (!pixelDataTypeOpt) {
        const std::string formatString = ToString(pixelsFormat);
        GFXSTREAM_ERROR("Unsupported format %s", formatString.c_str());
        return false;
    }
    const GLenum pixelDataType = *pixelDataTypeOpt;

    waitSync();
    if (!m_resizer) {
        GFXSTREAM_ERROR("Failed to readPixelsScaled: m_resizer is null.");
        return false;
    }
    GLuint tex = m_resizer->update(m_tex, width, height, rotation);
    if (bindFbo(&m_scaleRotationFbo, tex, m_needFboReattach)) {
        m_needFboReattach = false;
        GLint prevAlignment = 0;
        s_gles2.glGetIntegerv(GL_PACK_ALIGNMENT, &prevAlignment);
        s_gles2.glPixelStorei(GL_PACK_ALIGNMENT, 1);
        // SwANGLE does not suppot glReadPixels with 3 channels.
        // In fact, the spec only require RGBA8888 format support. Supports for
        // other formats are optional.
        bool needConvert4To3Channel =
            pixelDataComponents == GL_RGB && pixelDataType == GL_UNSIGNED_BYTE &&
            (get_gfxstream_renderer() == SELECTED_RENDERER_SWIFTSHADER_INDIRECT ||
             get_gfxstream_renderer() == SELECTED_RENDERER_LAVAPIPE ||
             get_gfxstream_renderer() == SELECTED_RENDERER_ANGLE_INDIRECT);
        const bool needSwBgraReadback =
            m_usesRgbaBacking && pixelsFormat == GfxstreamFormat::B8G8R8A8_UNORM;
        std::vector<uint8_t> tmpPixels;
        void* readPixelsDst = pixels;
        GLenum readComponents = pixelDataComponents;
        if (needConvert4To3Channel) {
            tmpPixels.resize((uint64_t)width * (uint64_t)height * 4);
            readComponents = GL_RGBA;
            pixelDataComponents = GL_RGBA;
            readPixelsDst = tmpPixels.data();
        } else if (needSwBgraReadback) {
            readComponents = GL_RGBA;
        }
        if (useSnipping) {
            s_gles2.glReadPixels(rect.pos.x, rect.pos.y, rect.size.w,
                                 rect.size.h, readComponents, pixelDataType, readPixelsDst);
            width = rect.size.w;
            height = rect.size.h;
        } else {
            s_gles2.glReadPixels(0, 0, width, height, readComponents, pixelDataType, readPixelsDst);
        }
        if (needSwBgraReadback) {
            convertRgbaPixels(pixels, pixels, static_cast<uint32_t>(width),
                              static_cast<uint32_t>(height), GfxstreamFormat::B8G8R8A8_UNORM);
        }
        glm::mat4 colorTransformMat = glm::mat4(1.0f);
        if (colorTransform.has_value()) {
            colorTransformMat = glm::make_mat4(&(colorTransform.value()[0]));
        }
        if (needConvert4To3Channel) {
            uint8_t* src = tmpPixels.data();
            uint8_t* dst = static_cast<uint8_t*>(pixels);
            for (int h = 0; h < height; h++) {
                for (int w = 0; w < width; w++) {
                    if (colorTransform.has_value()) {
                        float r = src[0] / 255.0f;
                        float g = src[1] / 255.0f;
                        float b = src[2] / 255.0f;
                        const glm::vec4 transformed = colorTransformMat * glm::vec4(r,g,b,1.0f);
                        dst[0] = std::clamp(transformed[0] * 255, 0.0f, 255.0f);
                        dst[1] = std::clamp(transformed[1] * 255, 0.0f, 255.0f);
                        dst[2] = std::clamp(transformed[2] * 255, 0.0f, 255.0f);
                    } else {
                        memcpy(dst, src, 3);
                    }

                    dst += 3;
                    src += 4;
                }
            }
        }else if (colorTransform.has_value()) {
            // glReadPixels wrote pixels in |pixelDataComponents| /
            // |pixelDataType|. The per-byte transform below only handles
            // 8-bit-per-channel RGB/RGBA/BGRA layouts; step by the real pixel
            // size and honor BGRA channel order (b/571840024).
            int bytesPerPixel = 0;
            int rIndex = 0;
            int bIndex = 2;
            if (pixelDataType == GL_UNSIGNED_BYTE) {
                switch (pixelDataComponents) {
                    case GL_RGB:
                        bytesPerPixel = 3;
                        break;
                    case GL_RGBA:
                        bytesPerPixel = 4;
                        break;
                    case GL_BGRA_EXT:
                        bytesPerPixel = 4;
                        rIndex = 2;
                        bIndex = 0;
                        break;
                    default:
                        break;
                }
            }
            if (bytesPerPixel == 0) {
                GFXSTREAM_WARNING(
                    "readPixelsScaled: color transform not supported for components 0x%x "
                    "type 0x%x, skipping",
                    pixelDataComponents, pixelDataType);
            } else {
                uint8_t* outPixelsBytes = static_cast<uint8_t*>(pixels);
                for (int h = 0; h < height; h++) {
                    for (int w = 0; w < width; w++) {
                        float r = outPixelsBytes[rIndex] / 255.0f;
                        float g = outPixelsBytes[1] / 255.0f;
                        float b = outPixelsBytes[bIndex] / 255.0f;
                        const glm::vec4 transformed =
                            colorTransformMat * glm::vec4(r, g, b, 1.0f);
                        outPixelsBytes[rIndex] = std::clamp(transformed[0] * 255, 0.0f, 255.0f);
                        outPixelsBytes[1] = std::clamp(transformed[1] * 255, 0.0f, 255.0f);
                        outPixelsBytes[bIndex] = std::clamp(transformed[2] * 255, 0.0f, 255.0f);
                        outPixelsBytes += bytesPerPixel;
                    }
                }
            }
        }
        s_gles2.glPixelStorei(GL_PACK_ALIGNMENT, prevAlignment);
        unbindFbo();
        return true;
    }

    return false;
}

bool ColorBufferGl::readPixelsYUVCached(int x, int y, int width, int height, void* pixels,
                                        uint32_t pixels_size) {
    RecursiveScopedContextBind context(m_helper);
    if (!context.isOk()) {
        return false;
    }

    waitSync();

    if (!m_yuv_converter) {
        return false;
    }

    m_yuv_converter->readPixels((uint8_t*)pixels, pixels_size);

    return true;
}

void ColorBufferGl::reformat(GfxstreamFormat format) {
    auto formatOpenglParamsOpt = GetFormatOpenglParameters(format);
    if (!formatOpenglParamsOpt) {
        const std::string formatString = ToString(format);
        GFXSTREAM_ERROR("Unsupported format:%s.", formatString.c_str());
        return;
    }
    const FormatOpenglParams& formatOpenglParams = *formatOpenglParamsOpt;

    // Keep an imported RGBA8 AHB intact when toggling logical format between
    // B8G8R8A8_UNORM and R8G8B8A8_UNORM/R8G8B8X8_UNORM; glTexImage2D would orphan it.
    if (m_importedMemory && m_usesRgbaBacking &&
        (format == GfxstreamFormat::B8G8R8A8_UNORM ||
         format == GfxstreamFormat::R8G8B8A8_UNORM ||
         format == GfxstreamFormat::R8G8B8X8_UNORM)) {
        m_format = format;
        m_numBytes = static_cast<size_t>(formatOpenglParams.bpp) * m_width * m_height;
        return;
    }

    GLenum texInternalFormat = formatOpenglParams.internalFormat;
    GLenum texPixelComponents = formatOpenglParams.pixelDataComponents;
    GLenum texPixelType = formatOpenglParams.pixelDataType;
#ifdef __ANDROID__
    if (format == GfxstreamFormat::B8G8R8A8_UNORM) {
        texInternalFormat = GL_RGBA8;
        texPixelComponents = GL_RGBA;
        texPixelType = GL_UNSIGNED_BYTE;
    }
#endif

    m_importedMemory = false;
    m_usesRgbaBacking = (texInternalFormat == GL_RGBA8);

    s_gles2.glBindTexture(GL_TEXTURE_2D, m_tex);
    s_gles2.glTexImage2D(GL_TEXTURE_2D, 0,
                         texInternalFormat, m_width, m_height,
                         0, texPixelComponents,
                         texPixelType, nullptr);

    if (m_blitTex) {
        s_gles2.glBindTexture(GL_TEXTURE_2D, m_blitTex);
        s_gles2.glTexImage2D(GL_TEXTURE_2D, 0,
                             texInternalFormat, m_width, m_height,
                             0, texPixelComponents,
                             texPixelType, nullptr);
    }

    // EGL images need to be recreated because the EGL_KHR_image_base spec
    // states that respecifying an image (i.e. glTexImage2D) will generally
    // result in orphaning of the EGL image.
    s_egl.eglDestroyImageKHR(m_display, m_eglImage);
    m_sync = nullptr;
    m_eglImage = s_egl.eglCreateImageKHR(
            m_display, s_egl.eglGetCurrentContext(), EGL_GL_TEXTURE_2D_KHR,
            (EGLClientBuffer)SafePointerFromUInt(m_tex), NULL);

    if (m_blitEGLImage) {
        s_egl.eglDestroyImageKHR(m_display, m_blitEGLImage);
        m_blitEGLImage = m_blitTex
                             ? s_egl.eglCreateImageKHR(
                                   m_display, s_egl.eglGetCurrentContext(), EGL_GL_TEXTURE_2D_KHR,
                                   (EGLClientBuffer)SafePointerFromUInt(m_blitTex), NULL)
                             : nullptr;
    }

    s_gles2.glBindTexture(GL_TEXTURE_2D, 0);

    m_format = format;
    m_numBytes = formatOpenglParams.bpp * m_width * m_height;
}

void ColorBufferGl::swapYUVTextures(GfxstreamFormat format, uint32_t* textures) {
    if (!m_yuv_converter) {
        GFXSTREAM_ERROR("ColorBufferGl::swapYUVTextures failed: m_yuv_converter is null.");
        return;
    }
    if (format == GfxstreamFormat::NV12) {
        m_yuv_converter->swapTextures(format, textures);
        return;
    }

    const std::string formatString = ToString(format);
    GFXSTREAM_ERROR("Unsupported format %s", formatString.c_str());
}

bool ColorBufferGl::subUpdate(int x, int y, int width, int height,
                              GfxstreamFormat pixelsFormat, const void* pixels,
                              void* metadata) {
    RecursiveScopedContextBind context(m_helper);
    if (!context.isOk()) {
        return false;
    }

    const bool isYuvColorBuffer = IsYuvFormat(m_format);

    if (m_needFormatCheck) {
        if (!isYuvColorBuffer && m_format != pixelsFormat && !m_importedMemory) {
            reformat(pixelsFormat);
        }
        m_needFormatCheck = false;
    }

    if (isYuvColorBuffer) {
        if (!m_yuv_converter) {
            GFXSTREAM_ERROR("ColorBufferGl::subUpdate failed: m_yuv_converter is null.");
            return false;
        }
        // This FBO will convert the YUV frame to RGB and render it to |m_tex|.
        bindFbo(&m_yuv_conversion_fbo, m_tex, m_needFboReattach);

        // NOTE: using `m_format` seems incorrect but this might preserve some
        // historical behavior. See the
        //
        // * CreateOpenUpdateCloseColorBuffer_ReadNV12
        // * CreateOpenUpdateCloseColorBuffer_ReadNV12TOYUV420
        // * CreateOpenUpdateCloseColorBuffer_ReadYUV420
        // * CreateOpenUpdateCloseColorBuffer_ReadYV12
        //
        // tests which seem to sometimes upload RGB data and sometimes upload
        // YUV data.
        m_yuv_converter->drawConvertFromFormat(m_format, x, y, width, height, (char*)pixels, metadata);

        unbindFbo();

        // |m_tex| still needs to be bound afterwards
        s_gles2.glBindTexture(GL_TEXTURE_2D, m_tex);
    } else {
        auto formatOpenglParamsOpt = GetFormatOpenglParameters(pixelsFormat);
        if (!formatOpenglParamsOpt) {
            const std::string formatString = ToString(pixelsFormat);
            GFXSTREAM_ERROR("Unsupported format:%s.", formatString.c_str());
            return false;
        }
        const FormatOpenglParams& formatOpenglParams = *formatOpenglParamsOpt;

        s_gles2.glBindTexture(GL_TEXTURE_2D, m_tex);
        s_gles2.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        if (m_usesRgbaBacking && pixelsFormat == GfxstreamFormat::B8G8R8A8_UNORM) {
            if (width < 0 || height < 0) {
                GFXSTREAM_ERROR("ColorBufferGl::subUpdate invalid dimensions (%d x %d).", width,
                                height);
                return false;
            }
            const size_t w = static_cast<size_t>(width);
            const size_t h = static_cast<size_t>(height);
            if (w > 0 && h > (std::numeric_limits<size_t>::max() / 4) / w) {
                GFXSTREAM_ERROR("ColorBufferGl::subUpdate buffer size overflow (%d x %d).", width,
                                height);
                return false;
            }
            std::vector<uint8_t> rgbaPixels(w * h * 4);
            convertRgbaPixels(rgbaPixels.data(), pixels, static_cast<uint32_t>(width),
                              static_cast<uint32_t>(height), GfxstreamFormat::B8G8R8A8_UNORM);
            s_gles2.glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, width, height, GL_RGBA,
                                    GL_UNSIGNED_BYTE, rgbaPixels.data());
        } else {
            s_gles2.glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, width, height,
                                    formatOpenglParams.pixelDataComponents,
                                    formatOpenglParams.pixelDataType, pixels);
        }
    }

    if (m_fastBlitSupported) {
        s_gles2.glFlush();
        m_sync = (GLsync)s_egl.eglSetImageFenceANDROID(m_display, m_eglImage);
    }

    return true;
}

bool ColorBufferGl::replaceContents(const void* newContents, size_t numBytes) {
    const size_t needed = m_yuv_converter ? m_yuv_converter->getDataSize() : m_numBytes;
    if (numBytes < needed) {
        const std::string formatString = ToString(m_format);
        GFXSTREAM_ERROR(
            "ColorBufferGl::replaceContents failed for ColorBuffer:%d (%ux%u, %s): input buffer "
            "size %zu bytes is smaller than required %zu bytes.",
            mHndl, m_width, m_height, formatString.c_str(), numBytes, needed);
        return false;
    }
    return subUpdate(0, 0, m_width, m_height, m_format, newContents);
}

bool ColorBufferGl::readContents(std::vector<uint8_t>* outContents) {
    if (m_yuv_converter) {
        // common code path for vk & gles
        size_t needed = m_yuv_converter->getDataSize();
        outContents->resize(needed);
        return readPixelsYUVCached(0, 0, 0, 0, outContents->data(), outContents->size());
    } else {
        outContents->resize(m_numBytes);
        return readPixels(0, 0, m_width, m_height, m_format, outContents->data(),
                          outContents->size());
    }
}

bool ColorBufferGl::blitFromCurrentReadBuffer() {
    RenderThreadInfoGl* const tInfo = RenderThreadInfoGl::get();
    if (!tInfo) {
        GFXSTREAM_FATAL("Render thread GL not available.");
    }

    if (!tInfo->currContext.get()) {
        // no Current context
        return false;
    }

    if (m_fastBlitSupported) {
        s_egl.eglBlitFromCurrentReadBufferANDROID(m_display, m_eglImage);
        m_sync = (GLsync)s_egl.eglSetImageFenceANDROID(m_display, m_eglImage);
    } else {
        if (!m_blitEGLImage || !m_blitTex) {
            GFXSTREAM_ERROR(
                "ColorBufferGl::blitFromCurrentReadBuffer failed: blit backing unavailable.");
            return false;
        }
        // Copy the content of the current read surface into m_blitEGLImage.
        // This is done by creating a temporary texture, bind it to the EGLImage
        // then call glCopyTexSubImage2D().
        GLuint tmpTex;
        GLint currTexBind;
        if (tInfo->currContext->clientVersion() > GLESApi_CM) {
            s_gles2.glGetIntegerv(GL_TEXTURE_BINDING_2D, &currTexBind);
            s_gles2.glGenTextures(1, &tmpTex);
            s_gles2.glBindTexture(GL_TEXTURE_2D, tmpTex);
            s_gles2.glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, m_blitEGLImage);

            const bool isGles3 = tInfo->currContext->clientVersion() > GLESApi_2;

            GLint prev_read_fbo = 0;
            if (isGles3) {
                // Make sure that we unbind any existing GL_READ_FRAMEBUFFER
                // before calling glCopyTexSubImage2D, otherwise we may blit
                // from the guest's current read framebuffer instead of the EGL
                // read buffer.
                s_gles2.glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prev_read_fbo);
                if (prev_read_fbo != 0) {
                    s_gles2.glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
                }
            } else {
                // On GLES 2, there are not separate read/draw framebuffers,
                // only GL_FRAMEBUFFER.  Per the EGL 1.4 spec section 3.9.3,
                // the draw surface must be bound to the calling thread's
                // current context, so GL_FRAMEBUFFER should be 0.  However, the
                // error case is not strongly defined and generating a new error
                // may break existing apps.
                //
                // Instead of the obviously wrong behavior of posting whatever
                // GL_FRAMEBUFFER is currently bound to, fix up the
                // GL_FRAMEBUFFER if it is non-zero.
                s_gles2.glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_read_fbo);
                if (prev_read_fbo != 0) {
                    s_gles2.glBindFramebuffer(GL_FRAMEBUFFER, 0);
                }
            }

            // If the read buffer is multisampled, we need to resolve.
            GLint samples;
            s_gles2.glGetIntegerv(GL_SAMPLE_BUFFERS, &samples);
            if (isGles3 && samples > 0) {
                s_gles2.glBindTexture(GL_TEXTURE_2D, 0);

                GLuint resolve_fbo;
                GLint prev_draw_fbo;
                s_gles2.glGenFramebuffers(1, &resolve_fbo);
                s_gles2.glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prev_draw_fbo);

                s_gles2.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, resolve_fbo);
                s_gles2.glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,
                        GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                        tmpTex, 0);
                s_gles2.glBlitFramebuffer(0, 0, m_width, m_height, 0, 0, m_width,
                        m_height, GL_COLOR_BUFFER_BIT,
                        GL_NEAREST);
                s_gles2.glBindFramebuffer(GL_DRAW_FRAMEBUFFER,
                        (GLuint)prev_draw_fbo);

                s_gles2.glDeleteFramebuffers(1, &resolve_fbo);
                s_gles2.glBindTexture(GL_TEXTURE_2D, tmpTex);
            } else {
                // If the buffer is not multisampled, perform a normal texture copy.
                s_gles2.glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, m_width,
                        m_height);
            }

            if (prev_read_fbo != 0) {
                if (isGles3) {
                    s_gles2.glBindFramebuffer(GL_READ_FRAMEBUFFER,
                                              (GLuint)prev_read_fbo);
                } else {
                    s_gles2.glBindFramebuffer(GL_FRAMEBUFFER,
                                              (GLuint)prev_read_fbo);
                }
            }

            s_gles2.glDeleteTextures(1, &tmpTex);
            s_gles2.glBindTexture(GL_TEXTURE_2D, currTexBind);

            // clear GL errors, because its possible that the fbo format does not
            // match
            // the format of the read buffer, in the case of OpenGL ES 3.1 and
            // integer
            // RGBA formats.
            s_gles2.glGetError();
            // This is currently for dEQP purposes only; if we actually want these
            // integer FBO formats to actually serve to display something for human
            // consumption,
            // we need to change the egl image to be of the same format,
            // or we get some really psychedelic patterns.
        } else {
            // Like in the GLES 2 path above, correct the case where
            // GL_FRAMEBUFFER_OES is not bound to zero so that we don't blit
            // from arbitrary framebuffers.
            // Use GLES 2 because it internally has the same value as the GLES 1
            // API and it doesn't require GL_OES_framebuffer_object.
            GLint prev_fbo = 0;
            s_gles2.glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
            if (prev_fbo != 0) {
                s_gles2.glBindFramebuffer(GL_FRAMEBUFFER, 0);
            }

            s_gles1.glGetIntegerv(GL_TEXTURE_BINDING_2D, &currTexBind);
            s_gles1.glGenTextures(1, &tmpTex);
            s_gles1.glBindTexture(GL_TEXTURE_2D, tmpTex);
            s_gles1.glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, m_blitEGLImage);
            s_gles1.glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, m_width,
                    m_height);
            s_gles1.glDeleteTextures(1, &tmpTex);
            s_gles1.glBindTexture(GL_TEXTURE_2D, currTexBind);

            if (prev_fbo != 0) {
                s_gles2.glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prev_fbo);
            }
        }

        void* blitSync = s_egl.eglSetImageFenceANDROID(m_display, m_blitEGLImage);

        RecursiveScopedContextBind context(m_helper);
        if (!context.isOk()) {
            return false;
        }

        if (blitSync) {
            s_egl.eglWaitImageFenceANDROID(m_display, blitSync);
        }

        if (!bindFbo(&m_fbo, m_tex, m_needFboReattach)) {
            return false;
        }
        m_needFboReattach = false;

        // Save current viewport and match it to the current colorbuffer size.
        GLint vport[4] = {
            0,
        };
        s_gles2.glGetIntegerv(GL_VIEWPORT, vport);
        s_gles2.glViewport(0, 0, m_width, m_height);

        // render m_blitTex
        m_textureDraw->draw(m_blitTex, 0., 0, 0, std::nullopt);

        // Restore previous viewport.
        s_gles2.glViewport(vport[0], vport[1], vport[2], vport[3]);
        unbindFbo();
#ifdef __ANDROID__
        if (m_importedMemory) {
            s_gles2.glFlush();
        }
#endif
        m_sync = (GLsync)s_egl.eglSetImageFenceANDROID(m_display, m_eglImage);
    }

    return true;
}

bool ColorBufferGl::bindToTexture() {
    if (!m_eglImage) {
        return false;
    }

    RenderThreadInfoGl* const tInfo = RenderThreadInfoGl::get();
    if (!tInfo) {
        GFXSTREAM_FATAL("Render thread GL not available.");
    }

    if (!tInfo->currContext.get()) {
        return false;
    }

    if (tInfo->currContext->clientVersion() > GLESApi_CM) {
        s_gles2.glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, m_eglImage);
    } else {
        s_gles1.glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, m_eglImage);
    }
#ifdef __ANDROID__
    if (m_pooledVideoSlot) {
        tInfo->currContext->trackPooledVideoSlot(m_pooledVideoSlot);
    }
#endif
    return true;
}

bool ColorBufferGl::bindToTexture2() {
    if (!m_eglImage) {
        return false;
    }

    s_gles2.glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, m_eglImage);
#ifdef __ANDROID__
    if (m_pooledVideoSlot) {
        RenderThreadInfoGl* const tInfo = RenderThreadInfoGl::get();
        if (tInfo && tInfo->currContext) {
            tInfo->currContext->trackPooledVideoSlot(m_pooledVideoSlot);
        }
    }
#endif
    return true;
}

bool ColorBufferGl::bindToRenderbuffer() {
    if (!m_eglImage) {
        return false;
    }

    RenderThreadInfoGl* const tInfo = RenderThreadInfoGl::get();
    if (!tInfo) {
        GFXSTREAM_FATAL("Render thread GL not available.");
    }

    if (!tInfo->currContext.get()) {
        return false;
    }

    if (tInfo->currContext->clientVersion() > GLESApi_CM) {
        s_gles2.glEGLImageTargetRenderbufferStorageOES(GL_RENDERBUFFER_OES,
                                                       m_eglImage);
    } else {
        s_gles1.glEGLImageTargetRenderbufferStorageOES(GL_RENDERBUFFER_OES,
                                                       m_eglImage);
    }
#ifdef __ANDROID__
    if (m_pooledVideoSlot) {
        tInfo->currContext->trackPooledVideoSlot(m_pooledVideoSlot);
    }
#endif
    return true;
}

GLuint ColorBufferGl::getViewportScaledTexture() {
    if (!m_resizer) {
        return m_tex;
    }
    return m_resizer->update(m_tex);
}

void ColorBufferGl::setSync(bool debug) {
    m_sync = (GLsync)s_egl.eglSetImageFenceANDROID(m_display, m_eglImage);
    if (debug) fprintf(stderr, "%s: %u to %p\n", __func__, getHndl(), m_sync);
}

void ColorBufferGl::waitSync(bool debug) {
    if (debug) fprintf(stderr, "%s: %u sync %p\n", __func__, getHndl(), m_sync);
    if (m_sync) {
        s_egl.eglWaitImageFenceANDROID(m_display, m_sync);
    }
}

bool ColorBufferGl::post(GLuint tex, float rotation, float dx, float dy,
                         const std::optional<std::array<float, 16>>& colorTransform) {
    // NOTE: Do not call m_helper->setupContext() here!
    waitSync();
    return m_textureDraw->draw(tex, rotation, dx, dy, colorTransform);
}

bool ColorBufferGl::postViewportScaledWithOverlay(
    float rotation, float dx, float dy, float scaleX, float scaleY,
    const std::optional<std::array<float, 16>>& colorTransform) {
    // NOTE: Do not call m_helper->setupContext() here!
    waitSync();

    return m_textureDraw->drawWithOverlay(getViewportScaledTexture(), rotation, dx, dy, scaleX,
                                          scaleY, colorTransform);
}

bool ColorBufferGl::readback(unsigned char* img, bool readbackBgra) {
    RecursiveScopedContextBind context(m_helper);
    if (!context.isOk()) {
        return false;
    }

    waitSync();

    if (bindFbo(&m_fbo, m_tex, m_needFboReattach)) {
        m_needFboReattach = false;
        // Flip the readback format if RED/BLUE components are swizzled.
        bool shouldReadbackBgra = m_BRSwizzle ? !readbackBgra : readbackBgra;
        if (shouldReadbackBgra && m_usesRgbaBacking) {
            GLint prevAlignment = 0;
            s_gles2.glGetIntegerv(GL_PACK_ALIGNMENT, &prevAlignment);
            s_gles2.glPixelStorei(GL_PACK_ALIGNMENT, 1);
            s_gles2.glReadPixels(0, 0, m_width, m_height, GL_RGBA, GL_UNSIGNED_BYTE, img);
            s_gles2.glPixelStorei(GL_PACK_ALIGNMENT, prevAlignment);
            convertRgbaPixels(img, img, m_width, m_height, GfxstreamFormat::B8G8R8A8_UNORM);
        } else {
            GLenum format = shouldReadbackBgra ? GL_BGRA_EXT : GL_RGBA;
            s_gles2.glReadPixels(0, 0, m_width, m_height, format, GL_UNSIGNED_BYTE, img);
        }
        unbindFbo();
    }
    return true;
}

bool ColorBufferGl::readbackAsync(GLuint buffer, bool readbackBgra) {
    RecursiveScopedContextBind context(m_helper);
    if (!context.isOk()) {
        return false;
    }

    waitSync();

    if (bindFbo(&m_fbo, m_tex, m_needFboReattach)) {
        m_needFboReattach = false;
        bool shouldReadbackBgra = m_BRSwizzle ? !readbackBgra : readbackBgra;
        if (shouldReadbackBgra && m_usesRgbaBacking) {
            const size_t w = static_cast<size_t>(m_width);
            const size_t h = static_cast<size_t>(m_height);
            if (w > 0 && h > (std::numeric_limits<size_t>::max() / 4) / w) {
                unbindFbo();
                return false;
            }
            GLint prevAlignment = 0;
            s_gles2.glGetIntegerv(GL_PACK_ALIGNMENT, &prevAlignment);
            s_gles2.glPixelStorei(GL_PACK_ALIGNMENT, 1);
            std::vector<uint8_t> tmpPixels(w * h * 4);
            s_gles2.glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            s_gles2.glReadPixels(0, 0, m_width, m_height, GL_RGBA, GL_UNSIGNED_BYTE,
                                 tmpPixels.data());
            s_gles2.glPixelStorei(GL_PACK_ALIGNMENT, prevAlignment);
            convertRgbaPixels(tmpPixels.data(), tmpPixels.data(), m_width, m_height,
                              GfxstreamFormat::B8G8R8A8_UNORM);
            s_gles2.glBindBuffer(GL_PIXEL_PACK_BUFFER, buffer);
            s_gles2.glBufferSubData(GL_PIXEL_PACK_BUFFER, 0,
                                    static_cast<GLsizeiptr>(tmpPixels.size()), tmpPixels.data());
            s_gles2.glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        } else {
            s_gles2.glBindBuffer(GL_PIXEL_PACK_BUFFER, buffer);
            GLenum format = shouldReadbackBgra ? GL_BGRA_EXT : GL_RGBA;
            s_gles2.glReadPixels(0, 0, m_width, m_height, format, m_asyncReadbackType, 0);
            s_gles2.glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        }
        unbindFbo();
        s_gles2.glFlush();
    }
    return true;
}

HandleType ColorBufferGl::getHndl() const { return mHndl; }

bool ColorBufferGl::onSave(gfxstream::Stream* stream) {
    stream->putBe32(getHndl());
    stream->putBe32(static_cast<uint32_t>(m_width));
    stream->putBe32(static_cast<uint32_t>(m_height));
    stream->putBe32(static_cast<uint32_t>(m_format));
    // for debug
    assert(m_eglImage && m_blitEGLImage);
    stream->putBe32(reinterpret_cast<uintptr_t>(m_eglImage));
    stream->putBe32(reinterpret_cast<uintptr_t>(m_blitEGLImage));
    stream->putBe32(m_needFormatCheck);

    if (stream->hasErrors()) {
        GFXSTREAM_ERROR("ColorBufferGl::onSave failed with errors: %s",
                        stream->getErrors().value_or("unknown error").c_str());
        return false;
    }
    return true;
}

std::unique_ptr<ColorBufferGl> ColorBufferGl::onLoad(gfxstream::Stream* stream,
                                                     EGLDisplay p_display, ContextHelper* helper,
                                                     TextureDraw* textureDraw,
                                                     bool fastBlitSupported,
                                                     const gfxstream::host::FeatureSet& features,
                                                     PixelReadFormats& pixelReadFormats) {
    HandleType hndl = static_cast<HandleType>(stream->getBe32());
    GLuint width = static_cast<GLuint>(stream->getBe32());
    GLuint height = static_cast<GLuint>(stream->getBe32());
    GfxstreamFormat format = static_cast<GfxstreamFormat>(stream->getBe32());

    EGLImageKHR eglImage = reinterpret_cast<EGLImageKHR>(stream->getBe32());
    EGLImageKHR blitEGLImage = reinterpret_cast<EGLImageKHR>(stream->getBe32());
    uint32_t needFormatCheck = stream->getBe32();

    if (!eglImage) {
        return create(p_display, width, height, format, hndl, helper,
                      textureDraw, fastBlitSupported, features, pixelReadFormats);
    }
    std::unique_ptr<ColorBufferGl> cb(
        new ColorBufferGl(p_display, hndl, width, height, helper, textureDraw, pixelReadFormats));
    cb->m_eglImage = eglImage;
    cb->m_blitEGLImage = blitEGLImage;
    assert(eglImage && blitEGLImage);
    cb->m_format = format;
    cb->m_fastBlitSupported = fastBlitSupported;
    cb->m_needFormatCheck = needFormatCheck;

    auto formatOpenglParamsOpt = GetFormatOpenglParameters(format);
    if (!formatOpenglParamsOpt) {
        const std::string formatString = ToString(format);
        GFXSTREAM_ERROR("ColorBufferGl::create(format:%s) unsupported.", formatString.c_str());
        return nullptr;
    }
    FormatOpenglParams& formatOpenglParams = *formatOpenglParamsOpt;

    // TODO: set m_BRSwizzle properly
    cb->m_numBytes = ((unsigned long)formatOpenglParams.bpp) * width * height;
    return cb;
}

void ColorBufferGl::restore() {
    RecursiveScopedContextBind context(m_helper);
    if (!context.isOk()) {
        GFXSTREAM_ERROR("Failed to bind context in ColorBufferGl::restore()");
        return;
    }
    s_gles2.glGenTextures(1, &m_tex);
    s_gles2.glBindTexture(GL_TEXTURE_2D, m_tex);
    s_gles2.glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, m_eglImage);

    s_gles2.glGenTextures(1, &m_blitTex);
    s_gles2.glBindTexture(GL_TEXTURE_2D, m_blitTex);
    s_gles2.glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, m_blitEGLImage);

    m_resizer = new TextureResize(m_width, m_height);
    if (IsYuvFormat(m_format)) {
        m_yuv_converter.reset(new YUVConverter(m_width, m_height, m_format));
    }
}

void ColorBufferGl::postLayer(const ComposeLayer& l, int frameWidth, int frameHeight,
        const std::optional<std::array<float, 16>>& colorTransform) {
    waitSync();
    m_textureDraw->drawLayer(l, frameWidth, frameHeight, m_width, m_height,
                             getViewportScaledTexture(), colorTransform);
}

bool ColorBufferGl::importMemory(ManagedDescriptor externalDescriptor, uint64_t size,
                                 bool dedicated, bool linearTiling) {
    RecursiveScopedContextBind context(m_helper);
    if (!context.isOk()) {
        GFXSTREAM_ERROR("Failed to bind context in ColorBufferGl::importMemory()");
        return false;
    }
    s_gles2.glCreateMemoryObjectsEXT(1, &m_memoryObject);
    if (dedicated) {
        static const GLint DEDICATED_FLAG = GL_TRUE;
        s_gles2.glMemoryObjectParameterivEXT(m_memoryObject,
                                             GL_DEDICATED_MEMORY_OBJECT_EXT,
                                             &DEDICATED_FLAG);
    }
    std::optional<ManagedDescriptor::DescriptorType> maybeRawDescriptor = externalDescriptor.get();
    if (!maybeRawDescriptor.has_value()) {
        GFXSTREAM_FATAL("Uninitialized external descriptor.");
    }
    ManagedDescriptor::DescriptorType rawDescriptor = *maybeRawDescriptor;

#ifdef _WIN32
    s_gles2.glImportMemoryWin32HandleEXT(m_memoryObject, size, GL_HANDLE_TYPE_OPAQUE_WIN32_EXT,
                                         rawDescriptor);
#else
    s_gles2.glImportMemoryFdEXT(m_memoryObject, size, GL_HANDLE_TYPE_OPAQUE_FD_EXT, rawDescriptor);
#endif
    GLenum error = s_gles2.glGetError();
    if (error == GL_NO_ERROR) {
#ifdef _WIN32
        // Let the external descriptor close when going out of scope. From the
        // EXT_external_objects_win32 spec: importing a Windows handle does not transfer ownership
        // of the handle to the GL implementation.  For handle types defined as NT handles, the
        // application must release the handle using an appropriate system call when it is no longer
        // needed.
#else
        // Inform ManagedDescriptor not to close the fd, since the owner of the fd is transferred to
        // the GL driver. From the EXT_external_objects_fd spec: a successful import operation
        // transfers ownership of <fd> to the GL implementation, and performing any operation on
        // <fd> in the application after an import results in undefined behavior.
        externalDescriptor.release();
#endif
    } else {
        GFXSTREAM_ERROR("Failed to import external memory object with error: %d",
                        static_cast<int>(error));
        return false;
    }

    GLuint glTiling = linearTiling ? GL_LINEAR_TILING_EXT : GL_OPTIMAL_TILING_EXT;

    std::vector<uint8_t> prevContents;
    readContents(&prevContents);

    s_gles2.glDeleteTextures(1, &m_tex);
    s_gles2.glDeleteFramebuffers(1, &m_fbo);
    m_fbo = 0;
    s_gles2.glDeleteFramebuffers(1, &m_scaleRotationFbo);
    m_scaleRotationFbo = 0;
    s_gles2.glDeleteFramebuffers(1, &m_yuv_conversion_fbo);
    m_yuv_conversion_fbo = 0;
    s_egl.eglDestroyImageKHR(m_display, m_eglImage);
    m_sync = nullptr;

    s_gles2.glGenTextures(1, &m_tex);
    s_gles2.glBindTexture(GL_TEXTURE_2D, m_tex);

    // HOST needed because we do not expose this to guest
    s_gles2.glTexParameteriHOST(GL_TEXTURE_2D, GL_TEXTURE_TILING_EXT, glTiling);
    s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    auto formatOpenglParamsOpt = GetFormatOpenglParameters(m_format);
    if (!formatOpenglParamsOpt) {
        const std::string formatString = ToString(m_format);
        GFXSTREAM_ERROR("Unsupported format:%s.", formatString.c_str());
        return false;
    }
    const FormatOpenglParams& formatOpenglParams = *formatOpenglParamsOpt;

    s_gles2.glTexStorageMem2DEXT(GL_TEXTURE_2D, 1, formatOpenglParams.internalFormat,
                                 m_width, m_height, m_memoryObject, 0);

    if (m_format == GfxstreamFormat::B8G8R8A8_UNORM ||
        m_format == GfxstreamFormat::B10G10R10A2_UNORM) {
        s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
        s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
        m_BRSwizzle = true;
    } else {
        m_BRSwizzle = false;
    }

    m_eglImage = s_egl.eglCreateImageKHR(
            m_display, s_egl.eglGetCurrentContext(), EGL_GL_TEXTURE_2D_KHR,
            (EGLClientBuffer)SafePointerFromUInt(m_tex), NULL);
    m_usesRgbaBacking = (formatOpenglParams.internalFormat == GL_RGBA8);

    replaceContents(prevContents.data(), prevContents.size());

    return true;
}

#ifdef __ANDROID__
namespace {

struct SyncMergeData {
    char name[32];
    int32_t fd2;
    int32_t fence;
    uint32_t flags;
    uint32_t pad;
};
static_assert(sizeof(SyncMergeData) == 48, "sync_merge_data ABI mismatch");
constexpr unsigned int kSyncIocMerge = _IOWR('>', 3, SyncMergeData);

bool isSyncFdSignaled(int fd) {
    if (fd < 0) {
        return true;
    }
    struct pollfd pfd = {fd, POLLIN, 0};
    int ret = 0;
    do {
        ret = poll(&pfd, 1, 0);
    } while (ret < 0 && errno == EINTR);
    return ret > 0;
}

void waitSyncFdCpu(int fd, int timeoutMs = 2000) {
    if (fd < 0) {
        return;
    }
    struct pollfd pfd = {fd, POLLIN, 0};
    int ret = 0;
    do {
        ret = poll(&pfd, 1, timeoutMs);
    } while (ret < 0 && errno == EINTR);
}

using GetNativeClientBufferFn = EGLClientBuffer(EGLAPIENTRY*)(const AHardwareBuffer*);

GetNativeClientBufferFn getNativeClientBufferFn() {
    static GetNativeClientBufferFn sFn = []() -> GetNativeClientBufferFn {
        void* libEgl = dlopen("libEGL.so", RTLD_LAZY | RTLD_LOCAL);
        if (!libEgl) {
            return nullptr;
        }
        using EglGetProcAddressFn = void* (*)(const char*);
        auto getProc = reinterpret_cast<EglGetProcAddressFn>(dlsym(libEgl, "eglGetProcAddress"));
        if (!getProc) {
            return nullptr;
        }
        return reinterpret_cast<GetNativeClientBufferFn>(
            getProc("eglGetNativeClientBufferANDROID"));
    }();
    return sFn;
}

struct RetiredSlotResources {
    GLuint fbo = 0;
    GLuint dstTex = 0;
    EGLImageKHR dstImg = EGL_NO_IMAGE_KHR;
    AHardwareBuffer* ahb = nullptr;
};

struct NativeGlBlitter {
    static constexpr size_t kMaxPoolSlots = 6;

    std::mutex mu;
    bool initialized = false;
    bool ok = false;
    bool isEs3 = false;
    uint64_t gen = 1;
    EGLDisplay disp = EGL_NO_DISPLAY;
    EGLContext ctx = EGL_NO_CONTEXT;
    EGLSurface pbuf = EGL_NO_SURFACE;
    GLuint program = 0;
    GLuint vbo = 0;
    GLint aPos = -1;
    GLint aTex = -1;
    GLint uTex = -1;

    uint32_t poolWidth = 0;
    uint32_t poolHeight = 0;
    std::deque<std::shared_ptr<PooledRgbaSlot>> idlePool;
    size_t activePooledCount = 0;
    std::vector<RetiredSlotResources> retired;

    EGLDisplay (*eglGetDisplay)(EGLNativeDisplayType) = nullptr;
    EGLBoolean (*eglInitialize)(EGLDisplay, EGLint*, EGLint*) = nullptr;
    EGLBoolean (*eglChooseConfig)(EGLDisplay, const EGLint*, EGLConfig*, EGLint, EGLint*) = nullptr;
    EGLContext (*eglCreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint*) = nullptr;
    EGLBoolean (*eglDestroyContext)(EGLDisplay, EGLContext) = nullptr;
    EGLSurface (*eglCreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint*) = nullptr;
    EGLBoolean (*eglDestroySurface)(EGLDisplay, EGLSurface) = nullptr;
    EGLBoolean (*eglMakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext) = nullptr;
    EGLDisplay (*eglGetCurrentDisplay)() = nullptr;
    EGLSurface (*eglGetCurrentSurface)(EGLint) = nullptr;
    EGLContext (*eglGetCurrentContext)() = nullptr;
    void* (*eglGetProcAddress)(const char*) = nullptr;
    EGLClientBuffer (*eglGetNativeClientBufferANDROID)(const AHardwareBuffer*) = nullptr;
    EGLImageKHR (*eglCreateImageKHR)(EGLDisplay, EGLContext, EGLenum, EGLClientBuffer,
                                     const EGLint*) = nullptr;
    EGLBoolean (*eglDestroyImageKHR)(EGLDisplay, EGLImageKHR) = nullptr;
    EGLSyncKHR (*eglCreateSyncKHR)(EGLDisplay, EGLenum, const EGLint*) = nullptr;
    EGLint (*eglWaitSyncKHR)(EGLDisplay, EGLSyncKHR, EGLint) = nullptr;
    EGLint (*eglClientWaitSyncKHR)(EGLDisplay, EGLSyncKHR, EGLint, EGLTimeKHR) = nullptr;
    EGLBoolean (*eglDestroySyncKHR)(EGLDisplay, EGLSyncKHR) = nullptr;
    EGLint (*eglDupNativeFenceFDANDROID)(EGLDisplay, EGLSyncKHR) = nullptr;

    void (*glGenTextures)(GLsizei, GLuint*) = nullptr;
    void (*glDeleteTextures)(GLsizei, const GLuint*) = nullptr;
    void (*glBindTexture)(GLenum, GLuint) = nullptr;
    void (*glTexParameteri)(GLenum, GLenum, GLint) = nullptr;
    void (*glEGLImageTargetTexture2DOES)(GLenum, GLeglImageOES) = nullptr;
    void (*glGenFramebuffers)(GLsizei, GLuint*) = nullptr;
    void (*glDeleteFramebuffers)(GLsizei, const GLuint*) = nullptr;
    void (*glBindFramebuffer)(GLenum, GLuint) = nullptr;
    void (*glFramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint) = nullptr;
    GLenum (*glCheckFramebufferStatus)(GLenum) = nullptr;
    void (*glInvalidateFramebuffer)(GLenum, GLsizei, const GLenum*) = nullptr;
    void (*glDiscardFramebufferEXT)(GLenum, GLsizei, const GLenum*) = nullptr;
    void (*glGenBuffers)(GLsizei, GLuint*) = nullptr;
    void (*glDeleteBuffers)(GLsizei, const GLuint*) = nullptr;
    void (*glBindBuffer)(GLenum, GLuint) = nullptr;
    void (*glBufferData)(GLenum, GLsizeiptr, const void*, GLenum) = nullptr;
    GLuint (*glCreateShader)(GLenum) = nullptr;
    void (*glShaderSource)(GLuint, GLsizei, const GLchar* const*, const GLint*) = nullptr;
    void (*glCompileShader)(GLuint) = nullptr;
    void (*glGetShaderiv)(GLuint, GLenum, GLint*) = nullptr;
    void (*glDeleteShader)(GLuint) = nullptr;
    GLuint (*glCreateProgram)() = nullptr;
    void (*glAttachShader)(GLuint, GLuint) = nullptr;
    void (*glLinkProgram)(GLuint) = nullptr;
    void (*glGetProgramiv)(GLuint, GLenum, GLint*) = nullptr;
    void (*glDeleteProgram)(GLuint) = nullptr;
    void (*glUseProgram)(GLuint) = nullptr;
    GLint (*glGetAttribLocation)(GLuint, const GLchar*) = nullptr;
    GLint (*glGetUniformLocation)(GLuint, const GLchar*) = nullptr;
    void (*glUniform1i)(GLint, GLint) = nullptr;
    void (*glActiveTexture)(GLenum) = nullptr;
    void (*glViewport)(GLint, GLint, GLsizei, GLsizei) = nullptr;
    void (*glDisable)(GLenum) = nullptr;
    void (*glVertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*) = nullptr;
    void (*glEnableVertexAttribArray)(GLuint) = nullptr;
    void (*glDisableVertexAttribArray)(GLuint) = nullptr;
    void (*glDrawArrays)(GLenum, GLint, GLsizei) = nullptr;
    void (*glFlush)() = nullptr;
    void (*glFinish)() = nullptr;
    const GLubyte* (*glGetString)(GLenum) = nullptr;

    void restoreContext(EGLDisplay prevDisp, EGLSurface prevDraw, EGLSurface prevRead,
                        EGLContext prevCtx) const {
        if (!eglMakeCurrent) {
            return;
        }
        if (prevCtx != EGL_NO_CONTEXT && prevDisp != EGL_NO_DISPLAY) {
            if (prevDisp != disp && disp != EGL_NO_DISPLAY) {
                eglMakeCurrent(disp, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            }
            eglMakeCurrent(prevDisp, prevDraw, prevRead, prevCtx);
        } else if (disp != EGL_NO_DISPLAY) {
            eglMakeCurrent(disp, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        }
    }

    // Must be called with |mu| held and |ctx| already current.
    void drainRetiredLocked() {
        for (auto& res : retired) {
            if (res.fbo != 0) {
                glDeleteFramebuffers(1, &res.fbo);
            }
            if (res.dstTex != 0) {
                glDeleteTextures(1, &res.dstTex);
            }
            if (res.dstImg != EGL_NO_IMAGE_KHR) {
                eglDestroyImageKHR(disp, res.dstImg);
            }
            if (res.ahb != nullptr) {
                AHardwareBuffer_release(res.ahb);
            }
        }
        retired.clear();
    }

    // Must be called with |mu| held. Never calls eglMakeCurrent.
    void retireSlotLocked(PooledRgbaSlot& slot) {
        if (slot.blitterFbo == 0 && slot.blitterDstTex == 0 &&
            slot.blitterDstImg == EGL_NO_IMAGE_KHR && slot.ahb == nullptr) {
            return;
        }
        if (initialized && ok && slot.blitterGen == gen) {
            retired.push_back(RetiredSlotResources{
                .fbo = slot.blitterFbo,
                .dstTex = slot.blitterDstTex,
                .dstImg = slot.blitterDstImg,
                .ahb = slot.ahb,
            });
        } else {
            if (slot.blitterDstImg != EGL_NO_IMAGE_KHR && eglDestroyImageKHR) {
                EGLDisplay imgDisp =
                    (slot.blitterDisp != EGL_NO_DISPLAY)
                        ? slot.blitterDisp
                        : ((disp != EGL_NO_DISPLAY)
                               ? disp
                               : (eglGetDisplay ? eglGetDisplay(EGL_DEFAULT_DISPLAY)
                                                : EGL_NO_DISPLAY));
                if (imgDisp != EGL_NO_DISPLAY) {
                    eglDestroyImageKHR(imgDisp, slot.blitterDstImg);
                }
            }
            if (slot.ahb != nullptr) {
                AHardwareBuffer_release(slot.ahb);
            }
        }
        slot.blitterDisp = EGL_NO_DISPLAY;
        slot.blitterFbo = 0;
        slot.blitterDstTex = 0;
        slot.blitterDstImg = EGL_NO_IMAGE_KHR;
        slot.ahb = nullptr;
    }

    // Takes ownership of |fd|. Must be called with |mu| held and |ctx| current.
    void waitOwnedFenceGpuOrCpuLocked(int fd) const {
        if (fd < 0) {
            return;
        }
        if (isSyncFdSignaled(fd)) {
            close(fd);
            return;
        }
        if (eglCreateSyncKHR && eglWaitSyncKHR && eglDestroySyncKHR) {
            const EGLint syncAttrs[] = {EGL_SYNC_NATIVE_FENCE_FD_ANDROID, fd, EGL_NONE};
            EGLSyncKHR sync = eglCreateSyncKHR(disp, EGL_SYNC_NATIVE_FENCE_ANDROID, syncAttrs);
            if (sync != EGL_NO_SYNC_KHR) {
                const EGLint waitRes = eglWaitSyncKHR(disp, sync, 0);
                if (waitRes != EGL_TRUE && eglClientWaitSyncKHR) {
                    eglClientWaitSyncKHR(disp, sync, EGL_SYNC_FLUSH_COMMANDS_BIT_KHR,
                                         2000000000ULL);
                }
                eglDestroySyncKHR(disp, sync);
                return;
            }
        }
        waitSyncFdCpu(fd, 2000);
        close(fd);
    }

    // Must be called with |mu| held and |ctx| current.
    std::shared_ptr<PooledRgbaSlot> allocateSlotLocked(uint32_t slotWidth, uint32_t slotHeight,
                                                       bool isPooled) {
        AHardwareBuffer_Desc dstDesc = {
            .width = slotWidth,
            .height = slotHeight,
            .layers = 1,
            .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
            .usage = AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER |
                     AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE,
        };
        AHardwareBuffer* dstAhb = nullptr;
        if (AHardwareBuffer_allocate(&dstDesc, &dstAhb) != 0 || !dstAhb) {
            return nullptr;
        }
        EGLClientBuffer dstBuf = eglGetNativeClientBufferANDROID(dstAhb);
        const EGLint imgAttrs[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
        EGLImageKHR dstImg =
            dstBuf ? eglCreateImageKHR(disp, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, dstBuf,
                                       imgAttrs)
                   : EGL_NO_IMAGE_KHR;
        if (dstImg == EGL_NO_IMAGE_KHR) {
            AHardwareBuffer_release(dstAhb);
            return nullptr;
        }

        GLuint dstTex = 0;
        glActiveTexture(GL_TEXTURE0);
        glGenTextures(1, &dstTex);
        glBindTexture(GL_TEXTURE_2D, dstTex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, dstImg);

        GLuint fbo = 0;
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dstTex, 0);
        const GLenum fbStatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glBindTexture(GL_TEXTURE_2D, 0);

        if (dstTex == 0 || fbo == 0 || fbStatus != GL_FRAMEBUFFER_COMPLETE) {
            if (fbo != 0) {
                glDeleteFramebuffers(1, &fbo);
            }
            if (dstTex != 0) {
                glDeleteTextures(1, &dstTex);
            }
            eglDestroyImageKHR(disp, dstImg);
            AHardwareBuffer_release(dstAhb);
            return nullptr;
        }

        auto slot = std::make_shared<PooledRgbaSlot>();
        slot->ahb = dstAhb;
        slot->width = slotWidth;
        slot->height = slotHeight;
        slot->blitterDisp = disp;
        slot->blitterDstImg = dstImg;
        slot->blitterDstTex = dstTex;
        slot->blitterFbo = fbo;
        slot->blitterGen = gen;
        slot->pooled = isPooled;
        slot->pendingReaders.store(0, std::memory_order_relaxed);
        return slot;
    }

    bool ensureInitLocked() {
        if (initialized) {
            return ok;
        }
        initialized = true;
        ok = false;
        isEs3 = false;

        void* libEgl = dlopen("libEGL.so", RTLD_LAZY | RTLD_LOCAL);
        void* libGles = dlopen("libGLESv2.so", RTLD_LAZY | RTLD_LOCAL);
        if (!libEgl || !libGles) {
            return false;
        }
#define LOAD_SYM(lib, name) name = reinterpret_cast<decltype(name)>(dlsym(lib, #name))
        LOAD_SYM(libEgl, eglGetDisplay);
        LOAD_SYM(libEgl, eglInitialize);
        LOAD_SYM(libEgl, eglChooseConfig);
        LOAD_SYM(libEgl, eglCreateContext);
        LOAD_SYM(libEgl, eglDestroyContext);
        LOAD_SYM(libEgl, eglCreatePbufferSurface);
        LOAD_SYM(libEgl, eglDestroySurface);
        LOAD_SYM(libEgl, eglMakeCurrent);
        LOAD_SYM(libEgl, eglGetCurrentDisplay);
        LOAD_SYM(libEgl, eglGetCurrentSurface);
        LOAD_SYM(libEgl, eglGetCurrentContext);
        LOAD_SYM(libEgl, eglGetProcAddress);
        LOAD_SYM(libGles, glGenTextures);
        LOAD_SYM(libGles, glDeleteTextures);
        LOAD_SYM(libGles, glBindTexture);
        LOAD_SYM(libGles, glTexParameteri);
        LOAD_SYM(libGles, glGenFramebuffers);
        LOAD_SYM(libGles, glDeleteFramebuffers);
        LOAD_SYM(libGles, glBindFramebuffer);
        LOAD_SYM(libGles, glFramebufferTexture2D);
        LOAD_SYM(libGles, glCheckFramebufferStatus);
        LOAD_SYM(libGles, glInvalidateFramebuffer);
        LOAD_SYM(libGles, glGenBuffers);
        LOAD_SYM(libGles, glDeleteBuffers);
        LOAD_SYM(libGles, glBindBuffer);
        LOAD_SYM(libGles, glBufferData);
        LOAD_SYM(libGles, glCreateShader);
        LOAD_SYM(libGles, glShaderSource);
        LOAD_SYM(libGles, glCompileShader);
        LOAD_SYM(libGles, glGetShaderiv);
        LOAD_SYM(libGles, glDeleteShader);
        LOAD_SYM(libGles, glCreateProgram);
        LOAD_SYM(libGles, glAttachShader);
        LOAD_SYM(libGles, glLinkProgram);
        LOAD_SYM(libGles, glGetProgramiv);
        LOAD_SYM(libGles, glDeleteProgram);
        LOAD_SYM(libGles, glUseProgram);
        LOAD_SYM(libGles, glGetAttribLocation);
        LOAD_SYM(libGles, glGetUniformLocation);
        LOAD_SYM(libGles, glUniform1i);
        LOAD_SYM(libGles, glActiveTexture);
        LOAD_SYM(libGles, glViewport);
        LOAD_SYM(libGles, glDisable);
        LOAD_SYM(libGles, glVertexAttribPointer);
        LOAD_SYM(libGles, glEnableVertexAttribArray);
        LOAD_SYM(libGles, glDisableVertexAttribArray);
        LOAD_SYM(libGles, glDrawArrays);
        LOAD_SYM(libGles, glFlush);
        LOAD_SYM(libGles, glFinish);
        LOAD_SYM(libGles, glGetString);
#undef LOAD_SYM
        if (!eglGetDisplay || !eglInitialize || !eglChooseConfig || !eglCreateContext ||
            !eglCreatePbufferSurface || !eglMakeCurrent || !eglGetProcAddress ||
            !glGenTextures || !glDeleteTextures || !glBindTexture || !glTexParameteri ||
            !glGenFramebuffers || !glDeleteFramebuffers || !glBindFramebuffer ||
            !glFramebufferTexture2D || !glCheckFramebufferStatus || !glGenBuffers ||
            !glDeleteBuffers || !glBindBuffer || !glBufferData || !glDrawArrays || !glFinish) {
            return false;
        }
        eglGetNativeClientBufferANDROID =
            reinterpret_cast<decltype(eglGetNativeClientBufferANDROID)>(
                eglGetProcAddress("eglGetNativeClientBufferANDROID"));
        eglCreateImageKHR = reinterpret_cast<decltype(eglCreateImageKHR)>(
            eglGetProcAddress("eglCreateImageKHR"));
        eglDestroyImageKHR = reinterpret_cast<decltype(eglDestroyImageKHR)>(
            eglGetProcAddress("eglDestroyImageKHR"));
        eglCreateSyncKHR = reinterpret_cast<decltype(eglCreateSyncKHR)>(
            eglGetProcAddress("eglCreateSyncKHR"));
        eglWaitSyncKHR = reinterpret_cast<decltype(eglWaitSyncKHR)>(
            eglGetProcAddress("eglWaitSyncKHR"));
        eglClientWaitSyncKHR = reinterpret_cast<decltype(eglClientWaitSyncKHR)>(
            eglGetProcAddress("eglClientWaitSyncKHR"));
        eglDestroySyncKHR = reinterpret_cast<decltype(eglDestroySyncKHR)>(
            eglGetProcAddress("eglDestroySyncKHR"));
        eglDupNativeFenceFDANDROID = reinterpret_cast<decltype(eglDupNativeFenceFDANDROID)>(
            eglGetProcAddress("eglDupNativeFenceFDANDROID"));
        glEGLImageTargetTexture2DOES =
            reinterpret_cast<decltype(glEGLImageTargetTexture2DOES)>(
                eglGetProcAddress("glEGLImageTargetTexture2DOES"));
        if (!glInvalidateFramebuffer) {
            glInvalidateFramebuffer = reinterpret_cast<decltype(glInvalidateFramebuffer)>(
                eglGetProcAddress("glInvalidateFramebuffer"));
        }
        glDiscardFramebufferEXT = reinterpret_cast<decltype(glDiscardFramebufferEXT)>(
            eglGetProcAddress("glDiscardFramebufferEXT"));
        if (!eglGetNativeClientBufferANDROID || !eglCreateImageKHR || !eglDestroyImageKHR ||
            !glEGLImageTargetTexture2DOES) {
            return false;
        }

        disp = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (disp == EGL_NO_DISPLAY || !eglInitialize(disp, nullptr, nullptr)) {
            disp = EGL_NO_DISPLAY;
            return false;
        }

        EGLConfig cfg = nullptr;
        EGLint numCfg = 0;
        const EGLint cfgAttrsEs3[] = {EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
                                      EGL_ALPHA_SIZE, 8, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                                      EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE};
        if (eglChooseConfig(disp, cfgAttrsEs3, &cfg, 1, &numCfg) && numCfg >= 1) {
            const EGLint ctxAttrsEs3[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
            ctx = eglCreateContext(disp, cfg, EGL_NO_CONTEXT, ctxAttrsEs3);
            if (ctx != EGL_NO_CONTEXT) {
                isEs3 = true;
            }
        }
        if (ctx == EGL_NO_CONTEXT) {
            cfg = nullptr;
            numCfg = 0;
            const EGLint cfgAttrsEs2[] = {EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
                                          EGL_ALPHA_SIZE, 8, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                                          EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE};
            if (!eglChooseConfig(disp, cfgAttrsEs2, &cfg, 1, &numCfg) || numCfg < 1) {
                disp = EGL_NO_DISPLAY;
                return false;
            }
            const EGLint ctxAttrsEs2[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
            ctx = eglCreateContext(disp, cfg, EGL_NO_CONTEXT, ctxAttrsEs2);
        }

        const EGLint pbufAttrs[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
        pbuf = eglCreatePbufferSurface(disp, cfg, pbufAttrs);
        if (ctx == EGL_NO_CONTEXT || pbuf == EGL_NO_SURFACE) {
            if (pbuf != EGL_NO_SURFACE && eglDestroySurface) {
                eglDestroySurface(disp, pbuf);
            }
            if (ctx != EGL_NO_CONTEXT && eglDestroyContext) {
                eglDestroyContext(disp, ctx);
            }
            pbuf = EGL_NO_SURFACE;
            ctx = EGL_NO_CONTEXT;
            disp = EGL_NO_DISPLAY;
            isEs3 = false;
            return false;
        }

        EGLDisplay prevDisp = eglGetCurrentDisplay();
        EGLSurface prevDraw = eglGetCurrentSurface(EGL_DRAW);
        EGLSurface prevRead = eglGetCurrentSurface(EGL_READ);
        EGLContext prevCtx = eglGetCurrentContext();
        if (!eglMakeCurrent(disp, pbuf, pbuf, ctx)) {
            if (eglDestroySurface) {
                eglDestroySurface(disp, pbuf);
            }
            if (eglDestroyContext) {
                eglDestroyContext(disp, ctx);
            }
            pbuf = EGL_NO_SURFACE;
            ctx = EGL_NO_CONTEXT;
            disp = EGL_NO_DISPLAY;
            isEs3 = false;
            return false;
        }

        if (!isEs3 && glDiscardFramebufferEXT && glGetString) {
            const char* exts = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
            if (!exts || strstr(exts, "GL_EXT_discard_framebuffer") == nullptr) {
                glDiscardFramebufferEXT = nullptr;
            }
        }

        const char* vsSrc =
            "attribute vec2 aPos; attribute vec2 aTex; varying vec2 vTex;"
            "void main(){ gl_Position = vec4(aPos, 0.0, 1.0); vTex = aTex; }";
        const char* fsSrc =
            "#extension GL_OES_EGL_image_external : require\n"
            "precision mediump float; varying vec2 vTex; uniform samplerExternalOES uTex;"
            "void main(){ gl_FragColor = vec4(texture2D(uTex, vTex).rgb, 1.0); }";
        GLuint vs = glCreateShader(GL_VERTEX_SHADER);
        glShaderSource(vs, 1, &vsSrc, nullptr);
        glCompileShader(vs);
        GLint vsOk = 0;
        glGetShaderiv(vs, GL_COMPILE_STATUS, &vsOk);
        GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
        glShaderSource(fs, 1, &fsSrc, nullptr);
        glCompileShader(fs);
        GLint fsOk = 0;
        glGetShaderiv(fs, GL_COMPILE_STATUS, &fsOk);
        if (vsOk && fsOk) {
            program = glCreateProgram();
            glAttachShader(program, vs);
            glAttachShader(program, fs);
            glLinkProgram(program);
            GLint linkOk = 0;
            glGetProgramiv(program, GL_LINK_STATUS, &linkOk);
            if (linkOk) {
                aPos = glGetAttribLocation(program, "aPos");
                aTex = glGetAttribLocation(program, "aTex");
                uTex = glGetUniformLocation(program, "uTex");
                if (aPos >= 0 && aTex >= 0) {
                    static const float kQuad[16] = {
                        -1.0f, -1.0f, 0.0f, 0.0f,
                         1.0f, -1.0f, 1.0f, 0.0f,
                        -1.0f,  1.0f, 0.0f, 1.0f,
                         1.0f,  1.0f, 1.0f, 1.0f,
                    };
                    glGenBuffers(1, &vbo);
                    glBindBuffer(GL_ARRAY_BUFFER, vbo);
                    glBufferData(GL_ARRAY_BUFFER, sizeof(kQuad), kQuad, GL_STATIC_DRAW);
                    glBindBuffer(GL_ARRAY_BUFFER, 0);

                    ok = (vbo != 0);
                }
            }
        }
        glDeleteShader(vs);
        glDeleteShader(fs);

        if (!ok) {
            if (vbo != 0) {
                glDeleteBuffers(1, &vbo);
                vbo = 0;
            }
            if (program != 0) {
                glDeleteProgram(program);
                program = 0;
            }
            restoreContext(prevDisp, prevDraw, prevRead, prevCtx);
            if (eglDestroySurface) {
                eglDestroySurface(disp, pbuf);
            }
            if (eglDestroyContext) {
                eglDestroyContext(disp, ctx);
            }
            pbuf = EGL_NO_SURFACE;
            ctx = EGL_NO_CONTEXT;
            disp = EGL_NO_DISPLAY;
            isEs3 = false;
            return false;
        }

        restoreContext(prevDisp, prevDraw, prevRead, prevCtx);
        return true;
    }
};

NativeGlBlitter& getNativeGlBlitter() {
    static NativeGlBlitter sBlitter;
    return sBlitter;
}

}  // namespace

PooledRgbaSlot::~PooledRgbaSlot() {
    if (lastReadFenceFd >= 0) {
        close(lastReadFenceFd);
        lastReadFenceFd = -1;
    }
    if (blitterFbo != 0 || blitterDstTex != 0 || blitterDstImg != EGL_NO_IMAGE_KHR ||
        ahb != nullptr) {
        auto& blitter = getNativeGlBlitter();
        std::lock_guard<std::mutex> lock(blitter.mu);
        blitter.retireSlotLocked(*this);
    }
}

void PooledRgbaSlot::recordReadFence(int fenceFd) {
    if (fenceFd < 0) {
        return;
    }
    int fallbackOldFd = -1;
    {
        std::lock_guard<std::mutex> lock(syncMu);
        if (lastReadFenceFd < 0) {
            lastReadFenceFd = fenceFd;
            return;
        }
        if (isSyncFdSignaled(lastReadFenceFd)) {
            close(lastReadFenceFd);
            lastReadFenceFd = fenceFd;
            return;
        }
        if (isSyncFdSignaled(fenceFd)) {
            close(fenceFd);
            return;
        }
        SyncMergeData data = {};
        memcpy(data.name, "gfxstream_rd", 13);
        data.fd2 = fenceFd;
        data.fence = -1;
        if (ioctl(lastReadFenceFd, static_cast<int>(kSyncIocMerge), &data) == 0 &&
            data.fence >= 0) {
            close(lastReadFenceFd);
            close(fenceFd);
            lastReadFenceFd = data.fence;
            return;
        }
        fallbackOldFd = lastReadFenceFd;
        lastReadFenceFd = fenceFd;
    }
    if (fallbackOldFd >= 0) {
        waitSyncFdCpu(fallbackOldFd, 2000);
        close(fallbackOldFd);
    }
}

// static
std::unique_ptr<ColorBufferGl> ColorBufferGl::createFromExternalAhb(
    EGLDisplay p_display, int p_width, int p_height, GfxstreamFormat format, HandleType hndl,
    ContextHelper* helper, TextureDraw* textureDraw, bool fastBlitSupported,
    const gfxstream::host::FeatureSet& features, PixelReadFormats& pixelReadFormats, void* ahb,
    int ownedAcquireFenceFd, std::shared_ptr<PooledRgbaSlot> pooledVideoSlot) {
    struct OwnedFdGuard {
        int fd = -1;
        ~OwnedFdGuard() {
            if (fd >= 0) {
                close(fd);
            }
        }
        int release() {
            int out = fd;
            fd = -1;
            return out;
        }
    } fenceGuard{ownedAcquireFenceFd};

    if (!ahb || p_width <= 0 || p_height <= 0) {
        return nullptr;
    }

    auto formatOpenglParamsOpt = GetFormatOpenglParameters(format);
    if (!formatOpenglParamsOpt) {
        const std::string formatString = ToString(format);
        GFXSTREAM_ERROR("ColorBufferGl::createFromExternalAhb(format:%s) unsupported.",
                        formatString.c_str());
        return nullptr;
    }
    const FormatOpenglParams& formatOpenglParams = *formatOpenglParamsOpt;

    RecursiveScopedContextBind context(helper);
    if (!context.isOk()) {
        GFXSTREAM_ERROR("Failed to bind context in ColorBufferGl::createFromExternalAhb()");
        return nullptr;
    }

    GetNativeClientBufferFn getNativeClientBuffer = getNativeClientBufferFn();
    if (!getNativeClientBuffer) {
        GFXSTREAM_ERROR("eglGetNativeClientBufferANDROID unavailable");
        return nullptr;
    }

    EGLClientBuffer clientBuf =
        getNativeClientBuffer(reinterpret_cast<const AHardwareBuffer*>(ahb));
    if (!clientBuf) {
        GFXSTREAM_ERROR("eglGetNativeClientBufferANDROID returned null for AHB %p", ahb);
        return nullptr;
    }

    const EGLint attrs[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    EGLImageKHR image = s_egl.eglCreateImageKHR(
        p_display, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, clientBuf, attrs);
    if (image == EGL_NO_IMAGE_KHR) {
        GFXSTREAM_ERROR("eglCreateImageKHR(EGL_NATIVE_BUFFER_ANDROID) failed (err=0x%x)",
                        s_egl.eglGetError());
        return nullptr;
    }

    AHardwareBuffer_Desc ahbDesc = {};
    AHardwareBuffer_describe(reinterpret_cast<const AHardwareBuffer*>(ahb), &ahbDesc);
    const bool ahbIsRgba = ahbDesc.format == AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM ||
                           ahbDesc.format == AHARDWAREBUFFER_FORMAT_R8G8B8X8_UNORM;
    const GLint imageInternalFormat = ahbIsRgba ? GL_RGBA8 : formatOpenglParams.internalFormat;

    if (s_egl.eglSetImageInfoANDROID(p_display, image, p_width, p_height, imageInternalFormat) !=
        EGL_TRUE) {
        GFXSTREAM_ERROR("eglSetImageInfoANDROID failed in ColorBufferGl::createFromExternalAhb()");
        s_egl.eglDestroyImageKHR(p_display, image);
        return nullptr;
    }

    std::unique_ptr<ColorBufferGl> cb{new ColorBufferGl(p_display, hndl, p_width, p_height, helper,
                                                        textureDraw, pixelReadFormats)};
    cb->m_format = format;
    cb->m_fastBlitSupported = fastBlitSupported;
    cb->m_numBytes = static_cast<size_t>(formatOpenglParams.bpp) *
                     static_cast<size_t>(p_width) * static_cast<size_t>(p_height);
    if (get_gfxstream_renderer() == SELECTED_RENDERER_HOST &&
        !features.EglOnEgl.enabled()) {
#ifndef GL_UNSIGNED_INT_8_8_8_8_REV
#define GL_UNSIGNED_INT_8_8_8_8_REV 0x8367
#endif
        cb->m_asyncReadbackType = GL_UNSIGNED_INT_8_8_8_8_REV;
    }

    s_gles2.glGenTextures(1, &cb->m_tex);
    s_gles2.glBindTexture(GL_TEXTURE_2D, cb->m_tex);
    s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    s_gles2.glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, reinterpret_cast<GLeglImageOES>(image));
    s_gles2.glBindTexture(GL_TEXTURE_2D, 0);

    cb->m_eglImage = image;
    cb->m_BRSwizzle = false;
    cb->m_usesRgbaBacking = ahbIsRgba;
    cb->m_needFboReattach = true;
    cb->m_needFormatCheck = false;
    cb->m_importedMemory = true;
    cb->m_pooledVideoSlot = std::move(pooledVideoSlot);

    if (fenceGuard.fd >= 0) {
        if (isSyncFdSignaled(fenceGuard.fd)) {
            // Fence already signaled; fenceGuard closes it on return.
        } else if (s_egl.eglImportImageFenceFDANDROID &&
                   s_egl.eglImportImageFenceFDANDROID(p_display, cb->m_eglImage, fenceGuard.fd) ==
                       EGL_TRUE) {
            fenceGuard.release();
            cb->m_sync = reinterpret_cast<GLsync>(cb->m_eglImage);
        } else {
            waitSyncFdCpu(fenceGuard.fd, 2000);
        }
    }

    return cb;
}

bool ColorBufferGl::importAndroidHardwareBuffer(void* ahb) {
    if (!ahb) {
        return false;
    }
    RecursiveScopedContextBind context(m_helper);
    if (!context.isOk()) {
        GFXSTREAM_ERROR("Failed to bind context in ColorBufferGl::importAndroidHardwareBuffer()");
        return false;
    }

    GetNativeClientBufferFn getNativeClientBuffer = getNativeClientBufferFn();
    if (!getNativeClientBuffer) {
        GFXSTREAM_ERROR("eglGetNativeClientBufferANDROID unavailable");
        return false;
    }

    EGLClientBuffer clientBuf =
        getNativeClientBuffer(reinterpret_cast<const AHardwareBuffer*>(ahb));
    if (!clientBuf) {
        GFXSTREAM_ERROR("eglGetNativeClientBufferANDROID returned null for AHB %p", ahb);
        return false;
    }

    const EGLint attrs[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    EGLImageKHR image = s_egl.eglCreateImageKHR(
        m_display, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, clientBuf, attrs);
    if (image == EGL_NO_IMAGE_KHR) {
        GFXSTREAM_ERROR("eglCreateImageKHR(EGL_NATIVE_BUFFER_ANDROID) failed (err=0x%x)",
                        s_egl.eglGetError());
        return false;
    }

    AHardwareBuffer_Desc ahbDesc = {};
    AHardwareBuffer_describe(reinterpret_cast<const AHardwareBuffer*>(ahb), &ahbDesc);
    const bool ahbIsRgba = ahbDesc.format == AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM ||
                           ahbDesc.format == AHARDWAREBUFFER_FORMAT_R8G8B8X8_UNORM;

    auto cbFormatOpenglParamsOpt = GetFormatOpenglParameters(m_format);
    if (!cbFormatOpenglParamsOpt) {
        const std::string formatString = ToString(m_format);
        GFXSTREAM_ERROR("Unsupported format:%s.", formatString.c_str());
        s_egl.eglDestroyImageKHR(m_display, image);
        return false;
    }
    FormatOpenglParams& cbFormatOpenglParams = *cbFormatOpenglParamsOpt;
    const GLint imageInternalFormat = ahbIsRgba ? GL_RGBA8 : cbFormatOpenglParams.internalFormat;
    if (s_egl.eglSetImageInfoANDROID(m_display, image, m_width, m_height, imageInternalFormat) !=
        EGL_TRUE) {
        GFXSTREAM_ERROR("eglSetImageInfoANDROID failed in ColorBufferGl::importAndroidHardwareBuffer()");
        s_egl.eglDestroyImageKHR(m_display, image);
        return false;
    }

    if (m_fbo) {
        s_gles2.glDeleteFramebuffers(1, &m_fbo);
        m_fbo = 0;
    }
    if (m_scaleRotationFbo) {
        s_gles2.glDeleteFramebuffers(1, &m_scaleRotationFbo);
        m_scaleRotationFbo = 0;
    }
    if (m_yuv_conversion_fbo) {
        s_gles2.glDeleteFramebuffers(1, &m_yuv_conversion_fbo);
        m_yuv_conversion_fbo = 0;
    }

    if (m_eglImage) {
        s_egl.eglDestroyImageKHR(m_display, m_eglImage);
        m_eglImage = nullptr;
    }
    m_sync = nullptr;

    // Recreate a clean texture object before binding the AHB EGLImage and
    // restore non-mipmap sampling parameters so single-level AHB textures
    // remain texture-complete.
    if (m_tex) {
        s_gles2.glDeleteTextures(1, &m_tex);
        m_tex = 0;
    }
    s_gles2.glGenTextures(1, &m_tex);
    s_gles2.glBindTexture(GL_TEXTURE_2D, m_tex);
    s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    s_gles2.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    m_BRSwizzle = false;
    m_usesRgbaBacking = ahbIsRgba;

    m_eglImage = image;
    m_needFboReattach = true;
    m_needFormatCheck = false;
    m_importedMemory = true;
    s_gles2.glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, reinterpret_cast<GLeglImageOES>(m_eglImage));
    return true;
}

// static
bool ColorBufferGl::acquireAndBlitExternalAhb(void* srcAhb, int acquireFenceFd, uint32_t width,
                                              uint32_t height,
                                              std::shared_ptr<PooledRgbaSlot>* outSlot,
                                              int* outBlitDoneFenceFd) {
    if (outSlot) {
        outSlot->reset();
    }
    if (outBlitDoneFenceFd) {
        *outBlitDoneFenceFd = -1;
    }
    if (!srcAhb || width == 0 || height == 0 || !outSlot || !outBlitDoneFenceFd) {
        return false;
    }

    auto& blitter = getNativeGlBlitter();
    std::lock_guard<std::mutex> lock(blitter.mu);
    if (!blitter.ensureInitLocked()) {
        return false;
    }

    EGLDisplay prevDisp = blitter.eglGetCurrentDisplay();
    EGLSurface prevDraw = blitter.eglGetCurrentSurface(EGL_DRAW);
    EGLSurface prevRead = blitter.eglGetCurrentSurface(EGL_READ);
    EGLContext prevCtx = blitter.eglGetCurrentContext();
    if (!blitter.eglMakeCurrent(blitter.disp, blitter.pbuf, blitter.pbuf, blitter.ctx)) {
        return false;
    }

    struct ContextRestorer {
        const NativeGlBlitter& b;
        EGLDisplay disp;
        EGLSurface draw;
        EGLSurface read;
        EGLContext ctx;
        ~ContextRestorer() { b.restoreContext(disp, draw, read, ctx); }
    } restorer{blitter, prevDisp, prevDraw, prevRead, prevCtx};

    blitter.drainRetiredLocked();

    EGLClientBuffer srcBuf = blitter.eglGetNativeClientBufferANDROID(
        reinterpret_cast<const AHardwareBuffer*>(srcAhb));
    const EGLint imgAttrs[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    EGLImageKHR srcImg = srcBuf ? blitter.eglCreateImageKHR(blitter.disp, EGL_NO_CONTEXT,
                                                            EGL_NATIVE_BUFFER_ANDROID, srcBuf,
                                                            imgAttrs)
                                : EGL_NO_IMAGE_KHR;
    if (srcImg == EGL_NO_IMAGE_KHR) {
        return false;
    }

    if (blitter.poolWidth != width || blitter.poolHeight != height) {
        for (auto& oldSlot : blitter.idlePool) {
            if (oldSlot) {
                blitter.retireSlotLocked(*oldSlot);
            }
        }
        blitter.idlePool.clear();
        blitter.drainRetiredLocked();
        blitter.poolWidth = width;
        blitter.poolHeight = height;
    }

    std::shared_ptr<PooledRgbaSlot> slot;
    // 1. Prefer an idle pooled slot with pendingReaders == 0 whose last read fence has signaled.
    for (auto it = blitter.idlePool.begin(); it != blitter.idlePool.end(); ++it) {
        auto& cand = *it;
        if (!cand || cand->pendingReaders.load(std::memory_order_acquire) != 0) {
            continue;
        }
        bool ready = false;
        {
            std::lock_guard<std::mutex> slock(cand->syncMu);
            if (cand->lastReadFenceFd < 0) {
                ready = true;
            } else if (isSyncFdSignaled(cand->lastReadFenceFd)) {
                close(cand->lastReadFenceFd);
                cand->lastReadFenceFd = -1;
                ready = true;
            }
        }
        if (ready) {
            slot = std::move(cand);
            blitter.idlePool.erase(it);
            ++blitter.activePooledCount;
            break;
        }
    }

    // 2. Grow the pool up to kMaxPoolSlots before reusing an unsignaled slot.
    if (!slot && (blitter.activePooledCount + blitter.idlePool.size() <
                  NativeGlBlitter::kMaxPoolSlots)) {
        slot = blitter.allocateSlotLocked(width, height, /*isPooled=*/true);
        if (slot) {
            ++blitter.activePooledCount;
        }
    }

    // 3. Reuse the oldest idle slot with pendingReaders == 0 and wait on its lastReadFenceFd.
    if (!slot) {
        for (auto it = blitter.idlePool.begin(); it != blitter.idlePool.end(); ++it) {
            auto& cand = *it;
            if (!cand || cand->pendingReaders.load(std::memory_order_acquire) != 0) {
                continue;
            }
            slot = std::move(cand);
            blitter.idlePool.erase(it);
            ++blitter.activePooledCount;
            break;
        }
    }

    // 4. Overflow fallback: allocate a transient unpooled slot rather than blocking.
    if (!slot) {
        slot = blitter.allocateSlotLocked(width, height, /*isPooled=*/false);
    }

    if (!slot) {
        blitter.eglDestroyImageKHR(blitter.disp, srcImg);
        return false;
    }

    int slotReadFd = -1;
    {
        std::lock_guard<std::mutex> slock(slot->syncMu);
        slotReadFd = slot->lastReadFenceFd;
        slot->lastReadFenceFd = -1;
    }
    if (slotReadFd >= 0) {
        blitter.waitOwnedFenceGpuOrCpuLocked(slotReadFd);
    }

    if (acquireFenceFd >= 0 && !isSyncFdSignaled(acquireFenceFd)) {
        const int dupFd = dup(acquireFenceFd);
        if (dupFd >= 0) {
            blitter.waitOwnedFenceGpuOrCpuLocked(dupFd);
        } else {
            waitSyncFdCpu(acquireFenceFd, 2000);
        }
    }

    blitter.glBindFramebuffer(GL_FRAMEBUFFER, slot->blitterFbo);
    const GLenum colorAttachment = GL_COLOR_ATTACHMENT0;
    if (blitter.isEs3 && blitter.glInvalidateFramebuffer) {
        blitter.glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &colorAttachment);
    } else if (blitter.glDiscardFramebufferEXT) {
        blitter.glDiscardFramebufferEXT(GL_FRAMEBUFFER, 1, &colorAttachment);
    }

    // Create a fresh EXTERNAL_OES texture name per frame (zero storage allocation) so the
    // blitter context never pins the last decoder's YUV AHB after playback ends and avoids
    // Mali-G76 quirks when retargeting one EXTERNAL_OES texture across NV12/P010/stride changes.
    GLuint srcTex = 0;
    blitter.glGenTextures(1, &srcTex);
    blitter.glActiveTexture(GL_TEXTURE0);
    blitter.glBindTexture(GL_TEXTURE_EXTERNAL_OES, srcTex);
    blitter.glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    blitter.glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    blitter.glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    blitter.glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    blitter.glEGLImageTargetTexture2DOES(GL_TEXTURE_EXTERNAL_OES, srcImg);

    blitter.glViewport(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
    blitter.glDisable(GL_BLEND);
    blitter.glDisable(GL_SCISSOR_TEST);
    blitter.glDisable(GL_DEPTH_TEST);
    blitter.glDisable(GL_CULL_FACE);
    blitter.glUseProgram(blitter.program);
    if (blitter.uTex >= 0) {
        blitter.glUniform1i(blitter.uTex, 0);
    }
    blitter.glBindBuffer(GL_ARRAY_BUFFER, blitter.vbo);
    blitter.glEnableVertexAttribArray(static_cast<GLuint>(blitter.aPos));
    blitter.glEnableVertexAttribArray(static_cast<GLuint>(blitter.aTex));
    blitter.glVertexAttribPointer(static_cast<GLuint>(blitter.aPos), 2, GL_FLOAT, GL_FALSE,
                                  4 * sizeof(float), reinterpret_cast<const void*>(0));
    blitter.glVertexAttribPointer(static_cast<GLuint>(blitter.aTex), 2, GL_FLOAT, GL_FALSE,
                                  4 * sizeof(float),
                                  reinterpret_cast<const void*>(2 * sizeof(float)));
    blitter.glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    blitter.glDisableVertexAttribArray(static_cast<GLuint>(blitter.aPos));
    blitter.glDisableVertexAttribArray(static_cast<GLuint>(blitter.aTex));
    blitter.glBindBuffer(GL_ARRAY_BUFFER, 0);
    blitter.glBindFramebuffer(GL_FRAMEBUFFER, 0);
    blitter.glBindTexture(GL_TEXTURE_EXTERNAL_OES, 0);
    if (srcTex != 0) {
        blitter.glDeleteTextures(1, &srcTex);
    }

    int blitDoneFd = -1;
    if (blitter.eglCreateSyncKHR && blitter.eglDupNativeFenceFDANDROID &&
        blitter.eglDestroySyncKHR && blitter.glFlush) {
        EGLSyncKHR sync = blitter.eglCreateSyncKHR(
            blitter.disp, EGL_SYNC_NATIVE_FENCE_ANDROID, nullptr);
        if (sync != EGL_NO_SYNC_KHR) {
            blitter.glFlush();
            blitDoneFd = blitter.eglDupNativeFenceFDANDROID(blitter.disp, sync);
            blitter.eglDestroySyncKHR(blitter.disp, sync);
        }
    }
    if (blitDoneFd < 0) {
        blitter.glFinish();
    }

    blitter.eglDestroyImageKHR(blitter.disp, srcImg);

    *outSlot = std::move(slot);
    *outBlitDoneFenceFd = blitDoneFd;
    return true;
}

// static
void ColorBufferGl::returnPooledRgbaSlot(std::shared_ptr<PooledRgbaSlot> slot) {
    if (!slot) {
        return;
    }
    auto& blitter = getNativeGlBlitter();
    {
        std::lock_guard<std::mutex> lock(blitter.mu);
        if (slot->pooled && slot->blitterGen == blitter.gen && blitter.activePooledCount > 0) {
            --blitter.activePooledCount;
        }
        if (slot->pooled && blitter.initialized && blitter.ok &&
            slot->blitterGen == blitter.gen && slot->width == blitter.poolWidth &&
            slot->height == blitter.poolHeight &&
            blitter.idlePool.size() < NativeGlBlitter::kMaxPoolSlots) {
            blitter.idlePool.push_back(std::move(slot));
            return;
        }
        blitter.retireSlotLocked(*slot);
    }
}

// static
void ColorBufferGl::teardownExternalAhbBlitter() {
    auto& blitter = getNativeGlBlitter();
    std::lock_guard<std::mutex> lock(blitter.mu);
    ++blitter.gen;
    if (!blitter.initialized) {
        EGLDisplay fallbackDisp =
            (blitter.disp != EGL_NO_DISPLAY)
                ? blitter.disp
                : (blitter.eglGetDisplay ? blitter.eglGetDisplay(EGL_DEFAULT_DISPLAY)
                                         : EGL_NO_DISPLAY);
        for (auto& slot : blitter.idlePool) {
            if (!slot) {
                continue;
            }
            if (slot->blitterDstImg != EGL_NO_IMAGE_KHR && blitter.eglDestroyImageKHR) {
                EGLDisplay imgDisp = (slot->blitterDisp != EGL_NO_DISPLAY) ? slot->blitterDisp
                                                                           : fallbackDisp;
                if (imgDisp != EGL_NO_DISPLAY) {
                    blitter.eglDestroyImageKHR(imgDisp, slot->blitterDstImg);
                }
            }
            if (slot->ahb != nullptr) {
                AHardwareBuffer_release(slot->ahb);
                slot->ahb = nullptr;
            }
            slot->blitterDisp = EGL_NO_DISPLAY;
            slot->blitterFbo = 0;
            slot->blitterDstTex = 0;
            slot->blitterDstImg = EGL_NO_IMAGE_KHR;
        }
        blitter.idlePool.clear();
        for (auto& res : blitter.retired) {
            if (res.dstImg != EGL_NO_IMAGE_KHR && fallbackDisp != EGL_NO_DISPLAY &&
                blitter.eglDestroyImageKHR) {
                blitter.eglDestroyImageKHR(fallbackDisp, res.dstImg);
            }
            if (res.ahb != nullptr) {
                AHardwareBuffer_release(res.ahb);
            }
        }
        blitter.retired.clear();
        blitter.poolWidth = 0;
        blitter.poolHeight = 0;
        blitter.activePooledCount = 0;
        return;
    }

    EGLDisplay prevDisp = blitter.eglGetCurrentDisplay ? blitter.eglGetCurrentDisplay()
                                                       : EGL_NO_DISPLAY;
    EGLSurface prevDraw = blitter.eglGetCurrentSurface ? blitter.eglGetCurrentSurface(EGL_DRAW)
                                                       : EGL_NO_SURFACE;
    EGLSurface prevRead = blitter.eglGetCurrentSurface ? blitter.eglGetCurrentSurface(EGL_READ)
                                                       : EGL_NO_SURFACE;
    EGLContext prevCtx = blitter.eglGetCurrentContext ? blitter.eglGetCurrentContext()
                                                      : EGL_NO_CONTEXT;
    const bool prevWasBlitter = (prevCtx == blitter.ctx && prevCtx != EGL_NO_CONTEXT);

    bool madeCurrent = false;
    if (blitter.disp != EGL_NO_DISPLAY && blitter.ctx != EGL_NO_CONTEXT &&
        blitter.pbuf != EGL_NO_SURFACE && blitter.eglMakeCurrent) {
        madeCurrent = blitter.eglMakeCurrent(blitter.disp, blitter.pbuf, blitter.pbuf, blitter.ctx)
                      == EGL_TRUE;
    }

    for (auto& slot : blitter.idlePool) {
        if (!slot) {
            continue;
        }
        blitter.retired.push_back(RetiredSlotResources{
            .fbo = slot->blitterFbo,
            .dstTex = slot->blitterDstTex,
            .dstImg = slot->blitterDstImg,
            .ahb = slot->ahb,
        });
        slot->blitterFbo = 0;
        slot->blitterDstTex = 0;
        slot->blitterDstImg = EGL_NO_IMAGE_KHR;
        slot->ahb = nullptr;
    }
    blitter.idlePool.clear();

    if (madeCurrent) {
        blitter.drainRetiredLocked();
        if (blitter.vbo != 0 && blitter.glDeleteBuffers) {
            blitter.glDeleteBuffers(1, &blitter.vbo);
        }
        if (blitter.program != 0 && blitter.glDeleteProgram) {
            blitter.glDeleteProgram(blitter.program);
        }
    } else {
        for (auto& res : blitter.retired) {
            if (res.dstImg != EGL_NO_IMAGE_KHR && blitter.disp != EGL_NO_DISPLAY &&
                blitter.eglDestroyImageKHR) {
                blitter.eglDestroyImageKHR(blitter.disp, res.dstImg);
            }
            if (res.ahb != nullptr) {
                AHardwareBuffer_release(res.ahb);
            }
        }
        blitter.retired.clear();
    }

    if (blitter.disp != EGL_NO_DISPLAY && blitter.eglMakeCurrent) {
        blitter.eglMakeCurrent(blitter.disp, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    if (blitter.disp != EGL_NO_DISPLAY) {
        if (blitter.pbuf != EGL_NO_SURFACE && blitter.eglDestroySurface) {
            blitter.eglDestroySurface(blitter.disp, blitter.pbuf);
        }
        if (blitter.ctx != EGL_NO_CONTEXT && blitter.eglDestroyContext) {
            blitter.eglDestroyContext(blitter.disp, blitter.ctx);
        }
        // Never call eglTerminate(blitter.disp): EGL_DEFAULT_DISPLAY is shared
        // across EglOsEglDisplay and NativeEglPresenter in the same process.
    }

    if (madeCurrent && !prevWasBlitter && prevCtx != EGL_NO_CONTEXT && prevDisp != EGL_NO_DISPLAY &&
        blitter.eglMakeCurrent) {
        blitter.eglMakeCurrent(prevDisp, prevDraw, prevRead, prevCtx);
    }

    blitter.initialized = false;
    blitter.ok = false;
    blitter.isEs3 = false;
    blitter.disp = EGL_NO_DISPLAY;
    blitter.ctx = EGL_NO_CONTEXT;
    blitter.pbuf = EGL_NO_SURFACE;
    blitter.program = 0;
    blitter.vbo = 0;
    blitter.aPos = -1;
    blitter.aTex = -1;
    blitter.uTex = -1;
    blitter.poolWidth = 0;
    blitter.poolHeight = 0;
    blitter.activePooledCount = 0;
}
#endif

bool ColorBufferGl::importEglNativePixmap(void* pixmap, bool preserveContent) {
    EGLImageKHR image = s_egl.eglCreateImageKHR(m_display, EGL_NO_CONTEXT, EGL_NATIVE_PIXMAP_KHR, pixmap, nullptr);

    if (image == EGL_NO_IMAGE_KHR) {
        fprintf(stderr, "%s: error: failed to import pixmap\n", __func__);
        return false;
    }

    // Assume pixmap is compatible with ColorBufferGl's current dimensions and internal format.
    // Note: YUV resource formats will automatically be converted by this helper function to their
    // corresponding host format (i.e. RGBA8888) for the internal format. This provides identical
    // behavior to what is set on eglSetImageInfoAndroid() during initial ColorBufferGl creation.
    auto cbFormatOpenglParamsOpt = GetFormatOpenglParameters(m_format);
    if (!cbFormatOpenglParamsOpt) {
        const std::string formatString = ToString(m_format);
        GFXSTREAM_ERROR("Unsupported format:%s.", formatString.c_str());
        return false;
    }
    FormatOpenglParams& cbFormatOpenglParams = *cbFormatOpenglParamsOpt;

    EGLBoolean setInfoRes = s_egl.eglSetImageInfoANDROID(m_display, image, m_width, m_height,
                                                         cbFormatOpenglParams.internalFormat);
    if (EGL_TRUE != setInfoRes) {
        fprintf(stderr, "%s: error: failed to set image info\n", __func__);
        s_egl.eglDestroyImageKHR(m_display, image);
        return false;
    }

    RecursiveScopedContextBind context(m_helper);

    std::vector<uint8_t> contents;
    if (preserveContent) {
        readContents(&contents);
    }

    s_gles2.glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, (GLeglImageOES)NULL);
    s_egl.eglDestroyImageKHR(m_display, m_eglImage);
    m_sync = nullptr;

    m_eglImage = image;
    m_importedMemory = false;
    m_usesRgbaBacking = (cbFormatOpenglParams.internalFormat == GL_RGBA8);
    s_gles2.glBindTexture(GL_TEXTURE_2D, m_tex);
    s_gles2.glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, (GLeglImageOES)m_eglImage);

    if (preserveContent) {
        replaceContents(contents.data(), contents.size());
    }

    return true;
}

}  // namespace gl
}  // namespace host
}  // namespace gfxstream
