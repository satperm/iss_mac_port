// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/debug.h"
#include "common/elf_info.h"
#include "common/io_file.h"
#include "common/path_util.h"
#include "common/singleton.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "sdl_window.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderdoc.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "tlg_overlay.h"
#include "tlg_settings.h"
#include "tlg_graphics.h"
#include "video_core/renderer_vulkan/vk_temporal_upscaler.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "video_core/renderer_vulkan/vk_frame_capture.h"
#include "video_core/renderer_vulkan/vk_warmup_inbox.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/texture_cache/image.h"

#include <sys/wait.h>
#include <fcntl.h>
#include <spawn.h>
#include <thread>
#include <cstdlib>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <csetjmp>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <span>
#include <sstream>
#include <system_error>
#include <vector>
#include <vk_mem_alloc.h>
#ifdef MemoryBarrier
#undef MemoryBarrier // tlg: winnt.h macro (through fmt), clashes with vk::MemoryBarrier
#endif

extern char** environ;

namespace Vulkan {

// tlg: frame stats the presentation threads accumulate and driver.cpp prints (it declares
// these): the frame-limit wait in PrepareFrame (the GPU falling behind), and the wait for a
// free presentation frame in GetRenderFrame (the swapchain holding frames).
std::atomic<u64> g_tlg_frames_ahead_wait_ns{0};
std::atomic<u64> g_tlg_free_frame_wait_ns{0};
/// tlg: the wait for the queue lock before presenting (other threads' submissions).
std::atomic<u64> g_tlg_present_lock_wait_ns{0};

// tlg: TLG_SHOT_DIR=<dir>: every TLG_SHOT_SECONDS (default 5) the presented game frame is
// written as <dir>/shot-NNNN.ppm, so unattended runs can be looked at (scripts/macos/diag_run.sh;
// screen capture needs a permission a terminal session does not have). Present thread only.
// Cmd+8, F8 or the controller's PS button (tlggpu_screenshot): one shot for the player, as a PNG in
// ~/Desktop/ISS Screenshots.
namespace {
std::atomic<bool> frame_shot_requested{false};

struct FrameShots {
    std::string dir;
    bool manual = false;
    std::chrono::milliseconds interval{5000};
    std::chrono::steady_clock::time_point next{};
    u32 count = 0;
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    void* mapped = nullptr;
    u64 size = 0;
    u32 width = 0, height = 0;
    bool bgra = false;
    bool pending = false;

    FrameShots() {
        if (const char* env = std::getenv("TLG_SHOT_DIR"); env && *env) {
            dir = env;
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
        }
        if (const char* env = std::getenv("TLG_SHOT_SECONDS"); env && *env) {
            // Fractions allowed (0.1 = ten shots a second).
            interval = std::chrono::milliseconds{std::max(50L, std::lround(std::strtod(env, nullptr) * 1000))};
        }
    }

    /// Records the copy of `image` (in TransferSrcOptimal) when a shot is due.
    void Record(const Instance& instance, vk::CommandBuffer cmdbuf, vk::Image image, u32 w, u32 h,
                vk::Format format) {
        const auto now = std::chrono::steady_clock::now();
        manual = frame_shot_requested.exchange(false);
        if (!manual && (dir.empty() || now < next)) {
            return;
        }
        if (!manual) {
            next = now + interval;
        }
        const u64 needed = u64(w) * h * 4;
        if (needed > size) {
            if (buffer) {
                vmaDestroyBuffer(instance.GetAllocator(), buffer, allocation);
            }
            const VkBufferCreateInfo buffer_ci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                               .size = needed,
                                               .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
            const VmaAllocationCreateInfo alloc_ci{
                .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT |
                         VMA_ALLOCATION_CREATE_MAPPED_BIT,
                .usage = VMA_MEMORY_USAGE_AUTO};
            VmaAllocationInfo info{};
            if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &buffer,
                                &allocation, &info) != VK_SUCCESS) {
                buffer = VK_NULL_HANDLE;
                size = 0;
                if (!manual) {
                    dir.clear();
                }
                return;
            }
            mapped = info.pMappedData;
            size = needed;
        }
        const vk::BufferImageCopy region{
            .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
            .imageExtent = {w, h, 1},
        };
        cmdbuf.copyImageToBuffer(image, vk::ImageLayout::eTransferSrcOptimal, vk::Buffer{buffer},
                                 region);
        const vk::MemoryBarrier to_host{.srcAccessMask = vk::AccessFlagBits::eTransferWrite,
                                        .dstAccessMask = vk::AccessFlagBits::eHostRead};
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
                               vk::PipelineStageFlagBits::eHost, {}, to_host, {}, {});
        width = w;
        height = h;
        const auto name = vk::to_string(format);
        bgra = name.starts_with("B8G8R8A8");
        pending = true;
    }

    void WritePixels(std::ostream& out) {
        out << "P6\n" << width << ' ' << height << "\n255\n";
        const auto* px = static_cast<const u8*>(mapped);
        std::vector<u8> row(u64(width) * 3);
        for (u32 y = 0; y < height; ++y) {
            for (u32 x = 0; x < width; ++x) {
                const u8* p = px + (u64(y) * width + x) * 4;
                row[x * 3 + 0] = bgra ? p[2] : p[0];
                row[x * 3 + 1] = p[1];
                row[x * 3 + 2] = bgra ? p[0] : p[2];
            }
            out.write(reinterpret_cast<const char*>(row.data()), std::streamsize(row.size()));
        }
    }

    void WritePlayerShot() {
        const char* home = std::getenv("HOME");
        const std::filesystem::path folder =
            std::filesystem::path{home ? home : "/tmp"} / "Desktop" / "ISS Screenshots";
        std::error_code ec;
        std::filesystem::create_directories(folder, ec);
        char name[64];
        const std::time_t t = std::time(nullptr);
        std::tm local{};
        localtime_r(&t, &local);
        std::strftime(name, sizeof(name), "ISS %Y-%m-%d %H-%M-%S", &local);
        const auto ppm = folder / (std::string{name} + ".ppm");
        const auto png = folder / (std::string{name} + ".png");
        {
            std::ofstream out(ppm, std::ios::binary);
            WritePixels(out);
            if (!out) {
                TlgOverlay::Notice("Screenshot failed", 3.0f);
                return;
            }
        }
        std::printf("Screenshot: %s\n", png.c_str());
        TlgOverlay::Notice("Screenshot saved: Desktop/ISS Screenshots", 2.0f);
        // Converted off the present thread; the .ppm stays if sips fails.
        std::thread([ppm, png] {
            pid_t pid = 0;
            const char* argv[] = {"/usr/bin/sips", "-s", "format", "png", ppm.c_str(), "--out", png.c_str(), nullptr};
            int status = 1;
            posix_spawn_file_actions_t actions;
            posix_spawn_file_actions_init(&actions);
            posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
            if (posix_spawn(&pid, argv[0], &actions, nullptr, const_cast<char* const*>(argv), environ) == 0) {
                waitpid(pid, &status, 0);
            }
            posix_spawn_file_actions_destroy(&actions);
            if (status == 0) {
                std::error_code remove_ec;
                std::filesystem::remove(ppm, remove_ec);
            }
        }).detach();
    }

    /// After the submission: waits for it and writes the shot.
    void Write(const Instance& instance, vk::Fence done) {
        if (!pending) {
            return;
        }
        pending = false;
        if (instance.GetDevice().waitForFences(done, true, 2'000'000'000) != vk::Result::eSuccess) {
            return;
        }
        vmaInvalidateAllocation(instance.GetAllocator(), allocation, 0, VK_WHOLE_SIZE);
        if (manual) {
            WritePlayerShot();
            return;
        }
        char path[64];
        std::printf("GPU shot %u at %lld ms\n", count,
                    (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count());
        std::snprintf(path, sizeof(path), "/shot-%04u.ppm", count++);
        std::ofstream out(dir + path, std::ios::binary);
        WritePixels(out);
        const auto* px = static_cast<const u8*>(mapped);
        // tlg: TLG_CAPTURE_BROKEN=1: a shot whose top third is washed out (mean > 185, as
        // scripts/macos/broken_frames.py) after shot 40 requests one frame capture: the broken
        // views last ~0.5 s, so the next frame is broken too.
        static const bool capture_broken = std::getenv("TLG_CAPTURE_BROKEN") != nullptr;
        static bool captured = false;
        if (capture_broken && !captured && count > 40) {
            u64 sum = 0, n = 0;
            for (u32 y = 0; y < height / 3; y += 4) {
                for (u32 x = 0; x < width; x += 4) {
                    const u8* p = px + (u64(y) * width + x) * 4;
                    sum += (u32(p[0]) + p[1] + p[2]) / 3;
                    ++n;
                }
            }
            const double mean = n ? double(sum) / n : 0.0;
            if (mean > 185.0) {
                std::printf("GPU: shot %u looks broken (top third %.0f): capturing the next frame\n",
                            count - 1, mean);
                FrameCapture::Request();
                captured = true;
            }
        }
    }
};

// tlg: TLG_LUMA_FILE=<path>: every presented game frame, a 64x36 grey thumbnail (box average) appended to <path>
// as {u32 frame, 2304 bytes}, read back without stalling the present (four buffers, fences polled; a frame
// whose fence is not done three frames later is waited for up to 30 ms or dropped). For unattended
// one-frame flicker detection (screenshots are at most 20 a second).
struct LumaTap {
    static constexpr u32 kSlots = 4, kW = 64, kH = 36;
    FILE* file = nullptr;
    VkBuffer buffer[kSlots]{};
    VmaAllocation allocation[kSlots]{};
    void* mapped[kSlots]{};
    u64 size = 0;
    u32 width = 0, height = 0, frame = 0, recorded_slot = 0;
    bool bgra = false, pending = false;
    struct Entry { vk::Fence fence; u32 slot, frame, w, h; };
    std::vector<Entry> queue;
    LumaTap() {
        if (const char* env = std::getenv("TLG_LUMA_FILE"); env && *env) {
            file = std::fopen(env, "wb");
        }
    }
    void Record(const Instance& instance, vk::CommandBuffer cmdbuf, vk::Image image, u32 w, u32 h, vk::Format format) {
        if (!file) return;
        const u64 needed = u64(w) * h * 4;
        if (needed > size) {
            for (u32 i = 0; i < kSlots; ++i) {
                if (buffer[i]) vmaDestroyBuffer(instance.GetAllocator(), buffer[i], allocation[i]);
                const VkBufferCreateInfo buffer_ci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = needed,
                                                   .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
                const VmaAllocationCreateInfo alloc_ci{.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT |
                                                                VMA_ALLOCATION_CREATE_MAPPED_BIT,
                                                       .usage = VMA_MEMORY_USAGE_AUTO};
                VmaAllocationInfo info{};
                if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &buffer[i], &allocation[i], &info) != VK_SUCCESS) {
                    std::fclose(file); file = nullptr; return;
                }
                mapped[i] = info.pMappedData;
            }
            size = needed;
            queue.clear();
        }
        recorded_slot = frame % kSlots;
        const vk::BufferImageCopy region{.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                                         .imageExtent = {w, h, 1}};
        cmdbuf.copyImageToBuffer(image, vk::ImageLayout::eTransferSrcOptimal, vk::Buffer{buffer[recorded_slot]}, region);
        const vk::MemoryBarrier to_host{.srcAccessMask = vk::AccessFlagBits::eTransferWrite,
                                        .dstAccessMask = vk::AccessFlagBits::eHostRead};
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eHost, {}, to_host, {}, {});
        width = w; height = h;
        bgra = vk::to_string(format).starts_with("B8G8R8A8");
        pending = true;
    }
    void Emit(const Instance& instance, const Entry& e) {
        vmaInvalidateAllocation(instance.GetAllocator(), allocation[e.slot], 0, VK_WHOLE_SIZE);
        const auto* px = static_cast<const u8*>(mapped[e.slot]);
        u8 out[kW * kH];
        for (u32 cy = 0; cy < kH; ++cy) {
            for (u32 cx = 0; cx < kW; ++cx) {
                const u32 x0 = cx * e.w / kW, x1 = (cx + 1) * e.w / kW, y0 = cy * e.h / kH, y1 = (cy + 1) * e.h / kH;
                u64 sum = 0, n = 0;
                for (u32 y = y0; y < y1; y += 2) {
                    for (u32 x = x0; x < x1; x += 2) {
                        const u8* p = px + (u64(y) * e.w + x) * 4;
                        sum += (u32(p[0]) * 2 + u32(p[1]) * 5 + u32(p[2])) / 8;  // ~luma, channel order irrelevant enough
                        ++n;
                    }
                }
                out[cy * kW + cx] = u8(n ? sum / n : 0);
            }
        }
        std::fwrite(&e.frame, 4, 1, file);
        std::fwrite(out, 1, sizeof(out), file);
    }
    void Write(const Instance& instance, vk::Fence done) {
        if (!file) return;
        if (pending) {
            pending = false;
            queue.push_back({done, recorded_slot, frame, width, height});
            ++frame;
        }
        const auto device = instance.GetDevice();
        while (!queue.empty()) {
            const Entry e = queue.front();
            vk::Result r = device.getFenceStatus(e.fence);
            if (r != vk::Result::eSuccess && queue.size() >= kSlots - 1) {
                r = device.waitForFences(e.fence, true, 30'000'000);
            }
            if (r == vk::Result::eSuccess) {
                Emit(instance, e);
            } else if (queue.size() < kSlots - 1) {
                break;
            }
            queue.erase(queue.begin());
        }
        if ((frame & 255) == 0) std::fflush(file);
    }
};
LumaTap& Luma() {
    static LumaTap tap;
    return tap;
}
FrameShots& Shots() {
    static FrameShots shots;
    return shots;
}
} // namespace

void RequestFrameShot() {
    frame_shot_requested = true;
}

/// tlg: takes the graphics queue lock for a present and counts the wait (TLG_FRAME_STATS).
static std::unique_lock<std::mutex> LockQueueForPresent() {
    const auto wait_start = std::chrono::steady_clock::now();
    std::unique_lock<std::mutex> lock{Scheduler::submit_mutex};
    g_tlg_present_lock_wait_ns.fetch_add(
        static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::steady_clock::now() - wait_start)
                             .count()),
        std::memory_order_relaxed);
    return lock;
}

/// tlg: TLG_PRESENT_SKIP_CLEAR=0 clears the whole swapchain image before the blit again, and
/// filters the blit linearly, as before. Default on: the clear only runs when the blit leaves
/// part of the swapchain image untouched (letterbox bars).
static bool SkipPresentClear() {
    static const bool skip = [] {
        const char* env = std::getenv("TLG_PRESENT_SKIP_CLEAR");
        const bool on = !(env && env[0] == '0');
        if (!on) {
            std::printf("GPU: present clears the whole swapchain image (TLG_PRESENT_SKIP_CLEAR=0)\n");
        }
        return on;
    }();
    return skip;
}

bool CanBlitToSwapchain(const vk::PhysicalDevice physical_device, vk::Format format) {
    const vk::FormatProperties props{physical_device.getFormatProperties(format)};
    return static_cast<bool>(props.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitDst);
}

[[nodiscard]] vk::ImageSubresourceLayers MakeImageSubresourceLayers() {
    return vk::ImageSubresourceLayers{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .mipLevel = 0,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
}

[[nodiscard]] vk::ImageBlit MakeImageBlit(s32 frame_width, s32 frame_height, s32 dst_width,
                                          s32 dst_height, s32 offset_x, s32 offset_y) {
    return vk::ImageBlit{
        .srcSubresource = MakeImageSubresourceLayers(),
        .srcOffsets =
            std::array{
                vk::Offset3D{
                    .x = 0,
                    .y = 0,
                    .z = 0,
                },
                vk::Offset3D{
                    .x = frame_width,
                    .y = frame_height,
                    .z = 1,
                },
            },
        .dstSubresource = MakeImageSubresourceLayers(),
        .dstOffsets =
            std::array{
                vk::Offset3D{
                    .x = offset_x,
                    .y = offset_y,
                    .z = 0,
                },
                vk::Offset3D{
                    .x = offset_x + dst_width,
                    .y = offset_y + dst_height,
                    .z = 1,
                },
            },
    };
}

[[nodiscard]] vk::ImageBlit MakeImageBlitStretch(s32 frame_width, s32 frame_height,
                                                 s32 swapchain_width, s32 swapchain_height) {
    return MakeImageBlit(frame_width, frame_height, swapchain_width, swapchain_height, 0, 0);
}

static vk::Rect2D FitImage(s32 frame_width, s32 frame_height, s32 swapchain_width,
                           s32 swapchain_height) {
    float frame_aspect = static_cast<float>(frame_width) / frame_height;
    float swapchain_aspect = static_cast<float>(swapchain_width) / swapchain_height;

    u32 dst_width = swapchain_width;
    u32 dst_height = swapchain_height;

    if (frame_aspect > swapchain_aspect) {
        dst_height = static_cast<s32>(swapchain_width / frame_aspect);
    } else {
        dst_width = static_cast<s32>(swapchain_height * frame_aspect);
    }

    const s32 offset_x = (swapchain_width - dst_width) / 2;
    const s32 offset_y = (swapchain_height - dst_height) / 2;

    return vk::Rect2D{{offset_x, offset_y}, {dst_width, dst_height}};
}

// tlg: screenshot capture and ImGui overlays removed; the port presents directly.

// tlg: TLG_START_TRACE=1: wall-clock marks of the renderer's start-up (with the epoch, to compare
// against the launch time).
void StartMark(const char* what) {
    static const bool on = std::getenv("TLG_START_TRACE") != nullptr;
    if (on) {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch()).count();
        std::printf("Start trace: %lld %s\n", (long long)ms, what);
    }
}

Presenter::Presenter(Frontend::WindowSDL& window_, AmdGpu::Liverpool* liverpool_)
    : window{window_}, liverpool{liverpool_},
      instance{window, EmulatorSettings.GetGpuId(), EmulatorSettings.IsVkValidationEnabled(),
               EmulatorSettings.IsVkCrashDiagnosticEnabled()},
      draw_scheduler{instance, true}, present_scheduler{instance}, flip_scheduler{instance},
      swapchain{instance, window}, runtime{instance, draw_scheduler},
      rasterizer{std::make_unique<Rasterizer>(instance, draw_scheduler, runtime, liverpool)},
      texture_cache{rasterizer->GetTextureCache()} {
    const u32 num_images = swapchain.GetImageCount();
    const vk::Device device = instance.GetDevice();

    // Create presentation frames.
    present_frames.resize(num_images);
    for (u32 i = 0; i < num_images; i++) {
        Frame& frame = present_frames[i];
        frame.id = i;
        auto fence = Check<"create present done fence">(
            device.createFence({.flags = vk::FenceCreateFlagBits::eSignaled}));
        frame.present_done = fence;
        free_queue.push(&frame);
    }

    fsr_pass.Create(device, instance.GetAllocator(), num_images);
    pp_pass.Create(device, swapchain.GetSurfaceFormat().format);
    StartMark("presenter members built (instance, device, rasterizer)");
    TlgOverlay::Init(instance, swapchain.GetSurfaceFormat().format, num_images);
    StartMark("overlay ready");

    // tlg: first-run shader compilation (vk_precompile.h): the job file the launcher wrote from
    // the game files compiles once per cache, behind the loading screen, before the game starts.
    {
        auto last = std::chrono::steady_clock::now();
        const bool compiled = rasterizer->GetPipelineCache().PrecompileFirstStart(
            [&](u32 total) {
                TlgOverlay::SetLoadingCompile(true);
                TlgOverlay::SetLoading(true, 0, total);
                PresentLoadingFrame();
            },
            [&](u32 done, u32 total) {
                const auto now = std::chrono::steady_clock::now();
                if (now - last < std::chrono::milliseconds(250) && done != total) {
                    return;
                }
                last = now;
                TlgOverlay::SetLoading(true, done, total);
                PresentLoadingFrame();
            });
        if (compiled) {
            TlgOverlay::SetLoadingCompile(false);
            TlgOverlay::SetLoading(false, 0, 0);
        }
    }

    const bool binary_cache = EmulatorSettingsImpl::Flag("TLG_PIPELINE_BINARIES", false) &&
                              EmulatorSettings.IsPipelineCacheEnabled();
    const bool capture_only = EmulatorSettingsImpl::Flag("TLG_PIPELINE_BINARY_ISOLATED", false) &&
                              EmulatorSettingsImpl::Flag("TLG_PIPELINE_CAPTURE_ONLY", false);
    StartMark("precompile check done");
    if (UseOnDemandPipelines(binary_cache, instance.GetPipelineBinaryGlobalKey().keySize != 0,
                            capture_only)) {
        rasterizer->GetPipelineCache().StartOnDemand();
        return;
    }

    // tlg: by default the cached pipelines load while the game runs (a corner note shows the
    // progress). Otherwise rebuilding them takes up to minutes before the first game frame:
    // show what is happening instead of a black window.
    // tlg: TLG_ON_DEMAND=1: no warm-up at all, each shader loads from the cache when first drawn
    // (the warm-up's shader stages cost about 1 GB on a precompiled cache).
    if (const char* on_demand = std::getenv("TLG_ON_DEMAND"); on_demand && *on_demand == '1') {
        rasterizer->GetPipelineCache().StartOnDemand();
        return;
    }
    const char* background_warmup = std::getenv("TLG_BACKGROUND_WARMUP");
    if ((!background_warmup || *background_warmup != '0') &&
        rasterizer->GetPipelineCache().StartBackgroundWarmUp()) {
        return;
    }
    TlgOverlay::SetLoading(true, 0, 0);
    PresentLoadingFrame();
    auto last = std::chrono::steady_clock::now();
    rasterizer->GetPipelineCache().WarmUp([&](u32 done, u32 total) {
        const auto now = std::chrono::steady_clock::now();
        if (now - last < std::chrono::milliseconds(250)) {
            return;
        }
        last = now;
        TlgOverlay::SetLoading(true, done, total);
        PresentLoadingFrame();
    });
    TlgOverlay::SetLoading(false, 0, 0);

}

Presenter::~Presenter() {

    draw_scheduler.Finish();
    present_scheduler.Finish();
    flip_scheduler.Finish();
    Check(draw_scheduler.CommandBuffer().reset());
    Check(present_scheduler.CommandBuffer().reset());
    Check(flip_scheduler.CommandBuffer().reset());

    const vk::Device device = instance.GetDevice();
    for (auto& frame : present_frames) {
        vmaDestroyImage(instance.GetAllocator(), frame.image, frame.allocation);
        device.destroyImageView(frame.image_view);
        device.destroyFence(frame.present_done);
    }
}

bool Presenter::IsVideoOutSurface(const AmdGpu::ColorBuffer& color_buffer) const {
    return std::ranges::find(vo_buffers_addr, color_buffer.Address()) != vo_buffers_addr.cend();
}

void Presenter::RecreateFrame(Frame* frame, u32 width, u32 height) {
    const vk::Device device = instance.GetDevice();
    if (frame->image_view) {
        device.destroyImageView(frame->image_view);
    }
    if (frame->image) {
        vmaDestroyImage(instance.GetAllocator(), frame->image, frame->allocation);
    }

    const vk::Format format = swapchain.GetSurfaceFormat().format;
    const vk::ImageCreateInfo image_info = {
        .flags = vk::ImageCreateFlagBits::eMutableFormat,
        .imageType = vk::ImageType::e2D,
        .format = format,
        .extent = {width, height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferDst |
                 vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eSampled,
    };

    const VmaAllocationCreateInfo alloc_info = {
        .flags = VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
        .requiredFlags = 0,
        .preferredFlags = 0,
        .pool = VK_NULL_HANDLE,
        .pUserData = nullptr,
    };

    VkImage unsafe_image{};
    VkImageCreateInfo unsafe_image_info = static_cast<VkImageCreateInfo>(image_info);

    VkResult result = vmaCreateImage(instance.GetAllocator(), &unsafe_image_info, &alloc_info,
                                     &unsafe_image, &frame->allocation, nullptr);
    if (result != VK_SUCCESS) [[unlikely]] {
        LOG_CRITICAL(Render_Vulkan, "Failed allocating texture with error {}",
                     vk::to_string(vk::Result{result}));
        UNREACHABLE();
    }
    frame->image = vk::Image{unsafe_image};
    SetObjectName(device, frame->image, "Frame image #{}", frame->id);

    const vk::ImageViewCreateInfo view_info = {
        .image = frame->image,
        .viewType = vk::ImageViewType::e2D,
        .format = format,
        .subresourceRange{
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = 1,
        },
    };
    auto view = Check<"create frame image view">(device.createImageView(view_info));
    frame->image_view = view;
    frame->width = width;
    frame->height = height;

    frame->is_hdr = swapchain.GetHDR();
}

Frame* Presenter::PrepareLastFrame() {
    if (last_submit_frame == nullptr) {
        return nullptr;
    }

    Frame* frame = last_submit_frame;

    while (true) {
        vk::Result result = instance.GetDevice().waitForFences(frame->present_done, false,
                                                               std::numeric_limits<u64>::max());
        if (result == vk::Result::eSuccess) {
            break;
        }
        if (result == vk::Result::eTimeout) {
            continue;
        }
        ASSERT_MSG(result != vk::Result::eErrorDeviceLost,
                   "Device lost during waiting for a frame");
    }

    auto& scheduler = flip_scheduler;
    scheduler.EndRendering();
    const auto cmdbuf = scheduler.CommandBuffer();

    const auto frame_subresources = vk::ImageSubresourceRange{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = VK_REMAINING_ARRAY_LAYERS,
    };

    const auto pre_barrier =
        vk::ImageMemoryBarrier2{.srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
                                .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
                                .oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                                .newLayout = vk::ImageLayout::eGeneral,
                                .image = frame->image,
                                .subresourceRange{frame_subresources}};

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    // Flush frame creation commands.
    frame->ready_semaphore = scheduler.GetWorkSemaphore()->Handle();
    frame->ready_tick = scheduler.CurrentTick();
    SubmitInfo info{};
    scheduler.Flush(info);
    return frame;
}

static vk::Format GetFrameViewFormat(const Libraries::VideoOut::PixelFormat format) {
    switch (format) {
    case Libraries::VideoOut::PixelFormat::A8B8G8R8Srgb:
        return vk::Format::eR8G8B8A8Srgb;
    case Libraries::VideoOut::PixelFormat::A8R8G8B8Srgb:
        return vk::Format::eB8G8R8A8Srgb;
    case Libraries::VideoOut::PixelFormat::A2R10G10B10:
    case Libraries::VideoOut::PixelFormat::A2R10G10B10Srgb:
    case Libraries::VideoOut::PixelFormat::A2R10G10B10Bt2020Pq:
        return vk::Format::eA2R10G10B10UnormPack32;
    default:
        break;
    }
    UNREACHABLE_MSG("Unknown format={}", static_cast<u32>(format));
    return {};
}

// tlg: raw copy of an image for TLG_FRAME_DUMP_TRIGGER, written once the GPU is done.
static void DumpRaw(const Instance& instance, Scheduler& scheduler, vk::CommandBuffer cmdbuf,
                    vk::Image image, vk::ImageLayout layout, u32 w, u32 h, const char* name,
                    int index) {
    const VkBufferCreateInfo buffer_ci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = VkDeviceSize(w) * h * 4,
                                       .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    const VmaAllocationCreateInfo alloc_ci{
        .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST};
    VkBuffer buffer{};
    VmaAllocation allocation{};
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &buffer, &allocation,
                        &info) != VK_SUCCESS) {
        return;
    }
    cmdbuf.copyImageToBuffer(image, layout, buffer,
                             vk::BufferImageCopy{.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                                                 .imageExtent = {w, h, 1}});
    const char* dir = std::getenv("TLG_DUMP_DIR");
    char path[512];
    std::snprintf(path, sizeof(path), "%s/%s_%03d_%ux%u.raw", dir && *dir ? dir : "out/dump", name,
                  index, w, h);
    scheduler.DeferPriorityOperation([allocator = instance.GetAllocator(), buffer, allocation, info,
                                      size = buffer_ci.size, file = std::string{path}] {
        vmaInvalidateAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
        if (FILE* f = std::fopen(file.c_str(), "wb")) {
            std::fwrite(info.pMappedData, 1, size, f);
            std::fclose(f);
        }
        vmaDestroyBuffer(allocator, buffer, allocation);
    });
}

Frame* Presenter::PrepareFrame(const Libraries::VideoOut::BufferAttributeGroup& attribute,
                               VAddr cpu_address) {
    // tlg: TLG_FRAME_DUMP_TRIGGER=<file>: when the file exists it is removed and this frame's
    // guest display buffer and presented image are written to TLG_DUMP_DIR (default out/dump)
    // as raw 32-bit pixels (menus and movies included; the upscaler dumps scene frames only).
    // TLG_FRAME_DUMP_COUNT=N: one trigger dumps N consecutive frames (flicker hunting).
    static const char* frame_dump_trigger = std::getenv("TLG_FRAME_DUMP_TRIGGER");
    static const int frame_dump_count = [] {
        const char* env = std::getenv("TLG_FRAME_DUMP_COUNT");
        const int n = env ? std::atoi(env) : 1;
        return n < 1 ? 1 : n > 600 ? 600 : n;
    }();
    static int frame_dump_index = 0;
    static int frame_dump_left = 0;
    if (frame_dump_trigger && frame_dump_left == 0 && std::remove(frame_dump_trigger) == 0) {
        frame_dump_left = frame_dump_count;
    }
    const bool frame_dump = frame_dump_left > 0;
    if (frame_dump) {
        --frame_dump_left;
    }
    // tlg: scaled upscaler presets: the output-size display buffer drawn by the port.
    TemporalUpscaler::Display display{};
    const bool upscaled = rasterizer->GetUpscaler().DisplayOverride(cpu_address, display);
    VideoCore::ImageId image_id{};
    if (!upscaled) {
        auto desc = VideoCore::TextureCache::ImageDesc{attribute, cpu_address};
        image_id = texture_cache.FindImage(desc);
        texture_cache.UpdateImage(image_id);
    }

    Frame* frame = GetRenderFrame();

    const auto frame_subresources = vk::ImageSubresourceRange{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = VK_REMAINING_ARRAY_LAYERS,
    };

    const auto pre_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .image = frame->image,
        .subresourceRange{frame_subresources},
    };

    draw_scheduler.EndRendering();
    // tlg: TLG_PRESENT_DEFERRED (default on; 0: off): the frame's barriers and the FSR / post-process passes go through
    // the recording thread like every other command, instead of this thread taking the command buffer
    // directly, which drained the recording thread at every flip (the draw recording thread waited
    // ~8% of its time) and made the flip's submission synchronous. Present() then waits until the
    // frame's submission is queued (WaitSubmittedTick). Frame dumps keep the direct path.
    static const bool present_deferred = [] {
        const char* env = std::getenv("TLG_PRESENT_DEFERRED");
        return !(env && *env == '0');
    }();
    const bool defer = present_deferred && !frame_dump && draw_scheduler.IsRecordingDeferred();
    vk::CommandBuffer cmdbuf{};
    if (defer) {
        draw_scheduler.Record([pre_barrier](vk::CommandBuffer cb) {
            cb.pipelineBarrier2(vk::DependencyInfo{
                .imageMemoryBarrierCount = 1,
                .pImageMemoryBarriers = &pre_barrier,
            });
        });
    } else {
        cmdbuf = draw_scheduler.CommandBuffer();
        cmdbuf.pipelineBarrier2(vk::DependencyInfo{
            .imageMemoryBarrierCount = 1,
            .pImageMemoryBarriers = &pre_barrier,
        });
    }

    VideoCore::ImageViewInfo view_info{};
    view_info.format = GetFrameViewFormat(attribute.attrib.pixel_format);
    // Exclude alpha from output frame to avoid blending with UI.
    view_info.mapping.a = vk::ComponentSwizzle::eOne;

    vk::ImageView image_view{};
    vk::Extent2D image_size{};
    if (upscaled) {
        const auto device = instance.GetDevice();
        image_view = Check(device.createImageView({
            .image = display.image,
            .viewType = vk::ImageViewType::e2D,
            .format = view_info.format,
            .components = {vk::ComponentSwizzle::eIdentity, vk::ComponentSwizzle::eIdentity,
                           vk::ComponentSwizzle::eIdentity, vk::ComponentSwizzle::eOne},
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        }));
        draw_scheduler.DeferOperation([device, image_view] { device.destroyImageView(image_view); });
        image_size = vk::Extent2D{display.width, display.height};
        const vk::ImageMemoryBarrier2 to_read{
            .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eGeneral,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .image = display.image,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        if (defer) {
            draw_scheduler.Record([to_read](vk::CommandBuffer cb) {
                cb.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_read});
            });
        } else {
            cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_read});
        }
    } else {
        auto& image = texture_cache.GetImage(image_id);
        if (frame_dump) {
            runtime.Transit(&image, vk::ImageLayout::eTransferSrcOptimal,
                            vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead);
            runtime.FlushBarriers();
            DumpRaw(instance, draw_scheduler, cmdbuf, image.GetImage(),
                    vk::ImageLayout::eTransferSrcOptimal, image.info.size.width,
                    image.info.size.height, "display", frame_dump_index);
        }
        image_view = *image.FindView(view_info).image_view;
        image_size = vk::Extent2D{image.info.size.width, image.info.size.height};
        runtime.Transit(&image, vk::ImageLayout::eShaderReadOnlyOptimal,
                        vk::PipelineStageFlagBits2::eFragmentShader,
                        vk::AccessFlagBits2::eShaderRead);
        runtime.FlushBarriers();
    }
    expected_ratio = static_cast<float>(image_size.width) / static_cast<float>(image_size.height);

    // tlg: FSR 1, RCAS and its strength come from the in-game menu, every frame.
    const auto& graphics = TlgSettings::Get();
    fsr_settings.enable = graphics.fsr1;
    fsr_settings.use_rcas = graphics.rcas;
    fsr_settings.rcas_attenuation = TlgGraphics::RcasAttenuation(graphics.rcas_strength);
    TlgSettings::Get().image_width = int(image_size.width);
    TlgSettings::Get().image_height = int(image_size.height);
    TlgSettings::Get().window_width = int(frame->width);
    TlgSettings::Get().window_height = int(frame->height);
    TlgSettings::Get().rcas_applied =
        fsr_settings.use_rcas &&
        TlgGraphics::FsrPassRuns(fsr_settings.enable, true, int(image_size.width), int(image_size.height),
                                  int(frame->width), int(frame->height));
    // Vulkan has no sRGB variant of the 10-bit format, so an A2R10G10B10Srgb buffer reaches
    // the post process pass still sRGB encoded and has to be decoded there instead.
    pp_settings.srgb_input =
        attribute.attrib.pixel_format == Libraries::VideoOut::PixelFormat::A2R10G10B10Srgb;
    draw_scheduler.InvalidatePushCache(); // tlg: the post-process pass pushes fragment constants
    if (defer) {
        // FSR and the post-process pass are only used here: on the recording thread, in order.
        draw_scheduler.Record([this, frame, image_view, image_size, fsr = fsr_settings,
                               pp = pp_settings](vk::CommandBuffer cb) {
            const vk::ImageView view = fsr_pass.Render(cb, image_view, image_size,
                                                       {frame->width, frame->height}, fsr,
                                                       frame->is_hdr);
            pp_pass.Render(cb, view, image_size, *frame, pp);
        });
    } else {
        image_view = fsr_pass.Render(cmdbuf, image_view, image_size, {frame->width, frame->height},
                                     fsr_settings, frame->is_hdr);
        pp_pass.Render(cmdbuf, image_view, image_size, *frame, pp_settings);
    }
    if (frame_dump) {
        // The presented image as the swapchain blit reads it (General after the pass).
        const vk::MemoryBarrier2 done{.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                                      .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
                                      .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
                                      .dstAccessMask = vk::AccessFlagBits2::eTransferRead};
        cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &done});
        DumpRaw(instance, draw_scheduler, cmdbuf, frame->image, vk::ImageLayout::eGeneral,
                frame->width, frame->height, "output", frame_dump_index);
        ++frame_dump_index;
    }

    // Flush frame creation commands.
    frame->ready_semaphore = draw_scheduler.GetWorkSemaphore()->Handle();
    frame->ready_tick = draw_scheduler.CurrentTick();
    SubmitInfo info{};
    draw_scheduler.Flush(info);

    // tlg: the GPU command thread runs at most TLG_FRAMES_AHEAD (default 1) guest frames
    // ahead of the GPU: it waits here for the frame that many flips back. When the GPU is the
    // bottleneck it finishes frames at an even rate; without this bound the command thread ran
    // ahead and then blocked wherever a resource ran out, so flips (and the guest's frame
    // timing) came in bursts: 12.5/25 ms alternation at 80 FPS. 0 turns it off.
    // The in-game menu changes it live (TlgSettings::frames_queued; TLG_FRAMES_AHEAD at start).
    const u32 frames_ahead = u32(std::max(0, TlgSettings::Get().frames_queued.load()));
    if (!frames_ahead) {
        recent_frame_ticks.clear();
    } else {
        recent_frame_ticks.push_back(frame->ready_tick);
        while (recent_frame_ticks.size() > frames_ahead) {
            const u64 tick = recent_frame_ticks.front();
            recent_frame_ticks.pop_front();
            if (recent_frame_ticks.size() == frames_ahead) {
                // tlg: this is the guest's frame boundary waiting for the GPU: the frame stats
                // report how much of the flip interval it takes (TLG_FRAME_STATS).
                const auto wait_start = std::chrono::steady_clock::now();
                draw_scheduler.Wait(tick);
                g_tlg_frames_ahead_wait_ns.fetch_add(
                    static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now() - wait_start)
                                         .count()),
                    std::memory_order_relaxed);
            }
        }
    }
    return frame;
}

Frame* Presenter::PrepareBlankFrame(bool present_thread) {
    // Request a free presentation frame.
    Frame* frame = GetRenderFrame();

    auto& scheduler = present_thread ? present_scheduler : draw_scheduler;
    scheduler.EndRendering();

    const auto cmdbuf = scheduler.CommandBuffer();

    constexpr vk::ImageSubresourceRange simple_subresource = {
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .levelCount = 1,
        .layerCount = 1,
    };
    const auto pre_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .image = frame->image,
        .subresourceRange = simple_subresource,
    };

    const auto post_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
        .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .newLayout = vk::ImageLayout::eGeneral,
        .image = frame->image,
        .subresourceRange = simple_subresource,
    };

    const vk::RenderingAttachmentInfo attachment = {
        .imageView = frame->image_view,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eClear,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };
    const vk::RenderingInfo rendering_info = {
        .renderArea =
            {
                .extent = {frame->width, frame->height},
            },
        .layerCount = 1,
        .colorAttachmentCount = 1u,
        .pColorAttachments = &attachment,
    };

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    cmdbuf.beginRendering(rendering_info);
    cmdbuf.endRendering();

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &post_barrier,
    });

    // Flush frame creation commands.
    frame->ready_semaphore = scheduler.GetWorkSemaphore()->Handle();
    frame->ready_tick = scheduler.CurrentTick();
    SubmitInfo info{};
    scheduler.Flush(info);
    return frame;
}

void Presenter::PresentLoadingFrame() {
    if (window.GetWidth() == 0 || window.GetHeight() == 0) {
        return;
    }
    swapchain.UpdateVsync();
    if (window.GetWidth() != swapchain.GetWidth() || window.GetHeight() != swapchain.GetHeight()) {
        swapchain.Recreate(window.GetWidth(), window.GetHeight());
    }
    if (!swapchain.AcquireNextImage()) {
        return;
    }
    const vk::Image image = swapchain.Image();
    const vk::Extent2D extent = swapchain.GetExtent();
    const auto cmdbuf = present_scheduler.CommandBuffer();
    const vk::ImageSubresourceRange range{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .levelCount = 1,
        .layerCount = VK_REMAINING_ARRAY_LAYERS,
    };
    const auto barrier = [&](vk::ImageLayout from, vk::ImageLayout to, vk::AccessFlags src,
                             vk::AccessFlags dst) {
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
                               vk::PipelineStageFlagBits::eAllCommands, {}, {}, {},
                               vk::ImageMemoryBarrier{
                                   .srcAccessMask = src,
                                   .dstAccessMask = dst,
                                   .oldLayout = from,
                                   .newLayout = to,
                                   .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .image = image,
                                   .subresourceRange = range,
                               });
    };
    barrier(vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal, {},
            vk::AccessFlagBits::eTransferWrite);
    cmdbuf.clearColorImage(image, vk::ImageLayout::eTransferDstOptimal,
                           vk::ClearColorValue{std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f}},
                           range);
    barrier(vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eColorAttachmentOptimal,
            vk::AccessFlagBits::eTransferWrite, vk::AccessFlagBits::eColorAttachmentWrite);
    TlgOverlay::Render(cmdbuf, swapchain.ImageView(), extent);
    barrier(vk::ImageLayout::eColorAttachmentOptimal, vk::ImageLayout::ePresentSrcKHR,
            vk::AccessFlagBits::eColorAttachmentWrite, {});
    SubmitInfo info{};
    info.AddWait(swapchain.GetImageAcquiredSemaphore());
    info.AddSignal(swapchain.GetPresentReadySemaphore());
    present_scheduler.Flush(info);
    {
        const auto submit_lock = LockQueueForPresent();
        swapchain.Present();
    }
    // A few frames a second during start-up: waiting keeps semaphores and the swapchain simple.
    present_scheduler.Finish();
}

void Presenter::DropFrame(Frame* frame) {
    // last_submit_frame stays the last presented one (it is what a redraw shows).
    std::scoped_lock fl{free_mutex};
    free_queue.push(frame);
    free_cv.notify_one();
}

void Presenter::Present(Frame* frame, bool is_reusing_frame, bool is_game_frame) {
    // Free the frame for reuse
    const auto free_frame = [&] {
        if (!is_reusing_frame) {
            last_submit_frame = frame;
            std::scoped_lock fl{free_mutex};
            free_queue.push(frame);
            free_cv.notify_one();
        }
    };

    // tlg: a minimized window has no pixels on Windows (0x0); keep the swapchain and skip
    // presenting until the window is restored.
    if (window.GetWidth() == 0 || window.GetHeight() == 0) {
        free_frame();
        return;
    }

    // Recreate the swapchain if the window was resized.
    swapchain.UpdateVsync();
    if (window.GetWidth() != swapchain.GetWidth() || window.GetHeight() != swapchain.GetHeight()) {
        swapchain.Recreate(window.GetWidth(), window.GetHeight());
    }

    if (!swapchain.AcquireNextImage()) {
        swapchain.Recreate(window.GetWidth(), window.GetHeight());
        if (!swapchain.AcquireNextImage()) {
            // User resizes the window too fast and GPU can't keep up. Skip this frame.
            LOG_WARNING(Render_Vulkan, "Skipping frame!");
            free_frame();
            return;
        }
    }

    // Reset fence for queue submission. Do it here instead of GetRenderFrame() because we may
    // skip frame because of slow swapchain recreation. If a frame skip occurs, we skip signal
    // the frame's present fence and future GetRenderFrame() call will hang waiting for this frame.
    const auto reset_result = instance.GetDevice().resetFences(frame->present_done);
    ASSERT_MSG(reset_result == vk::Result::eSuccess,
               "Unexpected error resetting present done fence: {}", vk::to_string(reset_result));

    // tlg: the game frame is blitted (letterboxed) straight into the swapchain image.
    const vk::Image swapchain_image = swapchain.Image();
    auto& scheduler = present_scheduler;
    const auto cmdbuf = scheduler.CommandBuffer();

    if (EmulatorSettings.IsVkHostMarkersEnabled()) {
        cmdbuf.beginDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{
            .pLabelName = "Present",
        });
    }

    {
        const vk::Extent2D extent = swapchain.GetExtent();
        SetExpectedGameSize(s32(extent.width), s32(extent.height));
        const vk::ImageSubresourceRange color_range{
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = VK_REMAINING_ARRAY_LAYERS,
        };
        const std::array pre_barriers{
            vk::ImageMemoryBarrier{
                .srcAccessMask = vk::AccessFlagBits::eNone,
                .dstAccessMask = vk::AccessFlagBits::eTransferWrite,
                .oldLayout = vk::ImageLayout::eUndefined,
                .newLayout = vk::ImageLayout::eTransferDstOptimal,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = swapchain_image,
                .subresourceRange = color_range,
            },
            vk::ImageMemoryBarrier{
                .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                .dstAccessMask = vk::AccessFlagBits::eTransferRead,
                .oldLayout = vk::ImageLayout::eGeneral,
                .newLayout = vk::ImageLayout::eTransferSrcOptimal,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = frame->image,
                .subresourceRange = color_range,
            },
        };
        // tlg: the fit rect covers the whole swapchain image when the window and the game share
        // the aspect (the common case): the black clear then writes only pixels the blit
        // overwrites, so it and its barrier are skipped. A blit that lands texel for texel is
        // exact with nearest filtering (and cheaper) instead of linear.
        // tlg: TLG_STRETCH=1 fills the whole window or screen (a 16:10 laptop display) instead of
        // letterboxing the 16:9 game image.
        static const bool stretch = [] {
            const char* env = std::getenv("TLG_STRETCH");
            return env && *env == '1';
        }();
        const vk::Rect2D fit = stretch ? vk::Rect2D{{0, 0}, extent}
                                       : FitImage(frame->width, frame->height, extent.width, extent.height);
        const bool full = fit.offset.x == 0 && fit.offset.y == 0 &&
                          fit.extent.width == extent.width && fit.extent.height == extent.height;
        const bool one_to_one = fit.extent.width == u32(frame->width) &&
                                fit.extent.height == u32(frame->height);
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
                               vk::PipelineStageFlagBits::eTransfer, vk::DependencyFlagBits::eByRegion,
                               {}, {}, pre_barriers);
        if (!(full && SkipPresentClear())) {
            const vk::ClearColorValue black{std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f}};
            cmdbuf.clearColorImage(swapchain_image, vk::ImageLayout::eTransferDstOptimal, black, color_range);
            const vk::MemoryBarrier clear_done{
                .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
                .dstAccessMask = vk::AccessFlagBits::eTransferWrite,
            };
            cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eTransfer,
                                   vk::DependencyFlagBits::eByRegion, clear_done, {}, {});
        }
        cmdbuf.blitImage(frame->image, vk::ImageLayout::eTransferSrcOptimal, swapchain_image,
                         vk::ImageLayout::eTransferDstOptimal,
                         MakeImageBlit(frame->width, frame->height, fit.extent.width,
                                       fit.extent.height, fit.offset.x, fit.offset.y),
                         one_to_one ? vk::Filter::eNearest : vk::Filter::eLinear);
        if (is_game_frame) {
            Shots().Record(instance, cmdbuf, frame->image, frame->width, frame->height,
                           swapchain.GetSurfaceFormat().format);
            Luma().Record(instance, cmdbuf, frame->image, frame->width, frame->height,
                          swapchain.GetSurfaceFormat().format);
        }
        // tlg: the settings menu / FPS counter over the frame, at display resolution.
        const bool overlay = TlgOverlay::Visible();
        const std::array post_barriers{
            vk::ImageMemoryBarrier{
                .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
                .dstAccessMask = overlay ? vk::AccessFlagBits::eColorAttachmentRead |
                                               vk::AccessFlagBits::eColorAttachmentWrite
                                         : vk::AccessFlagBits::eNone,
                .oldLayout = vk::ImageLayout::eTransferDstOptimal,
                .newLayout = overlay ? vk::ImageLayout::eColorAttachmentOptimal
                                     : vk::ImageLayout::ePresentSrcKHR,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = swapchain_image,
                .subresourceRange = color_range,
            },
            vk::ImageMemoryBarrier{
                .srcAccessMask = vk::AccessFlagBits::eTransferRead,
                .dstAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                .oldLayout = vk::ImageLayout::eTransferSrcOptimal,
                .newLayout = vk::ImageLayout::eGeneral,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = frame->image,
                .subresourceRange = color_range,
            },
        };
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
                               vk::PipelineStageFlagBits::eAllCommands,
                               vk::DependencyFlagBits::eByRegion, {}, {}, post_barriers);
        if (overlay) {
            TlgOverlay::Render(cmdbuf, swapchain.ImageView(), extent);
            const vk::ImageMemoryBarrier to_present{
                .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                .dstAccessMask = vk::AccessFlagBits::eNone,
                .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
                .newLayout = vk::ImageLayout::ePresentSrcKHR,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = swapchain_image,
                .subresourceRange = color_range,
            };
            cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput,
                                   vk::PipelineStageFlagBits::eBottomOfPipe,
                                   vk::DependencyFlagBits::eByRegion, {}, {}, to_present);
        }
    }
    if (EmulatorSettings.IsVkHostMarkersEnabled()) {
        cmdbuf.endDebugUtilsLabelEXT();
    }

    // Flush vulkan commands.

    SubmitInfo info{};
    info.AddWait(swapchain.GetImageAcquiredSemaphore());
    // tlg: the frame's own submission may still be queued on the recording thread
    // (TLG_PRESENT_DEFERRED / asynchronous submits): never queue the wait before its signal.
    if (frame->ready_semaphore == draw_scheduler.GetWorkSemaphore()->Handle()) {
        draw_scheduler.WaitSubmittedTick(frame->ready_tick);
    }
    info.AddWait(frame->ready_semaphore, frame->ready_tick);
    info.AddSignal(swapchain.GetPresentReadySemaphore());
    info.AddSignal(frame->present_done);
    scheduler.Flush(info);
    Shots().Write(instance, frame->present_done);
    Luma().Write(instance, frame->present_done);

    // Present to swapchain.
    bool recreate = false;
    {
        const auto submit_lock = LockQueueForPresent();
        recreate = !swapchain.Present() && window.GetWidth() != 0 && window.GetHeight() != 0;
    }
    if (recreate) {
        // Out of date: rebuild outside the present lock (Create takes the queue lock itself).
        swapchain.Recreate(window.GetWidth(), window.GetHeight());
    }

    free_frame();
    if (!is_reusing_frame && is_game_frame) {
        DebugState.IncFlipFrameNum();
    }
}

Frame* Presenter::GetRenderFrame() {
    // Wait for free presentation frames
    Frame* frame;
    {
        const auto wait_start = std::chrono::steady_clock::now();
        std::unique_lock lock{free_mutex};
        free_cv.wait(lock, [this] { return !free_queue.empty(); });
        // tlg: every frame without a free slot is a frame the swapchain still holds: the frame
        // stats report the wait (TLG_FRAME_STATS).
        g_tlg_free_frame_wait_ns.fetch_add(
            static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                 std::chrono::steady_clock::now() - wait_start)
                                 .count()),
            std::memory_order_relaxed);
        LOG_DEBUG(Render_Vulkan, "Got render frame, remaining {}", free_queue.size() - 1);

        // Take the frame from the queue
        frame = free_queue.front();
        free_queue.pop();
    }

    const vk::Device device = instance.GetDevice();
    vk::Result result{};

    const auto wait = [&]() {
        result = device.waitForFences(frame->present_done, false, std::numeric_limits<u64>::max());
        return result;
    };

    // Wait for the presentation to be finished so all frame resources are free
    const auto fence_start = std::chrono::steady_clock::now();
    while (wait() != vk::Result::eSuccess) {
        ASSERT_MSG(result != vk::Result::eErrorDeviceLost,
                   "Device lost during waiting for a frame");
        // Retry if the waiting times out
        if (result == vk::Result::eTimeout) {
            continue;
        }
    }
    // tlg: waitForFences is untimed today; the frame stats show how long the fence of the
    // frame being reused still took (TLG_FRAME_STATS).
    g_tlg_free_frame_wait_ns.fetch_add(
        static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::steady_clock::now() - fence_start)
                             .count()),
        std::memory_order_relaxed);

    if (frame->width != expected_frame_width || frame->height != expected_frame_height ||
        frame->is_hdr != swapchain.GetHDR()) {
        RecreateFrame(frame, expected_frame_width, expected_frame_height);
    }

    return frame;
}

void Presenter::SetExpectedGameSize(s32 width, s32 height) {
    if (width <= 0 || height <= 0) {
        return; // no surface (minimized window): keep the last frame size
    }
    const float ratio = (float)width / (float)height;

    expected_frame_height = height;
    expected_frame_width = width;
    if (ratio > expected_ratio) {
        expected_frame_width = static_cast<s32>(height * expected_ratio);
    } else {
        expected_frame_height = static_cast<s32>(width / expected_ratio);
    }
}

} // namespace Vulkan
