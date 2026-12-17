// SPDX-FileCopyrightText: Copyright 2026 satperm
// SPDX-License-Identifier: GPL-2.0-or-later
#include "tlg_metalfx.h"

#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#define VK_USE_PLATFORM_METAL_EXT
#include <vulkan/vulkan.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <unistd.h>
#include <vector>
#include <algorithm>
#include <mutex>
#include <condition_variable>
#include <dispatch/dispatch.h>
#include <string>
#include <cstring>
#include <cmath>

namespace TlgMetalFx {
namespace {

id<MTLFXTemporalScaler> scaler;
MTLPixelFormat scaler_formats[4];
uint32_t scaler_size[4];
bool scaler_hdr;

// TLG_METALFX_TIMING=1: the scaler's GPU time (command buffer start to end), averaged over 300 frames.
std::atomic<uint64_t> timed_ns{0}, timed_frames{0};

void LogOnce(bool& done, const char* message) {
    if (!done) {
        done = true;
        std::printf("MetalFX: %s\n", message);
    }
}

PFN_vkExportMetalObjectsEXT Export(const Frame& f) {
    static PFN_vkExportMetalObjectsEXT export_objects = reinterpret_cast<PFN_vkExportMetalObjectsEXT>(
        f.get_device_proc_addr(f.device, "vkExportMetalObjectsEXT"));
    return export_objects;
}

id<MTLTexture> TextureOf(const Frame& f, VkImage image) {
    VkExportMetalTextureInfoEXT texture{
        .sType = VK_STRUCTURE_TYPE_EXPORT_METAL_TEXTURE_INFO_EXT,
        .image = image,
        .plane = VK_IMAGE_ASPECT_PLANE_0_BIT,
    };
    VkExportMetalObjectsInfoEXT info{.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT,
                                     .pNext = &texture};
    Export(f)(f.device, &info);
    return texture.mtlTexture;
}

id<MTLCommandQueue> QueueOf(const Frame& f) {
    VkExportMetalCommandQueueInfoEXT queue{
        .sType = VK_STRUCTURE_TYPE_EXPORT_METAL_COMMAND_QUEUE_INFO_EXT,
        .queue = f.queue,
    };
    VkExportMetalObjectsInfoEXT info{.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT,
                                     .pNext = &queue};
    Export(f)(f.device, &info);
    return queue.mtlCommandQueue;
}


// tlg: experimental. TLG_NEURAL=1 runs the DLSS 5 neural-rendering network (MLX-DLSS, the
// player's own weights) on the render-size colour before MetalFX, on a worker thread.
// The network's change (output - input) is split into a blurred colour part and a detail part
// with their own strengths (the MLX-DLSS "photoreal" recipe), on the GPU.
// Modes (NeuralLive::mode): 0 exact (MetalFX upscales frame N-1 with its own result: one frame of
// latency, the render thread waits for the network), 1 async (the newest finished change, moved
// along the motion vectors, goes onto the current frame: no wait, no latency, stale while it runs),
// 2 sync (waits in the frame).
namespace Neural {
using InitFn = int32_t (*)(const char*, int32_t);
using ProcFn = int32_t (*)(float*, const float*, const float*, int32_t, int32_t, int32_t);
using CtlFn = void (*)(int32_t, float, float, float);
using ModelFn = void (*)(const char*, int32_t);
ProcFn proc;
CtlFn ctl;
ModelFn set_model;
std::string ht_path;
bool tried, ok;
id<MTLComputePipelineState> pin, pdelta, pblur, papply;
id<MTLBuffer> rgb[2], rin[2], mot[2], dep[2];
id<MTLTexture> raw[2], depq[2], motq[2], outq, dtex, ltex, ttex;
// Photo mode: the frozen frame (colour, depth) and its network inputs.
id<MTLTexture> fz_color, fz_depth, fz_motion;
id<MTLBuffer> fz_rgb, fz_dep, fz_mot;
bool frozen;
uint32_t bw, bh, cw, ch, cx, cy;
uint64_t frame;
bool have_prev, have_delta;
uint64_t delta_frame;
float prev_jx, prev_jy;
bool prev_reset;
int last_set = 1;
std::mutex mu;
std::condition_variable cv;
bool busy, worker_ok;
int ready_set = -1;
uint64_t ready_frame;
uint64_t wait_ns, work_ns, work_runs, stat_frames;

bool Enabled() {
    static const bool on = [] { const char* e = std::getenv("TLG_NEURAL"); return e && *e == '1'; }();
    return on;
}
const char* kSource = R"(
#include <metal_stdlib>
using namespace metal;
// Frame -> network inputs (rgb in place for the network, rin kept), area sz.xy at sz.zw.
kernel void tin(texture2d<float, access::read> c [[texture(0)]], texture2d<float, access::read> m [[texture(1)]],
                depth2d<float, access::read> d [[texture(2)]], device float* rgb [[buffer(0)]],
                device float* mot [[buffer(1)]], device float* dep [[buffer(2)]], device float* rin [[buffer(4)]],
                constant uint4& sz [[buffer(3)]], uint2 g0 [[thread_position_in_grid]]) {
    if (g0.x >= sz.x || g0.y >= sz.y) return;
    uint i = g0.y * sz.x + g0.x;
    uint2 g = g0 + sz.zw;
    float3 v = saturate(c.read(g).rgb);
    rgb[i * 3] = v.r; rgb[i * 3 + 1] = v.g; rgb[i * 3 + 2] = v.b;
    rin[i * 3] = v.r; rin[i * 3 + 1] = v.g; rin[i * 3 + 2] = v.b;
    float2 mv = m.read(g).rg;
    mot[i * 2] = mv.x / float(sz.x); mot[i * 2 + 1] = mv.y / float(sz.y);
    dep[i] = d.read(g);
}
// change = network output - input, network size.
kernel void tdelta(device const float* rgb [[buffer(0)]], device const float* rin [[buffer(1)]],
                   texture2d<float, access::write> o [[texture(0)]], constant uint4& sz [[buffer(2)]],
                   uint2 g [[thread_position_in_grid]]) {
    if (g.x >= sz.x || g.y >= sz.y) return;
    uint i = g.y * sz.x + g.x;
    float3 out = saturate(float3(rgb[i * 3], rgb[i * 3 + 1], rgb[i * 3 + 2]));
    float3 in = float3(rin[i * 3], rin[i * 3 + 1], rin[i * 3 + 2]);
    o.write(float4(out - in, 0.0), g);
}
// Separable Gaussian (sigma 4 px, 25 taps), dir (1,0) or (0,1).
kernel void tblur(texture2d<float, access::read> s [[texture(0)]], texture2d<float, access::write> o [[texture(1)]],
                  constant int2& dir [[buffer(0)]], uint2 g [[thread_position_in_grid]]) {
    int2 size = int2(s.get_width(), s.get_height());
    if (int(g.x) >= size.x || int(g.y) >= size.y) return;
    float4 acc = 0.0; float wsum = 0.0;
    for (int k = -12; k <= 12; ++k) {
        float w = exp(-float(k * k) / 32.0);
        int2 p = clamp(int2(g) + dir * k, int2(0), size - 1);
        acc += w * s.read(uint2(p)); wsum += w;
    }
    o.write(acc / wsum, g);
}
// out = frame + colour * low + detail * (change - low), the change sampled along the motion (pixels,
// current -> previous) times age frames. Writes the network area; the rest was copied before.
struct ApplyParams { uint4 area; float colour; float detail; float age; float pad; };
kernel void tapply(texture2d<float, access::read> src [[texture(0)]], texture2d<float, access::read> m [[texture(1)]],
                   texture2d<float, access::read> dt [[texture(2)]], texture2d<float, access::read> lt [[texture(3)]],
                   texture2d<float, access::write> o [[texture(4)]], constant ApplyParams& p [[buffer(0)]],
                   uint2 g0 [[thread_position_in_grid]]) {
    if (g0.x >= p.area.x || g0.y >= p.area.y) return;
    uint2 g = g0 + p.area.zw;
    float4 c = src.read(g);
    float2 q = float2(g0);
    if (p.age > 0.0) q += m.read(g).rg * p.age;
    uint2 qi = uint2(clamp(q + 0.5, float2(0.0), float2(p.area.xy) - 1.0));
    float3 delta = dt.read(qi).rgb, low = lt.read(qi).rgb;
    o.write(float4(saturate(c.rgb + p.colour * low + p.detail * (delta - low)), c.a), g);
}
)";
bool Load(id<MTLDevice> dev) {
    if (tried) return ok;
    tried = true;
    // The library ships beside libtlggpu.dylib (Frameworks/, or out/tlgnr in a checkout); the weights
    // are the player's own, extracted from nvngx_dlssnr.dll into ~/Library/Application Support/ISS/dlss5.
    std::string here;
    if (Dl_info info{}; dladdr(reinterpret_cast<void*>(&Load), &info) && info.dli_fname) {
        here = info.dli_fname;
        here.erase(here.find_last_of('/') + 1);
    }
    std::string lib;
    if (const char* e = std::getenv("TLG_NEURAL_LIB")) lib = e;
    else
        for (const char* rel : {"libTlgNR.dylib", "../libTlgNR.dylib", "../tlgnr/libTlgNR.dylib"})
            if (std::string p = here + rel; access(p.c_str(), R_OK) == 0) { lib = p; break; }
    const char* home = std::getenv("HOME");
    const std::string dir = std::getenv("TLG_NEURAL_DIR") ? std::getenv("TLG_NEURAL_DIR")
                            : std::string(home ? home : "") + "/Library/Application Support/ISS/dlss5";
    std::string model = std::getenv("TLG_NEURAL_MODEL") ? std::getenv("TLG_NEURAL_MODEL")
                        : dir + "/NeuralRendering-Small.dlssmodel";
    ht_path = std::getenv("TLG_NEURAL_MODEL_HT") ? std::getenv("TLG_NEURAL_MODEL_HT")
              : dir + "/NeuralRendering.dlssmodel";
    if (lib.empty()) { std::printf("Neural: libTlgNR.dylib not found beside %s\n", here.c_str()); return false; }
    if (access(model.c_str(), R_OK) != 0) {
        std::printf("Neural: no network weights at %s (extract them from your own nvngx_dlssnr.dll: see the README)\n",
                    model.c_str());
        return false;
    }
    void* h = dlopen(lib.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) { std::printf("Neural: dlopen failed: %s\n", dlerror()); return false; }
    auto init = reinterpret_cast<InitFn>(dlsym(h, "tlgnr_init_temporal"));
    proc = reinterpret_cast<ProcFn>(dlsym(h, "tlgnr_process_temporal"));
    ctl = reinterpret_cast<CtlFn>(dlsym(h, "tlgnr_set_controls"));
    set_model = reinterpret_cast<ModelFn>(dlsym(h, "tlgnr_set_model"));
    if (!init || !proc || init(model.c_str(), 1) != 0) { std::printf("Neural: init failed\n"); return false; }
    NSError* err = nil;
    id<MTLLibrary> l = [dev newLibraryWithSource:[NSString stringWithUTF8String:kSource] options:nil error:&err];
    if (!l) { std::printf("Neural: kernels: %s\n", err.localizedDescription.UTF8String); return false; }
    pin = [dev newComputePipelineStateWithFunction:[l newFunctionWithName:@"tin"] error:&err];
    pdelta = [dev newComputePipelineStateWithFunction:[l newFunctionWithName:@"tdelta"] error:&err];
    pblur = [dev newComputePipelineStateWithFunction:[l newFunctionWithName:@"tblur"] error:&err];
    papply = [dev newComputePipelineStateWithFunction:[l newFunctionWithName:@"tapply"] error:&err];
    if (!pin || !pdelta || !pblur || !papply) { std::printf("Neural: pipelines failed\n"); return false; }
    namespace L = TlgMetalFx::NeuralLive;
    if (const char* e = std::getenv("TLG_NEURAL_STYLE")) L::style = std::atoi(e);
    if (const char* e = std::getenv("TLG_NEURAL_INTENSITY")) L::intensity = float(std::atof(e));
    if (const char* e = std::getenv("TLG_NEURAL_TONE")) L::tone = float(std::atof(e));
    if (const char* e = std::getenv("TLG_NEURAL_DETAIL")) L::structure = float(std::atof(e));
    if (const char* e = std::getenv("TLG_NEURAL_MODE")) L::mode = std::atoi(e);
    if (const char* e = std::getenv("TLG_NEURAL_SYNC"); e && *e == '1') L::mode = 2;
    if (const char* e = std::getenv("TLG_NEURAL_HT"); e && *e == '1') L::model = 1;
    if (const char* e = std::getenv("TLG_NEURAL_COMP_DETAIL")) L::comp_detail = float(std::atof(e));
    if (const char* e = std::getenv("TLG_NEURAL_COMP_COLOUR")) L::comp_colour = float(std::atof(e));
    std::printf("Neural: DLSS 5 neural rendering on (%s)\n", model.c_str());
    ok = true;
    return true;
}
id<MTLTexture> Tex(id<MTLDevice> dev, MTLPixelFormat f, uint32_t w, uint32_t h, MTLTextureUsage u) {
    MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f width:w height:h mipmapped:NO];
    d.usage = u; d.storageMode = MTLStorageModePrivate;
    return [dev newTextureWithDescriptor:d];
}
void WaitIdle() {
    std::unique_lock l{mu};
    cv.wait(l, [] { return !busy; });
}
void Dispatch(id<MTLComputeCommandEncoder> e, id<MTLComputePipelineState> p, uint32_t w, uint32_t h) {
    [e setComputePipelineState:p];
    [e dispatchThreads:MTLSizeMake(w, h, 1) threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
}
struct Inputs { id<MTLTexture> color, depth, motion; float jx, jy; bool reset; };

Inputs Stage(id<MTLCommandQueue> queue, id<MTLCommandBuffer> cmdbuf, const Inputs& in, uint32_t w, uint32_t h,
             MTLTextureUsage color_usage) {
    namespace L = TlgMetalFx::NeuralLive;
    id<MTLDevice> dev = queue.device;
    if (!L::enabled || in.color.pixelFormat == MTLPixelFormatRGBA8Unorm_sRGB ||
        in.color.pixelFormat == MTLPixelFormatBGRA8Unorm_sRGB) {
        if (!L::enabled) { WaitIdle(); have_prev = false; have_delta = false; std::lock_guard l{mu}; ready_set = -1; }
        return in;
    }
    const int style = L::style;
    if (ctl) ctl(style == 3 ? 0 : style, style == 3 ? 0.0f : L::tone.load(), style == 3 ? 0.0f : L::structure.load(),
                 L::intensity);
    if (set_model) set_model(ht_path.c_str(), L::model);
    const int mode = std::clamp(L::mode.load(), 0, 2);
    static int last_mode = -1;
    if (mode != last_mode) { WaitIdle(); have_prev = false; have_delta = false; std::lock_guard l{mu}; ready_set = -1; last_mode = mode; }
    if (bw != w || bh != h || !outq) {
        WaitIdle();
        static const int crop = [] { const char* e = std::getenv("TLG_NEURAL_CROP"); return e ? std::atoi(e) : -1; }();
        cw = w; ch = h;
        if ((crop == 1 || (crop == -1 && h >= 640)) && (w % 64 || h % 64) && w >= 384 && h >= 384) { cw = w / 64 * 64; ch = h / 64 * 64; }
        cx = (w - cw) / 2; cy = (h - ch) / 2;
        const size_t n = size_t(cw) * ch;
        for (int k = 0; k < 2; ++k) {
            rgb[k] = [dev newBufferWithLength:n * 12 options:MTLResourceStorageModeShared];
            rin[k] = [dev newBufferWithLength:n * 12 options:MTLResourceStorageModeShared];
            mot[k] = [dev newBufferWithLength:n * 8 options:MTLResourceStorageModeShared];
            dep[k] = [dev newBufferWithLength:n * 4 options:MTLResourceStorageModeShared];
            raw[k] = Tex(dev, in.color.pixelFormat, w, h, in.color.usage | MTLTextureUsageShaderRead);
            depq[k] = Tex(dev, in.depth.pixelFormat, w, h, in.depth.usage);
            motq[k] = Tex(dev, in.motion.pixelFormat, w, h, in.motion.usage | MTLTextureUsageShaderRead);
        }
        outq = Tex(dev, in.color.pixelFormat, w, h, color_usage | MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
        const MTLTextureUsage rw = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        dtex = Tex(dev, MTLPixelFormatRGBA16Float, cw, ch, rw);
        ltex = Tex(dev, MTLPixelFormatRGBA16Float, cw, ch, rw);
        ttex = Tex(dev, MTLPixelFormatRGBA16Float, cw, ch, rw);
        fz_color = Tex(dev, in.color.pixelFormat, w, h, in.color.usage | MTLTextureUsageShaderRead);
        fz_depth = Tex(dev, in.depth.pixelFormat, w, h, in.depth.usage);
        fz_motion = Tex(dev, in.motion.pixelFormat, w, h, in.motion.usage | MTLTextureUsageShaderRead);
        fz_rgb = [dev newBufferWithLength:n * 12 options:MTLResourceStorageModeShared];
        fz_dep = [dev newBufferWithLength:n * 4 options:MTLResourceStorageModeShared];
        fz_mot = [dev newBufferWithLength:n * 8 options:MTLResourceStorageModeShared];
        frozen = false;
        bw = w; bh = h; have_prev = false; have_delta = false;
        { std::lock_guard l{mu}; ready_set = -1; }
        std::printf("Neural: colour %lu depth %lu motion %lu, %ux%u, network %ux%u at %u,%u\n", (unsigned long)in.color.pixelFormat,
                    (unsigned long)in.depth.pixelFormat, (unsigned long)in.motion.pixelFormat, w, h, cw, ch, cx, cy);
    }
    const int f = int(frame & 1);
    const uint32_t area[4] = {cw, ch, cx, cy};
    static const long freeze_after = [] { const char* e = std::getenv("TLG_NEURAL_FREEZE_AFTER"); return e ? std::atol(e) : 0L; }();
    if (freeze_after > 0 && frame == uint64_t(freeze_after)) L::freeze = true;
    if (L::freeze) {
        // Photo mode: capture this frame once, then keep feeding the same still frame (no motion)
        // to the network whenever it is free; MetalFX upscales the still with zero jitter.
        if (!frozen) {
            WaitIdle();
            { std::lock_guard l{mu}; ready_set = -1; }
            id<MTLCommandBuffer> cb = [queue commandBuffer];
            id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
            [e setTexture:in.color atIndex:0]; [e setTexture:in.motion atIndex:1]; [e setTexture:in.depth atIndex:2];
            [e setBuffer:fz_rgb offset:0 atIndex:0]; [e setBuffer:fz_mot offset:0 atIndex:1];
            [e setBuffer:fz_dep offset:0 atIndex:2]; [e setBuffer:rin[0] offset:0 atIndex:4];
            [e setBytes:area length:16 atIndex:3];
            Dispatch(e, pin, cw, ch);
            [e endEncoding];
            id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
            [b copyFromTexture:in.color toTexture:fz_color];
            [b copyFromTexture:in.depth toTexture:fz_depth];
            [b fillBuffer:fz_mot range:NSMakeRange(0, fz_mot.length) value:0];
            [b endEncoding];
            // zero motion texture: copy from the zeroed buffer
            id<MTLBlitCommandEncoder> z = [cb blitCommandEncoder];
            [z copyFromBuffer:fz_mot sourceOffset:0 sourceBytesPerRow:w * 4 sourceBytesPerImage:size_t(w) * h * 4
                   sourceSize:MTLSizeMake(w, h, 1) toTexture:fz_motion destinationSlice:0 destinationLevel:0
            destinationOrigin:MTLOriginMake(0, 0, 0)];
            [z endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            std::memset(fz_mot.contents, 0, fz_mot.length);
            frozen = true;
            have_delta = false;
        }
        int r; uint64_t rf; bool idle;
        {
            std::lock_guard l{mu};
            r = ready_set; rf = ready_frame; ready_set = -1; idle = !busy;
        }
        if (r >= 0) {
            id<MTLComputeCommandEncoder> e = [cmdbuf computeCommandEncoder];
            [e setBuffer:rgb[r] offset:0 atIndex:0]; [e setBuffer:rin[r] offset:0 atIndex:1];
            [e setTexture:dtex atIndex:0]; [e setBytes:area length:16 atIndex:2];
            Dispatch(e, pdelta, cw, ch);
            const int dx[2] = {1, 0}, dy[2] = {0, 1};
            [e setTexture:dtex atIndex:0]; [e setTexture:ttex atIndex:1]; [e setBytes:dx length:8 atIndex:0];
            Dispatch(e, pblur, cw, ch);
            [e setTexture:ttex atIndex:0]; [e setTexture:ltex atIndex:1]; [e setBytes:dy length:8 atIndex:0];
            Dispatch(e, pblur, cw, ch);
            [e endEncoding];
            have_delta = true;
            delta_frame = rf;
        }
        if (idle) {
            const int sset = r >= 0 ? (r ^ 1) : (last_set ^ 1);
            const size_t n = size_t(cw) * ch;
            std::memcpy(rgb[sset].contents, fz_rgb.contents, n * 12);
            std::memcpy(rin[sset].contents, fz_rgb.contents, n * 12);
            std::memcpy(dep[sset].contents, fz_dep.contents, n * 4);
            std::memset(mot[sset].contents, 0, n * 8);
            { std::lock_guard l{mu}; busy = true; }
            last_set = sset;
            const uint32_t nw = cw, nh = ch;
            const uint64_t fr = frame;
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{
                const auto st = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
                const bool good = proc(static_cast<float*>(rgb[sset].contents), static_cast<const float*>(mot[sset].contents),
                                       static_cast<const float*>(dep[sset].contents), int32_t(nw), int32_t(nh), 0) == 0;
                std::lock_guard l{mu};
                work_ns += clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - st;
                ++work_runs;
                worker_ok = good;
                if (good) { ready_set = sset; ready_frame = fr; }
                busy = false;
                cv.notify_all();
            });
        }
        Inputs out = in;
        out.depth = fz_depth;
        out.motion = fz_motion;
        out.jx = 0; out.jy = 0; out.reset = false;
        out.color = fz_color;
        if (have_delta) {
            struct { uint32_t area[4]; float colour, detail, age, pad; } p{{cw, ch, cx, cy}, L::comp_colour, L::comp_detail, 0, 0};
            id<MTLBlitCommandEncoder> b = [cmdbuf blitCommandEncoder];
            [b copyFromTexture:fz_color toTexture:outq];
            [b endEncoding];
            id<MTLComputeCommandEncoder> e = [cmdbuf computeCommandEncoder];
            [e setTexture:fz_color atIndex:0]; [e setTexture:fz_motion atIndex:1]; [e setTexture:dtex atIndex:2];
            [e setTexture:ltex atIndex:3]; [e setTexture:outq atIndex:4]; [e setBytes:&p length:sizeof(p) atIndex:0];
            Dispatch(e, papply, cw, ch);
            [e endEncoding];
            out.color = outq;
        }
        ++frame;
        return out;
    }
    if (frozen) {
        WaitIdle();
        frozen = false; have_prev = false; have_delta = false;
        std::lock_guard l{mu}; ready_set = -1;
    }
    // 1. Frame N: keep its colour/depth/motion (exact mode shows it next frame); stage it for the
    //    network when the worker can take it (exact/sync: always, after waiting; async: when idle).
    bool stage;
    {
        std::lock_guard l{mu};
        stage = mode != 1 || !busy;
    }
    const auto t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (stage && mode == 0) WaitIdle(); // (already idle when frame N-1's result is in)
    const int s = stage ? (mode == 1 ? last_set ^ 1 : f) : -1;
    id<MTLCommandBuffer> rb = [queue commandBuffer];
    rb.label = @"tlg neural in";
    if (stage) {
        id<MTLComputeCommandEncoder> e = [rb computeCommandEncoder];
        [e setTexture:in.color atIndex:0]; [e setTexture:in.motion atIndex:1]; [e setTexture:in.depth atIndex:2];
        [e setBuffer:rgb[s] offset:0 atIndex:0]; [e setBuffer:mot[s] offset:0 atIndex:1];
        [e setBuffer:dep[s] offset:0 atIndex:2]; [e setBuffer:rin[s] offset:0 atIndex:4];
        [e setBytes:area length:16 atIndex:3];
        Dispatch(e, pin, cw, ch);
        [e endEncoding];
    }
    if (mode == 0) {
        id<MTLBlitCommandEncoder> b = [rb blitCommandEncoder];
        [b copyFromTexture:in.color toTexture:raw[f]];
        [b copyFromTexture:in.depth toTexture:depq[f]];
        [b copyFromTexture:in.motion toTexture:motq[f]];
        [b endEncoding];
    }
    [rb commit];
    // 2. The newest finished result (exact: frame N-1's, waited for above).
    int r; uint64_t rf;
    {
        std::lock_guard l{mu};
        r = ready_set; rf = ready_frame;
        ready_set = -1;
    }
    // 3. Hand frame N to the worker.
    auto kick = [&](int set) {
        { std::lock_guard l{mu}; busy = true; }
        const bool reset = in.reset;
        const uint32_t nw = cw, nh = ch;
        const uint64_t fr = frame;
        auto work = [rb, set, nw, nh, reset, fr] {
            [rb waitUntilCompleted];
            const auto st = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            const bool good = proc(static_cast<float*>(rgb[set].contents), static_cast<const float*>(mot[set].contents),
                                   static_cast<const float*>(dep[set].contents), int32_t(nw), int32_t(nh), reset ? 1 : 0) == 0;
            std::lock_guard l{mu};
            work_ns += clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - st;
            ++work_runs;
            worker_ok = good;
            if (good) { ready_set = set; ready_frame = fr; }
            busy = false;
            cv.notify_all();
        };
        if (mode == 2) work();
        else dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{ work(); });
    };
    if (stage) { kick(s); last_set = s; }
    if (mode == 2) {
        std::lock_guard l{mu};
        r = ready_set; rf = ready_frame; ready_set = -1;
    }
    wait_ns += clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0;
    // 4. A new result -> change and its blurred part.
    if (r >= 0) {
        id<MTLComputeCommandEncoder> e = [cmdbuf computeCommandEncoder];
        [e setBuffer:rgb[r] offset:0 atIndex:0]; [e setBuffer:rin[r] offset:0 atIndex:1];
        [e setTexture:dtex atIndex:0]; [e setBytes:area length:16 atIndex:2];
        Dispatch(e, pdelta, cw, ch);
        const int dx[2] = {1, 0}, dy[2] = {0, 1};
        [e setTexture:dtex atIndex:0]; [e setTexture:ttex atIndex:1]; [e setBytes:dx length:8 atIndex:0];
        Dispatch(e, pblur, cw, ch);
        [e setTexture:ttex atIndex:0]; [e setTexture:ltex atIndex:1]; [e setBytes:dy length:8 atIndex:0];
        Dispatch(e, pblur, cw, ch);
        [e endEncoding];
        have_delta = true;
        delta_frame = rf;
    }
    // 5. Apply onto the shown frame.
    Inputs out = in;
    id<MTLTexture> src = in.color, motion = in.motion;
    uint64_t shown = frame;
    if (mode == 0) {
        if (!have_prev) goto done;
        src = raw[f ^ 1]; motion = motq[f ^ 1]; shown = frame - 1;
        out.depth = depq[f ^ 1]; out.motion = motq[f ^ 1];
        out.jx = prev_jx; out.jy = prev_jy; out.reset = prev_reset;
    }
    if (have_delta && worker_ok) {
        struct { uint32_t area[4]; float colour, detail, age, pad; } p{{cw, ch, cx, cy}, L::comp_colour, L::comp_detail,
                                                                        float(shown > delta_frame ? shown - delta_frame : 0), 0};
        id<MTLBlitCommandEncoder> b = [cmdbuf blitCommandEncoder];
        [b copyFromTexture:src toTexture:outq];
        [b endEncoding];
        id<MTLComputeCommandEncoder> e = [cmdbuf computeCommandEncoder];
        [e setTexture:src atIndex:0]; [e setTexture:motion atIndex:1]; [e setTexture:dtex atIndex:2];
        [e setTexture:ltex atIndex:3]; [e setTexture:outq atIndex:4]; [e setBytes:&p length:sizeof(p) atIndex:0];
        Dispatch(e, papply, cw, ch);
        [e endEncoding];
        out.color = outq;
    } else if (mode == 0) {
        out.color = src; // frame N-1 as rendered (no result yet)
    }
done:
    prev_jx = in.jx; prev_jy = in.jy; prev_reset = in.reset;
    have_prev = true;
    ++frame;
    if (++stat_frames == 60) {
        L::wait_ms = float(double(wait_ns) / 1e6 / 60.0);
        L::network_ms = work_runs ? float(double(work_ns) / 1e6 / double(work_runs)) : 0.0f;
        L::network_rate = float(work_runs) / 60.0f;
        static int prints;
        if (++prints % 5 == 0)
            std::printf("Neural: mode %d model %d: render thread waits %.1f ms, network %.1f ms, on %.0f%% of frames\n",
                        mode, L::model.load(), L::wait_ms.load(), L::network_ms.load(), L::network_rate.load() * 100);
        wait_ns = work_ns = work_runs = 0; stat_frames = 0;
    }
    return out;
}
} // namespace Neural

} // namespace

bool Supported() {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    return device && [MTLFXTemporalScalerDescriptor supportsDevice:device];
}

void Release() {
    scaler = nil;
}

bool Encode(const Frame& f) {
    static bool no_export, no_textures, no_scaler, usage_warned, encoded_once;
    if (!Export(f)) {
        LogOnce(no_export, "vkExportMetalObjectsEXT unavailable (VK_EXT_metal_objects)");
        return false;
    }
    @autoreleasepool {
        id<MTLTexture> color = TextureOf(f, f.color);
        id<MTLTexture> depth = TextureOf(f, f.depth);
        id<MTLTexture> motion = TextureOf(f, f.motion);
        id<MTLTexture> output = TextureOf(f, f.output);
        id<MTLCommandQueue> queue = QueueOf(f);
        if (!color || !depth || !motion || !output || !queue) {
            LogOnce(no_textures, "could not get the Metal textures or queue behind the Vulkan objects");
            return false;
        }
        const MTLPixelFormat formats[4] = {color.pixelFormat, depth.pixelFormat, motion.pixelFormat,
                                           output.pixelFormat};
        const uint32_t size[4] = {f.width, f.height, f.out_width, f.out_height};
        bool same = scaler != nil && scaler_hdr == f.hdr;
        for (int i = 0; same && i < 4; ++i) {
            same = formats[i] == scaler_formats[i] && size[i] == scaler_size[i];
        }
        if (!same) {
            scaler = nil;
            MTLFXTemporalScalerDescriptor* d = [[MTLFXTemporalScalerDescriptor alloc] init];
            d.colorTextureFormat = formats[0];
            d.depthTextureFormat = formats[1];
            d.motionTextureFormat = formats[2];
            d.outputTextureFormat = formats[3];
            d.inputWidth = f.width;
            d.inputHeight = f.height;
            d.outputWidth = f.out_width;
            d.outputHeight = f.out_height;
            d.autoExposureEnabled = f.hdr;
            scaler = [d newTemporalScalerWithDevice:queue.device];
            if (!scaler) {
                std::printf("MetalFX: scaler creation failed (color %lu depth %lu motion %lu output "
                            "%lu, %ux%u -> %ux%u)\n",
                            (unsigned long)formats[0], (unsigned long)formats[1],
                            (unsigned long)formats[2], (unsigned long)formats[3], f.width, f.height,
                            f.out_width, f.out_height);
                LogOnce(no_scaler, "temporal scaler unavailable for these inputs");
                return false;
            }
            scaler_hdr = f.hdr;
            for (int i = 0; i < 4; ++i) {
                scaler_formats[i] = formats[i];
                scaler_size[i] = size[i];
            }
            std::printf("MetalFX: temporal scaler %ux%u -> %ux%u (color %lu depth %lu motion %lu output %lu)\n",
                        f.width, f.height, f.out_width, f.out_height, (unsigned long)formats[0],
                        (unsigned long)formats[1], (unsigned long)formats[2], (unsigned long)formats[3]);
        }
        if (!usage_warned && ((color.usage & scaler.colorTextureUsage) != scaler.colorTextureUsage ||
                              (output.usage & scaler.outputTextureUsage) != scaler.outputTextureUsage ||
                              (depth.usage & scaler.depthTextureUsage) != scaler.depthTextureUsage ||
                              (motion.usage & scaler.motionTextureUsage) != scaler.motionTextureUsage)) {
            usage_warned = true;
            std::printf("MetalFX: texture usage short of the scaler's (color %lu/%lu, depth %lu/%lu, "
                        "motion %lu/%lu, output %lu/%lu)\n",
                        (unsigned long)color.usage, (unsigned long)scaler.colorTextureUsage,
                        (unsigned long)depth.usage, (unsigned long)scaler.depthTextureUsage,
                        (unsigned long)motion.usage, (unsigned long)scaler.motionTextureUsage,
                        (unsigned long)output.usage, (unsigned long)scaler.outputTextureUsage);
        }
        id<MTLCommandBuffer> cmdbuf = [queue commandBuffer];
        cmdbuf.label = @"tlg MetalFX";
        float jx = f.jitter_x, jy = f.jitter_y;
        bool reset = f.reset;
        if (Neural::Enabled() && Neural::Load(queue.device)) {
            const auto in = Neural::Stage(queue, cmdbuf, {color, depth, motion, jx, jy, reset}, f.width, f.height,
                                          scaler.colorTextureUsage);
            color = in.color; depth = in.depth; motion = in.motion; jx = in.jx; jy = in.jy; reset = in.reset;
        }
        scaler.colorTexture = color;
        scaler.depthTexture = depth;
        scaler.motionTexture = motion;
        scaler.outputTexture = output;
        scaler.inputContentWidth = f.width;
        scaler.inputContentHeight = f.height;
        scaler.jitterOffsetX = jx;
        scaler.jitterOffsetY = jy;
        scaler.motionVectorScaleX = f.motion_scale_x;
        scaler.motionVectorScaleY = f.motion_scale_y;
        scaler.reset = reset;
        scaler.depthReversed = f.depth_reversed;
        [scaler encodeToCommandBuffer:cmdbuf];
        static const bool timing = [] {
            const char* env = std::getenv("TLG_METALFX_TIMING");
            return env && *env == '1';
        }();
        if (timing) {
            [cmdbuf addCompletedHandler:^(id<MTLCommandBuffer> done) {
                const double s = done.GPUEndTime - done.GPUStartTime;
                if (s > 0 && s < 0.1) {
                    timed_ns += uint64_t(s * 1e9);
                    if (++timed_frames == 300) {
                        std::printf("MetalFX: GPU %.3f ms a frame (300 frames)\n", double(timed_ns.load()) / 300e6);
                        timed_ns = 0;
                        timed_frames = 0;
                    }
                }
            }];
        }
        [cmdbuf commit];
        if (!encoded_once) {
            encoded_once = true;
            std::printf("MetalFX: first frame encoded\n");
        }
    }
    return true;
}

} // namespace TlgMetalFx
