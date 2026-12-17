// Copyright 2022 The Android Open Source Project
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

#include "color_buffer.h"

#if GFXSTREAM_ENABLE_HOST_GLES
#include "host/gl/emulation_gl.h"
#endif
#include "frame_buffer.h"
#include "gfxstream/common/logging.h"
#include "gfxstream/host/external_object_manager.h"
#include "gfxstream/host/gfxstream_format.h"
#include "vulkan/color_buffer_vk.h"
#include "vulkan/vk_common_operations.h"
#include <cinttypes>
#ifdef __ANDROID__
#include <android/hardware_buffer.h>
#include <errno.h>
#include <poll.h>
#include <unistd.h>
#endif

namespace gfxstream {
namespace host {
namespace {

#if GFXSTREAM_ENABLE_HOST_GLES
using gl::ColorBufferGl;
#endif
using vk::ColorBufferVk;

// ColorBufferVk natively supports YUV images. However, ColorBufferGl
// needs to emulate YUV support by having an underlying RGBA texture
// and adding in additional YUV<->RGBA conversions when needed. The
// memory should not be shared between the VK YUV image and the GL RGBA
// texture.
bool shouldAttemptExternalMemorySharing(GfxstreamFormat format) {
    return !gfxstream::host::IsYuvFormat(format);
}

GfxstreamFormat GfxstreamFormatFromUint32(uint32_t value) {
    if (!IsValidGfxstreamFormat(value)) {
        GFXSTREAM_ERROR("Unsupported gfxstream format: %u", value);
        return GfxstreamFormat::UNKNOWN;
    }
    return static_cast<GfxstreamFormat>(value);
}

uint32_t GfxstreamFormatToUint32(GfxstreamFormat format) {
    return static_cast<uint32_t>(format);
}

#if defined(__ANDROID__) && GFXSTREAM_ENABLE_HOST_GLES
uint32_t gfxstreamFormatToAhbFormat(GfxstreamFormat format) {
    switch (format) {
        case GfxstreamFormat::R8G8B8A8_UNORM:
            return AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
        case GfxstreamFormat::R8G8B8X8_UNORM:
            return AHARDWAREBUFFER_FORMAT_R8G8B8X8_UNORM;
        case GfxstreamFormat::R5G6B5_UNORM:
            return AHARDWAREBUFFER_FORMAT_R5G6B5_UNORM;
        case GfxstreamFormat::B8G8R8A8_UNORM:
            // Allocate standard NDK R8G8B8A8_UNORM so Android HWC Tier 1 can scan out
            // XRGB8888/ARGB8888 ColorBuffers directly without deprecated format 5 hazards;
            // ColorBufferGl tracks m_ahbUsesRgbaBacking for CPU subUpdate/readback swaps.
            return AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
        case GfxstreamFormat::R16G16B16A16_FLOAT:
            return AHARDWAREBUFFER_FORMAT_R16G16B16A16_FLOAT;
        case GfxstreamFormat::R10G10B10A2_UNORM:
            return AHARDWAREBUFFER_FORMAT_R10G10B10A2_UNORM;
        default:
            return 0;
    }
}
#endif

}  // namespace

class ColorBuffer::Impl : public LazySnapshotObj<ColorBuffer::Impl> {
   public:
    static std::unique_ptr<Impl> create(gl::EmulationGl* emulationGl, vk::VkEmulation* emulationVk,
                                        uint32_t width, uint32_t height, GfxstreamFormat format,
                                        HandleType handle, gfxstream::Stream* stream = nullptr,
                                        bool linear = false, bool allowGlOnlyRgbaAhb = false);

    static std::unique_ptr<Impl> import(gl::EmulationGl* emulationGl, vk::VkEmulation* emulationVk,
                                        HandleType handle,
                                        const struct stream_renderer_handle* importHandle,
                                        const struct stream_renderer_import_data* importData,
                                        int acquireFenceFd = -1);

    static std::unique_ptr<Impl> onLoad(gl::EmulationGl* emulationGl, vk::VkEmulation* emulationVk,
                                        gfxstream::Stream* stream);

    bool onSave(gfxstream::Stream* stream);
    void restore();

    HandleType getHndl() const { return mHandle; }
    uint32_t getWidth() const { return mWidth; }
    uint32_t getHeight() const { return mHeight; }
    GfxstreamFormat getFormat() const { return mFormat; }

    void readToBytes(int x, int y, int width, int height, GfxstreamFormat pixelsFormat,
                     void* outPixels, uint64_t outPixelsSize);
    void readToBytesScaled(int pixelsWidth, int pixelsHeight, int pixelsRotation, Rect rect,
                           GfxstreamFormat pixelsFormat, void* outPixels,
                           const std::optional<std::array<float, 16>>& colorTransform);
    void readYuvToBytes(int x, int y, int width, int height, void* outPixels,
                        uint32_t outPixelsSize);

    bool updateFromBytes(int x, int y, int width, int height, GfxstreamFormat pixelsFormat,
                         const void* pixels, void* metadata = nullptr);
    bool updateGlFromBytes(const void* bytes, std::size_t bytesSize);

    bool flushFromGl();
    bool flushFromVk();
    bool flushFromVkBytes(const void* bytes, size_t bytesSize);
    bool invalidateForGl();
    bool invalidateForVk();
    bool invalidateForBackend(Backend backend);
    bool flushFromBackend(Backend backend);
    bool importHandle(void* handle, bool preserveContent);

    std::optional<BlobDescriptorInfo> exportBlob();

    gl::ColorBufferGl* getColorBufferGl() const {
#if GFXSTREAM_ENABLE_HOST_GLES
        return mColorBufferGl.get();
#else
        return nullptr;
#endif
    }

    vk::ColorBufferVk* getColorBufferVk() const { return mColorBufferVk.get(); }

   private:
    Impl(HandleType, uint32_t width, uint32_t height, GfxstreamFormat format);

   public:
    ~Impl() {
#if defined(__ANDROID__) && GFXSTREAM_ENABLE_HOST_GLES
        mColorBufferGl.reset();
        if (mPooledSlot) {
            gl::ColorBufferGl::returnPooledRgbaSlot(std::move(mPooledSlot));
        }
        if (mOwnedAhb) {
            AHardwareBuffer_release(mOwnedAhb);
            mOwnedAhb = nullptr;
        }
#endif
    }

   private:
    const HandleType mHandle;
    const uint32_t mWidth;
    const uint32_t mHeight;
    const GfxstreamFormat mFormat;

#if GFXSTREAM_ENABLE_HOST_GLES
    // If GL emulation is enabled.
    std::unique_ptr<ColorBufferGl> mColorBufferGl;
#ifdef __ANDROID__
    AHardwareBuffer* mOwnedAhb = nullptr;
    std::shared_ptr<gl::PooledRgbaSlot> mPooledSlot;
#endif
#endif

    // If Vk emulation is enabled.
    std::unique_ptr<ColorBufferVk> mColorBufferVk;

    bool mGlAndVkAreSharingExternalMemory = false;
    bool mGlTexDirty = false;

    static constexpr uint32_t kSnapshotMagicNumber = 0xCAFEFACE;
};

ColorBuffer::Impl::Impl(HandleType handle, uint32_t width, uint32_t height, GfxstreamFormat format)
    : mHandle(handle), mWidth(width), mHeight(height), mFormat(format) {}

/*static*/
std::unique_ptr<ColorBuffer::Impl> ColorBuffer::Impl::create(
    gl::EmulationGl* emulationGl, vk::VkEmulation* emulationVk, uint32_t width, uint32_t height,
    GfxstreamFormat format, HandleType handle, gfxstream::Stream* stream, bool linear,
    bool allowGlOnlyRgbaAhb) {
    if (format == GfxstreamFormat::UNKNOWN) {
        GFXSTREAM_ERROR("Invalid format for color buffer %u, with size %ux%u", handle, width,
                        height);
        return nullptr;
    }
    std::unique_ptr<Impl> colorBuffer(new Impl(handle, width, height, format));

    if (stream) {
        // When vk snapshot enabled, mNeedRestore will be touched and set to false immediately.
        colorBuffer->mNeedRestore = true;
    }

#if GFXSTREAM_ENABLE_HOST_GLES
    if (emulationGl) {
        if (stream) {
            colorBuffer->mColorBufferGl = emulationGl->loadColorBuffer(stream);
        } else {
            colorBuffer->mColorBufferGl =
                emulationGl->createColorBuffer(width, height, format, handle);
        }
        if (!colorBuffer->mColorBufferGl) {
            GFXSTREAM_ERROR("Failed to initialize ColorBufferGl.");
            return nullptr;
        }
    }
#endif

    bool skipColorBufferVk = false;
#if defined(__ANDROID__) && GFXSTREAM_ENABLE_HOST_GLES
    // Only non-blob RESOURCE_CREATE_3D B8G8R8A8/B8G8R8X8 ColorBuffers (e.g., libasl-gbm /
    // wlroots XRGB8888 scanout, which explicitly pass allowGlOnlyRgbaAhb == true) skip
    // ColorBufferVk so mOwnedAhb allocates a standard NDK R8G8B8A8_UNORM AHB eligible for
    // HWC Tier 1 direct scanout. Blob ColorBuffers and renderControl callers keep ColorBufferVk.
    if (allowGlOnlyRgbaAhb && emulationGl && !stream &&
        format == GfxstreamFormat::B8G8R8A8_UNORM) {
        skipColorBufferVk = true;
    }
#else
    (void)allowGlOnlyRgbaAhb;
#endif

    if (emulationVk && !skipColorBufferVk) {
#if GFXSTREAM_ENABLE_HOST_GLES
        const bool vulkanOnly = colorBuffer->mColorBufferGl == nullptr;
#else
        const bool vulkanOnly = true;
#endif
        const uint32_t memoryProperty = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
            (linear ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT : 0);
        const uint32_t mipLevels = 1;
        colorBuffer->mColorBufferVk = vk::ColorBufferVk::create(
            *emulationVk, handle, width, height, format, vulkanOnly, memoryProperty, mipLevels);
        if (!colorBuffer->mColorBufferVk) {
            if (emulationGl) {
                // Historically, ColorBufferVk setup was deferred until the first actual Vulkan
                // usage. This allowed ColorBufferVk setup failures to be unintentionally avoided.
            } else {
                GFXSTREAM_ERROR("Failed to initialize ColorBufferVk.");
                return nullptr;
            }
        }
    }

#if GFXSTREAM_ENABLE_HOST_GLES
    bool vkSnapshotEnabled = emulationVk && emulationVk->getFeatures().VulkanSnapshots.enabled();

    if ((!stream || vkSnapshotEnabled) && colorBuffer->mColorBufferGl &&
        colorBuffer->mColorBufferVk && shouldAttemptExternalMemorySharing(format)) {
        colorBuffer->touch();
        auto memoryExport = emulationVk->exportColorBufferMemory(handle);
        if (memoryExport) {
#ifdef __ANDROID__
            if (memoryExport->handleInfo.streamHandleType == STREAM_HANDLE_TYPE_PLATFORM_AHB) {
                if (colorBuffer->mColorBufferGl->importAndroidHardwareBuffer(
                        reinterpret_cast<void*>(
                            static_cast<uintptr_t>(memoryExport->handleInfo.handle)))) {
                    colorBuffer->mGlAndVkAreSharingExternalMemory = true;
                } else {
                    GFXSTREAM_ERROR("Failed to import AHB to ColorBufferGl:%d", handle);
                }
            } else
#endif
            if (colorBuffer->mColorBufferGl->importMemory(
                    memoryExport->handleInfo.toManagedDescriptor(), memoryExport->size,
                    memoryExport->dedicatedAllocation, memoryExport->linearTiling)) {
                colorBuffer->mGlAndVkAreSharingExternalMemory = true;
            } else {
                GFXSTREAM_ERROR("Failed to import memory to ColorBufferGl:%d", handle);
            }
        }
    }
#ifdef __ANDROID__
    // Do not silently fall back to an RGBA8 GL-only AHB when a Vulkan-backed
    // B8G8R8A8 buffer (allowGlOnlyRgbaAhb == false) failed ColorBufferVk setup.
    const bool allowOwnedAhbFallback =
        !(emulationVk && !allowGlOnlyRgbaAhb && format == GfxstreamFormat::B8G8R8A8_UNORM);
    if ((!stream || vkSnapshotEnabled) && colorBuffer->mColorBufferGl &&
        !colorBuffer->mColorBufferVk && allowOwnedAhbFallback &&
        shouldAttemptExternalMemorySharing(format)) {
        const uint32_t ahbFmt = gfxstreamFormatToAhbFormat(format);
        if (ahbFmt != 0 && width > 0 && height > 0) {
            AHardwareBuffer_Desc desc = {
                .width = width,
                .height = height,
                .layers = 1,
                .format = ahbFmt,
                .usage = AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER |
                         AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                         AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY,
            };
            AHardwareBuffer* ahb = nullptr;
            if (AHardwareBuffer_allocate(&desc, &ahb) != 0 || !ahb) {
                desc.usage &= ~AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY;
                AHardwareBuffer_allocate(&desc, &ahb);
            }
            if (ahb) {
                if (colorBuffer->mColorBufferGl->importAndroidHardwareBuffer(ahb)) {
                    colorBuffer->mOwnedAhb = ahb;
                } else {
                    AHardwareBuffer_release(ahb);
                }
            }
        }
    }
#endif
#endif

    if (colorBuffer->mColorBufferVk && stream) {
        auto behavior = colorBuffer->mGlAndVkAreSharingExternalMemory
                            ? vk::LoadImageBehavior::SkipImageContent
                            : vk::LoadImageBehavior::LoadImageContent;
        if (!colorBuffer->mColorBufferVk->onLoad(stream, behavior)) {
            GFXSTREAM_ERROR("ColorBufferVk could not be loaded");
            return nullptr;
        }
    }

    return colorBuffer;
}

/*static*/
std::unique_ptr<ColorBuffer::Impl> ColorBuffer::Impl::import(
    gl::EmulationGl* emulationGl, vk::VkEmulation* emulationVk, HandleType handle,
    const struct stream_renderer_handle* importHandle,
    const struct stream_renderer_import_data* importData, int acquireFenceFd) {
    if (!importHandle || !importData) {
        GFXSTREAM_ERROR("Failed to import ColorBuffer:%u: missing import data.", handle);
        return nullptr;
    }

    auto formatOpt = GetGfxstreamFormatFromDrmFormat(importData->info_3d.drm_fourcc);
    if (!formatOpt) {
        GFXSTREAM_ERROR("Failed to import ColorBuffer:%u: unsupported drm_fourcc %u.", handle,
                        importData->info_3d.drm_fourcc);
        return nullptr;
    }
    const GfxstreamFormat format = *formatOpt;
    const uint32_t width = importData->info_3d.width ? importData->info_3d.width : 1;
    const uint32_t height = importData->info_3d.height ? importData->info_3d.height : 1;

#if defined(__ANDROID__) && GFXSTREAM_ENABLE_HOST_GLES
    if (emulationGl && importHandle->handle_type == STREAM_HANDLE_TYPE_PLATFORM_AHB &&
        !(importData->flags & STREAM_RENDERER_IMPORT_FLAG_VULKAN_INFO)) {
        auto* srcAhb = reinterpret_cast<AHardwareBuffer*>(
            static_cast<uintptr_t>(importHandle->os_handle));
        if (!srcAhb) {
            GFXSTREAM_ERROR("Failed to import AHB ColorBuffer:%u: null AHardwareBuffer.", handle);
            return nullptr;
        }
        auto waitFenceCpu = [](int fd) {
            if (fd < 0) {
                return;
            }
            struct pollfd pfd = {fd, POLLIN, 0};
            int ret = 0;
            do {
                ret = poll(&pfd, 1, 2000);
            } while (ret < 0 && errno == EINTR);
        };
        if (gfxstream::host::IsYuvFormat(format)) {
            std::shared_ptr<gl::PooledRgbaSlot> pooledSlot;
            int blitDoneFd = -1;
            if (!ColorBufferGl::acquireAndBlitExternalAhb(srcAhb, acquireFenceFd, width, height,
                                                          &pooledSlot, &blitDoneFd) ||
                !pooledSlot || !pooledSlot->ahb) {
                if (blitDoneFd >= 0) {
                    close(blitDoneFd);
                }
                if (pooledSlot) {
                    ColorBufferGl::returnPooledRgbaSlot(std::move(pooledSlot));
                }
                GFXSTREAM_ERROR("Failed to blit YUV AHB ColorBuffer:%u.", handle);
                return nullptr;
            }
            if (blitDoneFd >= 0) {
                const int releaseFenceDup = dup(blitDoneFd);
                if (releaseFenceDup >= 0) {
                    ExternalObjectManager::get()->notifyExternalAhbReleaseFence(
                        handle, releaseFenceDup);
                } else {
                    waitFenceCpu(blitDoneFd);
                }
            }
            const int slotGuardFd = (blitDoneFd >= 0) ? dup(blitDoneFd) : -1;
            auto colorBufferGl = emulationGl->importAndroidHardwareBufferColorBuffer(
                width, height, format, handle, pooledSlot->ahb, blitDoneFd, pooledSlot);
            if (!colorBufferGl) {
                if (slotGuardFd >= 0) {
                    pooledSlot->recordReadFence(slotGuardFd);
                }
                ColorBufferGl::returnPooledRgbaSlot(std::move(pooledSlot));
                GFXSTREAM_ERROR("Failed to import pooled RGBA8 AHB ColorBuffer:%u.", handle);
                return nullptr;
            }
            if (slotGuardFd >= 0) {
                close(slotGuardFd);
            }
            std::unique_ptr<Impl> colorBuffer(new Impl(handle, width, height, format));
            colorBuffer->mColorBufferGl = std::move(colorBufferGl);
            colorBuffer->mPooledSlot = std::move(pooledSlot);
            return colorBuffer;
        }

        int ownedFenceFd = -1;
        if (acquireFenceFd >= 0) {
            ownedFenceFd = dup(acquireFenceFd);
            if (ownedFenceFd < 0) {
                waitFenceCpu(acquireFenceFd);
            }
        }
        auto colorBufferGl = emulationGl->importAndroidHardwareBufferColorBuffer(
            width, height, format, handle, srcAhb, ownedFenceFd, nullptr);
        if (!colorBufferGl) {
            GFXSTREAM_ERROR("Failed to import RGB AHB ColorBuffer:%u.", handle);
            return nullptr;
        }
        AHardwareBuffer_acquire(srcAhb);
        std::unique_ptr<Impl> colorBuffer(new Impl(handle, width, height, format));
        colorBuffer->mColorBufferGl = std::move(colorBufferGl);
        colorBuffer->mOwnedAhb = srcAhb;
        return colorBuffer;
    }
#else
    (void)acquireFenceFd;
#endif

    if (emulationGl) {
        GFXSTREAM_ERROR("Failed to import ColorBuffer:%u: EmulationGl not supported.", handle);
        return nullptr;
    }
    if (!emulationVk) {
        GFXSTREAM_ERROR("Failed to import ColorBuffer:%u: VkEmulation not available.", handle);
        return nullptr;
    }

    auto colorBufferVk = vk::ColorBufferVk::import(*emulationVk, handle, importHandle, importData);
    if (!colorBufferVk) {
        GFXSTREAM_ERROR("Failed to import ColorBufferVk:%u.", handle);
        return nullptr;
    }

    std::unique_ptr<Impl> colorBuffer(new Impl(handle, width, height, format));
    colorBuffer->mColorBufferVk = std::move(colorBufferVk);
    return colorBuffer;
}

/*static*/
std::unique_ptr<ColorBuffer::Impl> ColorBuffer::Impl::onLoad(gl::EmulationGl* emulationGl,
                                                             vk::VkEmulation* emulationVk,
                                                             gfxstream::Stream* stream) {
    const uint32_t magic = stream->getBe32();
    if (magic != kSnapshotMagicNumber) {
        GFXSTREAM_ERROR("Invalid color buffer snapshot magic number: 0x%x", magic);
        return nullptr;
    }
    const auto handle = static_cast<HandleType>(stream->getBe32());
    const auto width = static_cast<uint32_t>(stream->getBe32());
    const auto height = static_cast<uint32_t>(stream->getBe32());
    const auto format = GfxstreamFormatFromUint32(stream->getBe32());
    GFXSTREAM_DEBUG("snapshot load: color buffer %u, (%ux%u %s)", handle, width, height,
                    ToString(format).c_str());

    std::unique_ptr<Impl> colorBuffer =
        Impl::create(emulationGl, emulationVk, width, height, format, handle, stream);

    if (stream->hasErrors()) {
        GFXSTREAM_ERROR("ColorBuffer::Impl::onLoad failed due to stream errors: %s",
                        stream->getErrors().value_or("unknown error").c_str());
        return nullptr;
    }

    return colorBuffer;
}

bool ColorBuffer::Impl::onSave(gfxstream::Stream* stream) {
    GFXSTREAM_DEBUG("snapshot save: color buffer %u, (%ux%u %s)", getHndl(), mWidth, mHeight,
                    ToString(mFormat).c_str());

    stream->putBe32(kSnapshotMagicNumber);
    stream->putBe32(getHndl());
    stream->putBe32(mWidth);
    stream->putBe32(mHeight);
    stream->putBe32(GfxstreamFormatToUint32(mFormat));

    if (mFormat == GfxstreamFormat::UNKNOWN) {
        GFXSTREAM_ERROR("Colorbuffer save failed, unknown format");
        return false;
    }

#if GFXSTREAM_ENABLE_HOST_GLES
    if (mColorBufferGl) {
        if (!mColorBufferGl->onSave(stream)) {
            return false;
        }
    }
#endif
    if (mColorBufferVk) {
        auto behavior = mGlAndVkAreSharingExternalMemory ? vk::SaveImageBehavior::SkipImageContent
                                                         : vk::SaveImageBehavior::SaveImageContent;
        if (!mColorBufferVk->onSave(stream, behavior)) {
            return false;
        }
    }

    return true;
}

void ColorBuffer::Impl::restore() {
#if GFXSTREAM_ENABLE_HOST_GLES
    if (mColorBufferGl) {
        mColorBufferGl->restore();
    }
#endif
}

void ColorBuffer::Impl::readToBytes(int x, int y, int width, int height,
                                    GfxstreamFormat pixelsFormat, void* outPixels,
                                    uint64_t outPixelsSize) {
    touch();

#if GFXSTREAM_ENABLE_HOST_GLES
    if (mColorBufferGl) {
        mColorBufferGl->readPixels(x, y, width, height, pixelsFormat, outPixels, outPixelsSize);
        return;
    }
#endif

    if (mColorBufferVk) {
        mColorBufferVk->readToBytes(x, y, width, height, outPixels, outPixelsSize);
        return;
    }

    GFXSTREAM_FATAL("%s: No ColorBuffer impl", __func__);
}

void ColorBuffer::Impl::readToBytesScaled(
    int pixelsWidth, int pixelsHeight, int pixelsRotation, Rect rect, GfxstreamFormat pixelsFormat,
    void* outPixels, const std::optional<std::array<float, 16>>& colorTransform) {
    touch();

#if GFXSTREAM_ENABLE_HOST_GLES
    if (mColorBufferGl) {
        mColorBufferGl->readPixelsScaled(pixelsWidth, pixelsHeight, pixelsRotation, rect,
                                         pixelsFormat, outPixels, colorTransform);
        return;
    }
#endif

    if (mColorBufferVk) {
        mColorBufferVk->readPixelsScaled(pixelsWidth, pixelsHeight, pixelsRotation, rect,
                                         pixelsFormat, outPixels, colorTransform);
        return;
    }

    GFXSTREAM_FATAL("%s: No ColorBuffer impl", __func__);
}

void ColorBuffer::Impl::readYuvToBytes(int x, int y, int width, int height, void* outPixels,
                                       uint32_t outPixelsSize) {
    touch();

#if GFXSTREAM_ENABLE_HOST_GLES
    if (mColorBufferGl) {
        mColorBufferGl->readPixelsYUVCached(x, y, width, height, outPixels, outPixelsSize);
        return;
    }
#endif

    if (mColorBufferVk) {
        mColorBufferVk->readToBytes(x, y, width, height, outPixels, outPixelsSize);
        return;
    }

    GFXSTREAM_FATAL("%s: No ColorBuffer impl", __func__);
}

bool ColorBuffer::Impl::updateFromBytes(int x, int y, int width, int height,
                                        GfxstreamFormat pixelsFormat, const void* pixels,
                                        void* metadata) {
    touch();

#if GFXSTREAM_ENABLE_HOST_GLES
    if (mColorBufferGl) {
        bool res = mColorBufferGl->subUpdate(x, y, width, height, pixelsFormat, pixels, metadata);
        if (res) {
            flushFromGl();
        }
        return res;
    }
#endif

    if (mColorBufferVk) {
        return mColorBufferVk->updateFromBytes(x, y, width, height, pixels);
    }

    GFXSTREAM_FATAL("%s: No ColorBuffer impl", __func__);
    return false;
}

bool ColorBuffer::Impl::updateGlFromBytes(const void* bytes, std::size_t bytesSize) {
#if GFXSTREAM_ENABLE_HOST_GLES
    if (mColorBufferGl) {
        touch();

        return mColorBufferGl->replaceContents(bytes, bytesSize);
    }
#endif

    return true;
}

bool ColorBuffer::Impl::invalidateForBackend(Backend backend) {
    return backend == Backend::VK ? invalidateForVk() : invalidateForGl();
}

bool ColorBuffer::Impl::flushFromBackend(Backend backend) {
    return backend == Backend::VK ? flushFromVk() : flushFromGl();
}

bool ColorBuffer::Impl::importHandle(void* handle, bool preserveContent) {
#if GFXSTREAM_ENABLE_HOST_GLES
    if (mColorBufferGl) {
        return mColorBufferGl->importEglNativePixmap(handle, preserveContent);
    }
#endif
    return false;
}

bool ColorBuffer::Impl::flushFromGl() {
    if (!(mColorBufferGl && mColorBufferVk)) {
        return true;
    }

    if (mGlAndVkAreSharingExternalMemory) {
        return true;
    }

    // ColorBufferGl is currently considered the "main" backing. If this changes,
    // the "main"  should be updated from the current contents of the GL backing.
    mGlTexDirty = true;
    return true;
}

bool ColorBuffer::Impl::flushFromVk() {
    if (!(mColorBufferGl && mColorBufferVk)) {
        return true;
    }

    if (mGlAndVkAreSharingExternalMemory) {
        return true;
    }
    std::vector<uint8_t> contents;
    if (!mColorBufferVk->readToBytes(&contents)) {
        GFXSTREAM_ERROR("Failed to get VK contents for ColorBuffer:%d", mHandle);
        return false;
    }

    if (contents.empty()) {
        return false;
    }

#if GFXSTREAM_ENABLE_HOST_GLES
    if (!mColorBufferGl->replaceContents(contents.data(), contents.size())) {
        GFXSTREAM_ERROR("Failed to set GL contents for ColorBuffer:%d", mHandle);
        return false;
    }
#endif
    mGlTexDirty = false;
    return true;
}

bool ColorBuffer::Impl::flushFromVkBytes(const void* bytes, size_t bytesSize) {
    if (!(mColorBufferGl && mColorBufferVk)) {
        return true;
    }

    if (mGlAndVkAreSharingExternalMemory) {
        return true;
    }

#if GFXSTREAM_ENABLE_HOST_GLES
    if (mColorBufferGl) {
        if (!mColorBufferGl->replaceContents(bytes, bytesSize)) {
            GFXSTREAM_ERROR("Failed to update ColorBuffer:%d GL backing from VK bytes.", mHandle);
            return false;
        }
    }
#endif
    mGlTexDirty = false;
    return true;
}

bool ColorBuffer::Impl::invalidateForGl() {
    if (!(mColorBufferGl && mColorBufferVk)) {
        return true;
    }

    if (mGlAndVkAreSharingExternalMemory) {
        return true;
    }

    // ColorBufferGl is currently considered the "main" backing. If this changes,
    // the GL backing should be updated from the "main" backing.
    return true;
}

bool ColorBuffer::Impl::invalidateForVk() {
    if (!(mColorBufferGl && mColorBufferVk)) {
        return true;
    }

    if (mGlAndVkAreSharingExternalMemory) {
        return true;
    }

    if (!mGlTexDirty) {
        return true;
    }

#if GFXSTREAM_ENABLE_HOST_GLES
    std::vector<uint8_t> contents;
    if (!mColorBufferGl->readContents(&contents)) {
        GFXSTREAM_ERROR("Failed to get GL contents size for ColorBuffer:%d", mHandle);
        return false;
    }

    if (!mColorBufferVk->updateFromBytes(contents)) {
        GFXSTREAM_ERROR("Failed to set VK contents for ColorBuffer:%d", mHandle);
        return false;
    }
#endif
    mGlTexDirty = false;
    return true;
}

std::optional<BlobDescriptorInfo> ColorBuffer::Impl::exportBlob() {
    if (!mColorBufferVk) {
#if defined(__ANDROID__) && GFXSTREAM_ENABLE_HOST_GLES
        if (mOwnedAhb) {
            return BlobDescriptorInfo{
                .descriptorInfo =
                    {
                        .descriptor = reinterpret_cast<ExternalHandleType>(mOwnedAhb),
                        .streamHandleType = STREAM_HANDLE_TYPE_PLATFORM_AHB,
                    },
                .caching = 0,
                .vulkanInfoOpt = std::nullopt,
            };
        }
#endif
        return std::nullopt;
    }

    return mColorBufferVk->exportBlob();
}

////////////////////////////////////////////////////////////////////////////////////////////////

/*static*/
std::shared_ptr<ColorBuffer> ColorBuffer::create(gl::EmulationGl* emulationGl,
                                                 vk::VkEmulation* emulationVk, uint32_t width,
                                                 uint32_t height, GfxstreamFormat format,
                                                 HandleType handle, gfxstream::Stream* stream,
                                                 bool linear, bool allowGlOnlyRgbaAhb) {
    std::shared_ptr<ColorBuffer> colorbuffer(new ColorBuffer());

    colorbuffer->mImpl = ColorBuffer::Impl::create(emulationGl, emulationVk, width, height, format,
                                                   handle, stream, linear, allowGlOnlyRgbaAhb);
    if (!colorbuffer->mImpl) {
        return nullptr;
    }
    if (stream && stream->hasErrors()) {
        GFXSTREAM_ERROR("ColorBuffer::create failed due to stream errors: %s",
                        stream->getErrors().value_or("unknown error").c_str());
        return nullptr;
    }

    return colorbuffer;
}

/*static*/
std::shared_ptr<ColorBuffer> ColorBuffer::import(
    gl::EmulationGl* emulationGl, vk::VkEmulation* emulationVk, HandleType handle,
    const struct stream_renderer_handle* importHandle,
    const struct stream_renderer_import_data* importData, int acquireFenceFd) {
    std::shared_ptr<ColorBuffer> colorbuffer(new ColorBuffer());

    colorbuffer->mImpl = ColorBuffer::Impl::import(emulationGl, emulationVk, handle, importHandle,
                                                   importData, acquireFenceFd);
    if (!colorbuffer->mImpl) {
        return nullptr;
    }

    return colorbuffer;
}

/*static*/
std::shared_ptr<ColorBuffer> ColorBuffer::onLoad(gl::EmulationGl* emulationGl,
                                                 vk::VkEmulation* emulationVk,
                                                 gfxstream::Stream* stream) {
    std::shared_ptr<ColorBuffer> colorbuffer(new ColorBuffer());

    colorbuffer->mImpl = ColorBuffer::Impl::onLoad(emulationGl, emulationVk, stream);
    if (!colorbuffer->mImpl) {
        return nullptr;
    }
    if (stream && stream->hasErrors()) {
        GFXSTREAM_ERROR("ColorBuffer::onLoad failed due to stream errors: %s",
                        stream->getErrors().value_or("unknown error").c_str());
        return nullptr;
    }
    colorbuffer->mNeedRestore = true;

    return colorbuffer;
}

ColorBuffer::~ColorBuffer() = default;

bool ColorBuffer::onSave(gfxstream::Stream* stream) {
    return mImpl->onSave(stream);
}

void ColorBuffer::restore() { mImpl->touch(); }

void ColorBuffer::touch() { mImpl->touch(); }

HandleType ColorBuffer::getHndl() const { return mImpl->getHndl(); }

gl::ColorBufferGl* ColorBuffer::getColorBufferGl() { return mImpl->getColorBufferGl(); }

vk::ColorBufferVk* ColorBuffer::getColorBufferVk() { return mImpl->getColorBufferVk(); }

uint32_t ColorBuffer::getWidth() const { return mImpl->getWidth(); }

uint32_t ColorBuffer::getHeight() const { return mImpl->getHeight(); }

GfxstreamFormat ColorBuffer::getFormat() const { return mImpl->getFormat(); }

void ColorBuffer::readToBytes(int x, int y, int width, int height, GfxstreamFormat pixelsFormat,
                              void* outPixels, uint64_t outPixelsSize) {
    mImpl->readToBytes(x, y, width, height, pixelsFormat, outPixels, outPixelsSize);
}

void ColorBuffer::readToBytesScaled(int pixelsWidth, int pixelsHeight, int pixelsRotation,
                                    const Rect& rect, GfxstreamFormat pixelsFormat, void* outPixels,
                                    const std::optional<std::array<float, 16>>& colorTransform) {
    mImpl->readToBytesScaled(pixelsWidth, pixelsHeight, pixelsRotation, rect, pixelsFormat,
                             outPixels, colorTransform);
}

void ColorBuffer::readYuvToBytes(int x, int y, int width, int height, void* outPixels,
                                 uint32_t outPixelsSize) {
    mImpl->readYuvToBytes(x, y, width, height, outPixels, outPixelsSize);
}

bool ColorBuffer::updateFromBytes(int x, int y, int width, int height, GfxstreamFormat pixelsFormat,
                                  const void* pixels, void* metadata) {
    return mImpl->updateFromBytes(x, y, width, height, pixelsFormat, pixels, metadata);
}

bool ColorBuffer::updateGlFromBytes(const void* bytes, std::size_t bytesSize) {
    return mImpl->updateGlFromBytes(bytes, bytesSize);
}

bool ColorBuffer::invalidateForBackend(Backend backend) {
    return mImpl->invalidateForBackend(backend);
}

bool ColorBuffer::flushFromBackend(Backend backend) {
    return mImpl->flushFromBackend(backend);
}

bool ColorBuffer::importHandle(void* handle, bool preserveContent) {
    return mImpl->importHandle(handle, preserveContent);
}

bool ColorBuffer::flushFromGl() { return mImpl->flushFromGl(); }

bool ColorBuffer::flushFromVk() { return mImpl->flushFromVk(); }

bool ColorBuffer::flushFromVkBytes(const void* bytes, size_t bytesSize) {
    return mImpl->flushFromVkBytes(bytes, bytesSize);
}

std::optional<BlobDescriptorInfo> ColorBuffer::exportBlob() { return mImpl->exportBlob(); }

}  // namespace host
}  // namespace gfxstream
