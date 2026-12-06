// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <chrono>
#include <map>
#include <string>
#include <utility>
#include <pthread.h>
#ifdef __APPLE__
#include <mach/mach.h>
#endif
#ifndef _WIN32
#include <sys/resource.h>
#endif
#include <time.h>
#include "tlg_copy.h"
#include "common/cpu_relax.h"
#include "tlg_toggles.h"
#include <cstdio>
#include <boost/preprocessor/stringize.hpp>

#include "common/assert.h"
#include "common/backports.h"
#include "common/debug.h"
#include "common/polyfill_thread.h"
#include "common/thread.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/libraries/kernel/process.h"
#include "core/libraries/videoout/driver.h"
#include "core/memory.h"
#include "core/platform.h"
#include "video_core/amdgpu/liverpool.h"
#include "tlg_write_log.h"
#include "video_core/amdgpu/pm4_cmds.h"
#include "video_core/renderdoc.h"
#include "video_core/renderer_vulkan/vk_frame_record.h"
#include "video_core/renderer_vulkan/vk_gpu_profiler.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"

namespace Vulkan { extern bool g_fence_kind_compute; }
namespace Vulkan { extern u64 g_chain_seen_ns, g_chain_run_ns; }
namespace AmdGpu {

// tlg: TLG_GFX_UNORDERED=1 (experiment): compute dispatches of the graphics queue that follow each
// other with only register packets between them take no buffer hazard barriers (as the compute queue,
// Rasterizer::AcbUnordered); any other packet (a draw, an event, a wait, a copy) starts a new run.
// TLG_GFX_RUNS=1: how long those runs are, every 5 s.
static bool GfxUnordered() {
    static const bool on = [] {
        const char* v = std::getenv("TLG_GFX_UNORDERED");
        return v && *v == '1';
    }();
    return on;
}
static bool gfx_sync_pending = true;
static void GfxRunPacket(bool dispatch) {
    static const bool log = [] {
        const char* v = std::getenv("TLG_GFX_RUNS");
        return v && *v == '1';
    }();
    static u32 run = 0;
    static u64 dispatches = 0, runs = 0, hist[6] = {};
    static auto last = std::chrono::steady_clock::now();
    if (dispatch) {
        ++run;
        ++dispatches;
    } else if (run) {
        ++runs;
        hist[run == 1 ? 0 : run == 2 ? 1 : run <= 4 ? 2 : run <= 8 ? 3 : run <= 16 ? 4 : 5]++;
        run = 0;
    }
    if (!log) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - last > std::chrono::seconds(5)) {
        last = now;
        std::printf("GFX dispatch runs (5 s): %llu dispatches in %llu runs; lengths 1:%llu 2:%llu "
                    "3-4:%llu 5-8:%llu 9-16:%llu 17+:%llu\n",
                    (unsigned long long)dispatches, (unsigned long long)runs,
                    (unsigned long long)hist[0], (unsigned long long)hist[1],
                    (unsigned long long)hist[2], (unsigned long long)hist[3],
                    (unsigned long long)hist[4], (unsigned long long)hist[5]);
        dispatches = runs = 0;
        std::memset(hist, 0, sizeof(hist));
    }
}
static u32 GfxDispatchFlags() {
    GfxRunPacket(true);
    if (!GfxUnordered()) {
        return 0;
    }
    const u32 flags = 1u | (gfx_sync_pending ? 2u : 0u);
    gfx_sync_pending = false;
    return flags;
}

static const char* dcb_task_name{"DCB_TASK"};
static const char* ccb_task_name{"CCB_TASK"};

#define MAX_NAMES 56
static_assert(Liverpool::NumComputeRings <= MAX_NAMES);

#define NAME_NUM(z, n, name) BOOST_PP_STRINGIZE(name) BOOST_PP_STRINGIZE(n),
#define NAME_ARRAY(name, num) {BOOST_PP_REPEAT(num, NAME_NUM, name)}

static const char* acb_task_name[] = NAME_ARRAY(ACB_TASK, MAX_NAMES);

#define YIELD(name)                                                                                \
    FIBER_EXIT;                                                                                    \
    co_yield {};                                                                                   \
    FIBER_ENTER(name);

#define YIELD_CE() YIELD(ccb_task_name)
#define YIELD_GFX() YIELD(dcb_task_name)
#define YIELD_ASC(id) YIELD(acb_task_name[id])

#define RESUME(task, name)                                                                         \
    FIBER_EXIT;                                                                                    \
    task.handle.resume();                                                                          \
    FIBER_ENTER(name);

#define RESUME_CE(task) RESUME(task, ccb_task_name)
#define RESUME_GFX(task) RESUME(task, dcb_task_name)
#define RESUME_ASC(task, id) RESUME(task, acb_task_name[id])

std::array<u8, 48_KB> Liverpool::ConstantEngine::constants_heap;

static std::span<const u32> NextPacket(std::span<const u32> span, size_t offset) {
    if (offset > span.size()) {
        LOG_ERROR(
            Lib_GnmDriver,
            ": packet length exceeds remaining submission size. Packet dword count={}, remaining "
            "submission dwords={}",
            offset, span.size());
        // Return empty subspan so check for next packet bails out
        return {};
    }

    return span.subspan(offset);
}

Liverpool::Liverpool() : guest_markers_enabled{EmulatorSettings.IsVkGuestMarkersEnabled()} {
    num_counter_pairs = Libraries::Kernel::sceKernelIsNeoMode() ? 16 : 8;
    process_thread = std::jthread{std::bind_front(&Liverpool::Process, this)};
}

Liverpool::~Liverpool() {
    process_thread.request_stop();
    process_thread.join();
}

void Liverpool::ProcessCommands() {
    // Process incoming commands with high priority
    bool drained = false;
    while (num_commands) {
        Command command{};
        {
            std::scoped_lock lk{submit_mutex};
            command = std::move(command_queue.front());
            command_queue.pop();
            --num_commands;
        }
        // tlg: a readback runs in order on the draw recording thread; anything else touches the
        // caches from this thread, so the pipe is drained first (which also runs the readbacks
        // handed over before it: the order between the two kinds holds).
        if (command.in_order && rasterizer && rasterizer->RunCommandInOrder(std::move(command.func))) {
            continue;
        }
        if (!drained && rasterizer) {
            rasterizer->DrainDrawPipe(Vulkan::DrawPipe::ReasonCommands);
            drained = true;
        }
        command.func();
    }
}

void Liverpool::Process(std::stop_token stoken) {
    Common::SetCurrentThreadName("shadPS4:GpuCommandProcessor");
#if defined(__APPLE__)
    // macOS: no per-thread CPU clock ids; the GPU thread's times come from Mach below.
#elif !defined(_WIN32)
    if (clockid_t clock; pthread_getcpuclockid(pthread_self(), &clock) == 0) {
        TlgStats::gpu_thread_clock.store(static_cast<int>(clock));
    }
#else
    TlgStats::gpu_thread_id.store(GetCurrentThreadId());
#endif
    gpu_id = std::this_thread::get_id();
#if defined(__linux__) || defined(_WIN32) || defined(__APPLE__)
    gpu_tid = gettid();
#endif

    while (!stoken.stop_requested()) {
        {
            const auto idle_start = std::chrono::steady_clock::now();
            std::unique_lock lk{submit_mutex};
            Common::CondvarWait(submit_cv, lk, stoken,
                                [this] { return num_commands || num_submits || submit_done; });
            TlgStats::gpu_idle_ns.fetch_add(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - idle_start).count(),
                std::memory_order_relaxed);
        }
        if (stoken.stop_requested()) {
            break;
        }

        VideoCore::StartCapture();

        curr_qid = -1;

        while (num_submits || num_commands) {
            ProcessCommands();

            curr_qid = (curr_qid + 1) % num_mapped_queues;

            auto& queue = mapped_queues[curr_qid];

            Task::Handle task{};
            {
                std::scoped_lock lock{queue.m_access};
                if (queue.submits.empty()) {
                    continue;
                }
                task = queue.submits.front();
            }
            task.resume();

            if (task.done()) {
                task.destroy();

                std::scoped_lock lock{queue.m_access};
                queue.submits.pop();

                if (curr_qid != GfxQueueId) {
                    asc_submits.fetch_sub(1, std::memory_order_relaxed);
                }
                --num_submits;
                std::scoped_lock lock2{submit_mutex};
                submit_cv.notify_all();
            }
        }

        if (submit_done) {
            // tlg: the flag is taken with its sequence number under the lock, before the flush:
            // cleared afterwards, a SubmitDone arriving during the flush was lost and the
            // guest's submission lock (which waits for its number) never released.
            {
                std::scoped_lock lk{submit_mutex};
                submit_dones_handled.store(submit_done_seq, std::memory_order_release);
                submit_done = false;
            }
            VideoCore::EndCapture();
            if (rasterizer) {
                rasterizer->OnSubmit();
                rasterizer->Flush();
            }
        }

        // tlg: the guest takes GPU idle (sceGnmSubmitDone) as its work being done and frees
        // the objects that hold its fence labels. The labels must be written before: the draw
        // recording thread and the fences it deferred to the Vulkan recording thread
        // (RecorderFences). Else a late fence write lands in freed memory (a corrupted guest
        // heap free list after minutes of play).
        // The same holds when sceGnmSubmitDone finds the GPU idle and does not block at all:
        // decoded (num_submits 0) is not done until then (work_retired).
        if (rasterizer) {
            // tlg: TLG_LAZY_RETIRE=1: while the draw recording thread still works through this
            // submission's draws, a new submission (or command) is taken up at once instead of
            // after the drain; the GPU only counts as idle (retired) once the pipe ran dry with
            // nothing new queued. The drain made the command thread wait for the recorder each
            // time it caught up with the game (~12% of its time where the CPU is the limit).
            static const bool lazy_retire = [] {
                const char* env = std::getenv("TLG_LAZY_RETIRE");
                return env && *env == '1';
            }();
            if (lazy_retire) {
                bool more = false;
                for (u32 spins = 0; !rasterizer->DrawPipeIdle(); ++spins) {
                    if (num_submits.load(std::memory_order_relaxed) || num_commands) {
                        more = true;
                        break;
                    }
                    if (spins < 2048) {
                        Common::CpuRelax();
                    } else {
                        std::this_thread::sleep_for(std::chrono::microseconds(20));
                    }
                }
                if (more) {
                    continue;
                }
            }
            rasterizer->DrainDrawPipe(Vulkan::DrawPipe::ReasonSubmissionEnd);
            rasterizer->WaitDeferredSignals();
        }
        {
            std::scoped_lock lk{submit_mutex};
            if (num_submits == 0) {
                work_retired = true;
            }
        }
        Platform::IrqC::Instance()->Signal(Platform::InterruptId::GpuIdle);
    }
}

namespace {
/// tlg: packets the GPU command thread handles while the draw recording thread may still
/// work on earlier draws (register state, draws it hands over, nested buffers). Every other
/// packet first waits for that thread to run dry (Rasterizer::DrainDrawPipe).
bool PipelinedOpcode(PM4ItOpcode opcode) {
    switch (opcode) {
    case PM4ItOpcode::Nop:
    case PM4ItOpcode::ContextControl:
    case PM4ItOpcode::ClearState:
    case PM4ItOpcode::SetConfigReg:
    case PM4ItOpcode::SetContextReg:
    case PM4ItOpcode::SetShReg:
    case PM4ItOpcode::SetUconfigReg:
    case PM4ItOpcode::IndexType:
    case PM4ItOpcode::NumInstances:
    case PM4ItOpcode::IndexBase:
    case PM4ItOpcode::IndexBufferSize:
    case PM4ItOpcode::SetBase:
    case PM4ItOpcode::DrawIndex2:
    case PM4ItOpcode::DrawIndexOffset2:
    case PM4ItOpcode::DrawIndexAuto:
    case PM4ItOpcode::IndirectBuffer:
    case PM4ItOpcode::AcquireMem:
    case PM4ItOpcode::PfpSyncMe:
    case PM4ItOpcode::IncrementDeCounter:
    case PM4ItOpcode::WaitOnCeCounter:
    case PM4ItOpcode::EventWrite:     // occlusion results only, no rasterizer state
    case PM4ItOpcode::EventWriteEop:  // runs in order on the recording thread (RunInOrder)
    case PM4ItOpcode::EventWriteEos:
    case PM4ItOpcode::WaitRegMem:     // waits for the recording thread only while unmet
    case PM4ItOpcode::DispatchDirect: // handed over like draws (PipelinedDispatch)
    case PM4ItOpcode::DrawIndirect:   // likewise (PipelinedIndirectDraws; else drains itself)
    case PM4ItOpcode::DrawIndirectMulti:
    case PM4ItOpcode::DrawIndexIndirect:
    case PM4ItOpcode::DrawIndexIndirectMulti:
    case PM4ItOpcode::DrawIndexIndirectCountMulti:
    case PM4ItOpcode::DispatchIndirect:
    case PM4ItOpcode::WriteData:     // run in order on the recording thread (RunInOrder)
    case PM4ItOpcode::DmaData:
    case PM4ItOpcode::SetPredication: // not implemented (ignored): nothing to wait for. God of
                                      // War III sets it around most draws; draining for it was
                                      // ~60% of the GPU thread's time (15-30k drains/s).
        return true;
    default:
        return false;
    }
}
} // namespace

namespace {
void SignalEop(const PM4CmdEventWriteEop& eop) {
    eop.SignalFence(
        [](void* address, u64 data, u32 num_bytes) {
            auto* memory = Core::Memory::Instance();
            TlgWriteLog::Note(reinterpret_cast<u64>(address), &data, num_bytes, TlgWriteLog::Fence);
            if (!memory->TryWriteBacking(address, &data, num_bytes)) {
                memcpy(address, &data, num_bytes);
            }
        },
        [] { Platform::IrqC::Instance()->Signal(Platform::InterruptId::GfxEop); });
}

// tlg: end-of-pipe/-shader events run in order with the draws (Rasterizer::RunInOrder: on
// the draw recording thread when the draw pipeline is in use).
void RunEventWriteEop(Vulkan::Rasterizer& rasterizer, const u8* data) {
    const auto eop = *reinterpret_cast<const PM4CmdEventWriteEop*>(data);
    // tlg: TLG_EOP_FINISH=1 (diagnostic): the GPU finishes everything before each end-of-pipe
    // fence, so the guest never sees a fence before the GPU work behind it has run.
    static const bool eop_finish = [] {
        const char* env = std::getenv("TLG_EOP_FINISH");
        return env && env[0] == '1';
    }();
    if (eop_finish) {
        rasterizer.Finish();
    }
    rasterizer.ProcessDownloadImages();
    rasterizer.EagerCopyAtFence();
    // tlg: TLG_UNIFIED_MEMORY: written when the GPU has finished the work before it.
    std::array<Vulkan::Rasterizer::DeferredFenceWrite, 2> writes{};
    u32 num_writes = 0;
    eop.SignalFence(
        [&](void* address, u64 data, u32 num_bytes) {
            if (num_writes < writes.size()) {
                writes[num_writes++] = {reinterpret_cast<VAddr>(address), data, num_bytes};
            }
        },
        [] {});
    if (rasterizer.DeferUnifiedFence([eop] { SignalEop(eop); },
                                     std::span{writes.data(), num_writes})) {
        return;
    }
    // Guest memory copies on the copy threads precede the fence the guest sees.
    // TLG_ASYNC_FENCES=1 writes it once they are done instead of waiting for them; measured
    // slower (79 vs 83 FPS): the guest waits on these fences, and later fences stall it more
    // than the wait costs.
    static const bool async_fences = [] {
        const char* env = std::getenv("TLG_ASYNC_FENCES");
        return env && env[0] == '1';
    }();
    if (async_fences && !TlgToggle::Disabled(TlgToggle::AsyncFences)) {
        TlgCopy::AfterCopies([eop] { SignalEop(eop); });
    } else if (Vulkan::DrawPipe::OnStageB() && !TlgToggle::Disabled(TlgToggle::RecorderFences)) {
        // The draw recording thread does not wait: the Vulkan recording thread signals the
        // fence after the copies queued before it.
        rasterizer.SignalAfterHostCopies([eop] { SignalEop(eop); });
    } else {
        // Labels are written in order: not before the ones deferred to the recording thread.
        rasterizer.WaitHostCopies();
        rasterizer.WaitDeferredSignals();
        SignalEop(eop);
    }
}

void RunDmaData(Vulkan::Rasterizer& rasterizer, const u8* data) {
    const auto* dma_data = reinterpret_cast<const PM4DmaData*>(data);
    ASSERT(dma_data->command.das == 0);
    if (dma_data->src_sel == DmaDataSrc::Data && dma_data->dst_sel == DmaDataDst::Gds) {
        rasterizer.FillBuffer(dma_data->dst_addr_lo, dma_data->NumBytes(),
                               dma_data->data, true);
    } else if ((dma_data->src_sel == DmaDataSrc::Memory ||
                dma_data->src_sel == DmaDataSrc::MemoryUsingL2) &&
               dma_data->dst_sel == DmaDataDst::Gds) {
        rasterizer.CopyBuffer(dma_data->dst_addr_lo, dma_data->SrcAddress<VAddr>(),
                               dma_data->NumBytes(), true, false);
    } else if (dma_data->src_sel == DmaDataSrc::Data &&
               (dma_data->dst_sel == DmaDataDst::Memory ||
                dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
        rasterizer.FillBuffer(dma_data->DstAddress<VAddr>(), dma_data->NumBytes(),
                               dma_data->data, false);
    } else if (dma_data->src_sel == DmaDataSrc::Gds &&
               (dma_data->dst_sel == DmaDataDst::Memory ||
                dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
        rasterizer.CopyBuffer(dma_data->DstAddress<VAddr>(), dma_data->src_addr_lo,
                               dma_data->NumBytes(), false, true);
    } else if ((dma_data->src_sel == DmaDataSrc::Memory ||
                dma_data->src_sel == DmaDataSrc::MemoryUsingL2) &&
               (dma_data->dst_sel == DmaDataDst::Memory ||
                dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
        rasterizer.CopyBuffer(dma_data->DstAddress<VAddr>(),
                               dma_data->SrcAddress<VAddr>(), dma_data->NumBytes(),
                               false, false);
    } else {
        UNREACHABLE_MSG("WriteData src_sel = {}, dst_sel = {}", u32(dma_data->src_sel),
                        u32(dma_data->dst_sel));
    }
}

void RunIssTemporalMarker(Vulkan::Rasterizer& rasterizer, const u8* data) {
    rasterizer.OnIssTemporalMarker(reinterpret_cast<const u32*>(data));
}

void SignalFlip(Vulkan::Rasterizer& rasterizer, const u8*) {
    Liverpool::tlg_flip_indirect_tick.store(Liverpool::tlg_last_indirect_tick.load(std::memory_order_relaxed),
                                            std::memory_order_relaxed);
    {
        const u64 n = Liverpool::tlg_flips_recorded.load(std::memory_order_relaxed) + 1;
        Liverpool::tlg_flip_ticks[n & 7].store(rasterizer.MainTick(), std::memory_order_relaxed);
        Liverpool::tlg_flips_recorded.store(n, std::memory_order_release);
    }
    rasterizer.WaitDeferredSignals();
    rasterizer.LogFrameDraws();
    // TLG_GPU_PROFILE: frames end at flips when no upscaler finds the display pass.
    if (auto* profiler = Vulkan::GpuProfiler::Get()) {
        profiler->BeginFrame(true);
    }
    Platform::IrqC::Instance()->Signal(Platform::InterruptId::GfxFlip);
}

void RunWriteData(Vulkan::Rasterizer& rasterizer, const u8* data) {
    const auto* header = reinterpret_cast<const PM4Header*>(data);
    const auto* write_data = reinterpret_cast<const PM4CmdWriteData*>(data);
    // Copies deferred to the recording thread, and fences deferred to it (RecorderFences),
    // precede writes the guest sees.
    rasterizer.WaitHostCopies();
    rasterizer.WaitDeferredSignals();
    TlgWriteLog::Note(write_data->Address<u64>(), write_data->data,
                     (header->type3.count.Value() - 2) * sizeof(u32), TlgWriteLog::WriteData);
    std::memcpy(write_data->Address<u64*>(), write_data->data,
                (header->type3.count.Value() - 2) * sizeof(u32));
}

/// tlg: compute queue packets that need no drain of the draw pipe when PipelinedCompute is on:
/// register state, nested buffers, dispatches (handed over like the graphics queue's), and the
/// fences and memory writes that run in order on the draw recording thread (RunInOrder).
bool PipelinedComputeOpcode(PM4ItOpcode opcode) {
    switch (opcode) {
    case PM4ItOpcode::Nop:
    case PM4ItOpcode::IndirectBuffer:
    case PM4ItOpcode::AcquireMem:
    case PM4ItOpcode::SetShReg:
    case PM4ItOpcode::SetQueueReg:
    case PM4ItOpcode::DispatchDirect:
    case PM4ItOpcode::DispatchIndirect:
    case PM4ItOpcode::WriteData:
    case PM4ItOpcode::DmaData:
    case PM4ItOpcode::ReleaseMem:
    case PM4ItOpcode::EventWrite:
    case PM4ItOpcode::WaitRegMem: // waits for the recording thread only while unmet
        return true;
    default:
        return false;
    }
}

struct ComputeReleaseMem {
    u32 packet[sizeof(PM4CmdReleaseMem) / sizeof(u32)];
    u32 pipe_id;
    u32 main_routed; ///< tlg: TLG_ACB_MAIN_VQIDS: its queue runs on the main queue
    u64 seen_ns; ///< tlg (TLG_CHAIN_LOG): when the GPU command thread reached the packet
};

// tlg: a compute queue's end-of-pipe fence, after the draws and dispatches handed over before it.
void RunComputeReleaseMem(Vulkan::Rasterizer& rasterizer, const u8* data) {
    const auto& task = *reinterpret_cast<const ComputeReleaseMem*>(data);
    Vulkan::g_chain_seen_ns = task.seen_ns;
    Vulkan::g_chain_run_ns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    rasterizer.WaitHostCopies();
    rasterizer.WaitDeferredSignals();
    rasterizer.ProcessDownloadImages();
    rasterizer.EagerCopyAtFence();
    // tlg: TLG_UNIFIED_MEMORY: a compute queue's fence (and its interrupt) too is written when the GPU
    // has finished the work before it, as the graphics ones (RunEventWriteEop). ISS reads its
    // particle survivor counts after this fence of the particle chain: written early, the counts
    // were still being computed and over half of the particle systems never drew (smoke-shot
    // tutorial: 135 against 310 indirect particle draws a second). Opt-in (TLG_UNIFIED_COMPUTE_FENCES=1)
    // until rect lists stop going through MoltenVK's tessellation: with every particle system alive,
    // the burning building issues ~120 indirect particle draws a frame (21 FPS) and lost the device.
    // On by default since the compute queue runs unordered (TLG_ACB_UNORDERED): the extra particle
    // work no longer costs much (truck 36 -> 47 FPS together). TLG_UNIFIED_COMPUTE_FENCES=0: as before.
    static const bool defer_compute = [] {
        const char* env = std::getenv("TLG_UNIFIED_COMPUTE_FENCES");
        return !(env && *env == '0');
    }();
    const auto* release_mem = reinterpret_cast<const PM4CmdReleaseMem*>(task.packet);
    Vulkan::g_fence_kind_compute = !task.main_routed;
    struct ResetKind { ~ResetKind() { Vulkan::g_fence_kind_compute = false; } } reset_kind;
    if (defer_compute && release_mem->data_sel.Value() != DataSelect::GdsMemStore &&
        rasterizer.DeferUnifiedFence([task] {
            reinterpret_cast<const PM4CmdReleaseMem*>(task.packet)->SignalFence(
                [pipe_id = task.pipe_id] {
                    Platform::IrqC::Instance()->Signal(static_cast<Platform::InterruptId>(pipe_id));
                },
                [](VAddr, u16, u16) {});
        })) {
        return;
    }
    reinterpret_cast<const PM4CmdReleaseMem*>(task.packet)->SignalFence(
        [pipe_id = task.pipe_id] {
            Platform::IrqC::Instance()->Signal(static_cast<Platform::InterruptId>(pipe_id));
        },
        [&rasterizer](VAddr dst, u16 gds_index, u16 num_dwords) {
            rasterizer.CopyBuffer(dst, gds_index, num_dwords * sizeof(u32), false, true);
        });
}

// tlg: TLG_OCCLUSION_MODE=4: a ZPASS_DONE dump, counted by Vulkan occlusion queries.
struct OcclusionDumpTask {
    VAddr address;
    u32 num_pairs;
};

// tlg: TLG_ACB_QUEUE: the compute queue's next work runs after what the main scheduler has so far.
void RunAcbAfterMainWork(Vulkan::Rasterizer& rasterizer, const u8*) {
    rasterizer.AcbAfterMainWork();
}

// tlg: a compute queue's DMA: GDS fills and GDS-to-memory copies on its own queue when it has one.
void RunAcbDmaData(Vulkan::Rasterizer& rasterizer, const u8* data) {
    const auto* dma_data = reinterpret_cast<const PM4DmaData*>(data);
    if (dma_data->src_sel == DmaDataSrc::Data && dma_data->dst_sel == DmaDataDst::Gds &&
        rasterizer.AcbFillGds(dma_data->dst_addr_lo, dma_data->NumBytes(), dma_data->data)) {
        return;
    }
    if (dma_data->src_sel == DmaDataSrc::Gds &&
        (dma_data->dst_sel == DmaDataDst::Memory || dma_data->dst_sel == DmaDataDst::MemoryUsingL2) &&
        rasterizer.AcbCopyGds(dma_data->DstAddress<VAddr>(), dma_data->src_addr_lo, dma_data->NumBytes())) {
        return;
    }
    if ((dma_data->src_sel == DmaDataSrc::Memory || dma_data->src_sel == DmaDataSrc::MemoryUsingL2) &&
        (dma_data->dst_sel == DmaDataDst::Memory || dma_data->dst_sel == DmaDataDst::MemoryUsingL2) &&
        rasterizer.AcbCopyMemory(dma_data->DstAddress<VAddr>(), dma_data->SrcAddress<VAddr>(),
                                 dma_data->NumBytes())) {
        return;
    }
    static const bool log = std::getenv("TLG_ACB_PACKETS") != nullptr;
    if (log) {
        static std::atomic<u64> count{0};
        if ((count.fetch_add(1) & 127) == 0) {
            std::printf("ACB DMA on the main queue (every 128th): src %u dst %u, %u bytes\n",
                        u32(dma_data->src_sel), u32(dma_data->dst_sel), dma_data->NumBytes());
        }
    }
    rasterizer.AcbFlushCopies();
    RunDmaData(rasterizer, data);
    rasterizer.AcbAfterMainWork();
}

void RunOcclusionDump(Vulkan::Rasterizer& rasterizer, const u8* data) {
    OcclusionDumpTask task;
    std::memcpy(&task, data, sizeof(task));
    rasterizer.OcclusionDump(task.address, task.num_pairs);
}

void RunEventWriteEos(Vulkan::Rasterizer& rasterizer, const u8* data) {
    const auto& event_eos = *reinterpret_cast<const PM4CmdEventWriteEos*>(data);
    // Copies deferred to the recording thread precede writes the guest sees.
    rasterizer.WaitHostCopies();
    rasterizer.WaitDeferredSignals();
    rasterizer.ProcessDownloadImages();
    const auto write_eos = [](void* address, u64 value, u32 num_bytes) {
        auto* memory = Core::Memory::Instance();
        TlgWriteLog::Note(reinterpret_cast<u64>(address), &value, num_bytes, TlgWriteLog::Fence);
        if (!memory->TryWriteBacking(address, &value, num_bytes)) {
            memcpy(address, &value, num_bytes);
        }
    };
    // tlg: TLG_UNIFIED_MEMORY: written when the GPU has finished the work before it.
    std::array<Vulkan::Rasterizer::DeferredFenceWrite, 2> writes{};
    u32 num_writes = 0;
    if (event_eos.command != PM4CmdEventWriteEos::Command::GdsStore) {
        event_eos.SignalFence([&](void* address, u64 data, u32 num_bytes) {
            if (num_writes < writes.size()) {
                writes[num_writes++] = {reinterpret_cast<VAddr>(address), data, num_bytes};
            }
        });
    }
    if (event_eos.command != PM4CmdEventWriteEos::Command::GdsStore &&
        rasterizer.DeferUnifiedFence([eos = event_eos, write_eos] { eos.SignalFence(write_eos); },
                                     std::span{writes.data(), num_writes})) {
        return;
    }
    event_eos.SignalFence(write_eos);
    if (event_eos.command == PM4CmdEventWriteEos::Command::GdsStore) {
        ASSERT(event_eos.size == 1);
        rasterizer.Finish();
        const u32 value = rasterizer.ReadDataFromGds(event_eos.gds_index);
        *event_eos.Address() = value;
    }
}
} // namespace

void Liverpool::NotePendingFences(const auto& event) {
    const u64 position = rasterizer->DrawPipeHead();
    while (!pending_fences.empty() && rasterizer->DrawPipeReached(pending_fences.front().position)) {
        pending_fences.pop_front();
    }
    constexpr bool is_eop = requires { event.SignalFence([](void*, u64, u32) {}, [] {}); };
    const auto note = [&](void* address, u64 data, u32 num_bytes) {
        TlgWriteLog::NoteIntent(reinterpret_cast<u64>(address), &data, num_bytes,
                               is_eop ? TlgWriteLog::FenceIntent : TlgWriteLog::EosIntent);
        pending_fences.push_back({reinterpret_cast<VAddr>(address), data, num_bytes, position});
        rasterizer->NotePendingGpuWrite(reinterpret_cast<VAddr>(address), num_bytes);
    };
    if constexpr (requires { event.SignalFence(note, [] {}); }) {
        event.SignalFence(note, [] {});
    } else {
        event.SignalFence(note);
    }
}

void Liverpool::NotePendingWrite(const PM4CmdWriteData& write_data, u32 num_bytes) {
    if (num_bytes > sizeof(u64)) {
        return; // labels are small; larger writes are not waited on
    }
    u64 data = 0;
    std::memcpy(&data, write_data.data, num_bytes);
    pending_fences.push_back(
        {write_data.Address<VAddr>(), data, num_bytes, rasterizer->DrawPipeHead()});
}

void Liverpool::NoteOcclusionDump(VAddr address, u32 num_pairs) {
    const VAddr results = address & ~VAddr{15};
    const u32 size = std::clamp<u32>(num_pairs, 1, 16) * 2 * sizeof(u64);
    // A query begun again at these results: not known until its end dump.
    for (auto& r : occlusion_results) {
        if (r.size && results < r.address + r.size && r.address < results + size) {
            r = {};
        }
    }
    if (address % 16 == sizeof(u64)) {
        occlusion_results[next_occlusion_result] = {results, size};
        next_occlusion_result = (next_occlusion_result + 1) % occlusion_results.size();
    }
}

bool Liverpool::KnownOcclusionValue(VAddr address, u32& value) const {
    for (const auto& r : occlusion_results) {
        if (!r.size || address < r.address || address >= r.address + r.size) {
            continue;
        }
        switch ((address - r.address) % (2 * sizeof(u64)) / sizeof(u32)) {
        case 0: // begin counter, low half
            value = 0;
            return true;
        case 2: // end counter, low half: the samples, known once the GPU is done
            if (Common::Backports::OcclusionMode() == 5) {
                value = 0; // mode 5: always hidden
                return true;
            }
            return false;
        default: // high halves: valid bit
            value = 0x80000000U;
            return true;
        }
    }
    return false;
}

bool Liverpool::PendingFenceValue(VAddr address, u32& value, bool* from_compute) {
    for (auto it = pending_fences.rbegin(); it != pending_fences.rend(); ++it) {
        if (rasterizer->DrawPipeReached(it->position)) {
            break; // written already: memory holds it (or a later write)
        }
        if (address >= it->address && address + sizeof(u32) <= it->address + it->num_bytes) {
            u64 data = it->data;
            value = static_cast<u32>(data >> ((address - it->address) * 8));
            if (from_compute) {
                *from_compute = it->from_compute;
            }
            return true;
        }
    }
    return false;
}

Liverpool::Task Liverpool::ProcessCeUpdate(std::span<const u32> ccb) {
    FIBER_ENTER(ccb_task_name);

    while (!ccb.empty()) {
        ProcessCommands();

        const auto* header = reinterpret_cast<const PM4Header*>(ccb.data());
        const u32 type = header->type;
        if (type != 3) {
            // No other types of packets were spotted so far
            UNREACHABLE_MSG("Invalid PM4 type {}", type);
        }

        const PM4ItOpcode opcode = header->type3.opcode;
        const auto* it_body = reinterpret_cast<const u32*>(header) + 1;
        switch (opcode) {
        case PM4ItOpcode::Nop: {
            // const auto* nop = reinterpret_cast<const PM4CmdNop*>(header);
            break;
        }
        case PM4ItOpcode::WriteConstRam: {
            const auto* write_const = reinterpret_cast<const PM4WriteConstRam*>(header);
            memcpy(cblock.constants_heap.data() + write_const->Offset(), &write_const->data,
                   write_const->Size());
            break;
        }
        case PM4ItOpcode::DumpConstRam: {
            // tlg: earlier draws on the recording thread may still read constants here.
            if (rasterizer) {
                rasterizer->DrainDrawPipe(Vulkan::DrawPipe::ReasonConstRam);
            }
            const auto* dump_const = reinterpret_cast<const PM4DumpConstRam*>(header);
            memcpy(dump_const->Address<void*>(),
                   cblock.constants_heap.data() + dump_const->Offset(), dump_const->Size());
            break;
        }
        case PM4ItOpcode::IncrementCeCounter: {
            ++cblock.ce_count;
            break;
        }
        case PM4ItOpcode::WaitOnDeCounterDiff: {
            const auto diff = it_body[0];
            while ((cblock.de_count - cblock.ce_count) >= diff) {
                YIELD_CE();
            }
            break;
        }
        case PM4ItOpcode::IndirectBufferConst: {
            const auto* indirect_buffer = reinterpret_cast<const PM4CmdIndirectBuffer*>(header);
            auto task =
                ProcessCeUpdate({indirect_buffer->Address<const u32>(), indirect_buffer->ib_size});
            RESUME_CE(task);

            while (!task.handle.done()) {
                YIELD_CE();
                RESUME_CE(task);
            }
            // tlg: BP01 (shadPS4 #5258) free the finished nested task frame
            if (Common::Backports::On(Common::Backports::Id::IndirectFrameLeak)) {
                Common::Backports::Hit(Common::Backports::Id::IndirectFrameLeak);
                task.handle.destroy();
            }
            break;
        }
        default:
            const u32 count = header->type3.NumWords();
            UNREACHABLE_MSG("Unknown PM4 type 3 opcode {:#x} with count {}",
                            static_cast<u32>(opcode), count);
        }
        ccb = NextPacket(ccb, header->type3.NumWords() + 1);
    }

    FIBER_EXIT;
}

// tlg: graphics-register effects of a type-3 packet. The GPU thread and the draw-preparation
// workers both go through this function, and both fold every register-writing packet into a
// running checksum: equal checksums at a draw mean equal register files.
u64 Liverpool::HashRegisterPacket(u64 checksum, const u32* words, u32 count) {
    for (u32 i = 0; i < count; ++i) {
        checksum = (checksum ^ words[i]) * 0x9E3779B97F4A7C15ull;
        checksum ^= checksum >> 29;
    }
    return checksum;
}

void Liverpool::ApplyGraphicsRegisterPacket(Regs& regs, const PM4Header* header, u64& checksum,
                                             RegDirty* dirty) {
    const u32 count = header->type3.NumWords();
    const auto* payload = reinterpret_cast<const u32*>(header + 2);
    const auto mark = [&](u32 word, u32 words) {
        if (dirty) {
            dirty->Mark(word, words);
        }
    };
    const auto mark_field = [&](const auto& field) {
        if (dirty) {
            dirty->MarkField(regs, field);
        }
    };
    switch (header->type3.opcode) {
    case PM4ItOpcode::ClearState:
        regs.SetDefaults();
        if (dirty) {
            dirty->Clear();
            dirty->reset = true;
        }
        break;
    case PM4ItOpcode::SetConfigReg: {
        const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
        std::memcpy(&regs.reg_array[Regs::ConfigRegWordOffset + set_data->reg_offset], payload,
                    (count - 1) * sizeof(u32));
        mark(Regs::ConfigRegWordOffset + set_data->reg_offset, count - 1);
        break;
    }
    case PM4ItOpcode::SetContextReg: {
        const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
        std::memcpy(&regs.reg_array[Regs::ContextRegWordOffset + set_data->reg_offset], payload,
                    (count - 1) * sizeof(u32));
        mark(Regs::ContextRegWordOffset + set_data->reg_offset, count - 1);
        break;
    }
    case PM4ItOpcode::SetShReg: {
        const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
        // The compute program range goes to the queue's cs_state, not to regs.
        if (!(set_data->reg_offset >= 0x200 &&
              set_data->reg_offset <= (0x200 + sizeof(ComputeProgram) / 4))) {
            std::memcpy(&regs.reg_array[Regs::ShRegWordOffset + set_data->reg_offset], payload,
                        (count - 1) * sizeof(u32));
            mark(Regs::ShRegWordOffset + set_data->reg_offset, count - 1);
        }
        break;
    }
    case PM4ItOpcode::SetUconfigReg: {
        const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
        std::memcpy(&regs.reg_array[Regs::UconfigRegWordOffset + set_data->reg_offset], payload,
                    (count - 1) * sizeof(u32));
        mark(Regs::UconfigRegWordOffset + set_data->reg_offset, count - 1);
        break;
    }
    case PM4ItOpcode::IndexType:
        regs.index_buffer_type.raw = reinterpret_cast<const PM4CmdDrawIndexType*>(header)->raw;
        mark_field(regs.index_buffer_type);
        break;
    case PM4ItOpcode::DrawIndex2: {
        const auto* draw_index = reinterpret_cast<const PM4CmdDrawIndex2*>(header);
        regs.max_index_size = draw_index->max_size;
        regs.index_base_address.base_addr_lo = draw_index->index_base_lo;
        regs.index_base_address.base_addr_hi = draw_index->index_base_hi;
        regs.num_indices = draw_index->index_count;
        mark_field(regs.max_index_size);
        mark_field(regs.index_base_address);
        mark_field(regs.num_indices);
        regs.draw_initiator = draw_index->draw_initiator;
        mark_field(regs.draw_initiator);
        break;
    }
    case PM4ItOpcode::DrawIndexOffset2: {
        const auto* draw_index_off = reinterpret_cast<const PM4CmdDrawIndexOffset2*>(header);
        regs.max_index_size = draw_index_off->max_size;
        regs.num_indices = draw_index_off->index_count;
        regs.draw_initiator = draw_index_off->draw_initiator;
        mark_field(regs.max_index_size);
        mark_field(regs.num_indices);
        mark_field(regs.draw_initiator);
        break;
    }
    case PM4ItOpcode::DrawIndexAuto: {
        const auto* draw_index = reinterpret_cast<const PM4CmdDrawIndexAuto*>(header);
        mark_field(regs.num_indices);
        mark_field(regs.draw_initiator);
        regs.num_indices = draw_index->index_count;
        regs.draw_initiator = draw_index->draw_initiator;
        break;
    }
    case PM4ItOpcode::NumInstances:
        regs.num_instances.num_instances =
            reinterpret_cast<const PM4CmdDrawNumInstances*>(header)->num_instances;
        mark_field(regs.num_instances);
        break;
    case PM4ItOpcode::IndexBase: {
        const auto* index_base = reinterpret_cast<const PM4CmdDrawIndexBase*>(header);
        regs.index_base_address.base_addr_lo = index_base->addr_lo;
        regs.index_base_address.base_addr_hi = index_base->addr_hi;
        mark_field(regs.index_base_address);
        break;
    }
    case PM4ItOpcode::IndexBufferSize:
        regs.num_indices = reinterpret_cast<const PM4CmdDrawIndexBufferSize*>(header)->num_indices;
        mark_field(regs.num_indices);
        break;
    case PM4ItOpcode::EventWrite: {
        const auto* event = reinterpret_cast<const PM4CmdEventWrite*>(header);
        if (event->event_type.Value() != EventType::SoVgtStreamoutFlush) {
            return;
        }
        // TODO: handle proper synchronization, for now signal that update is done immediately
        regs.cp_strmout_cntl.offset_update_done = 1;
        mark_field(regs.cp_strmout_cntl);
        break;
    }
    default:
        return;
    }
    checksum = HashRegisterPacket(checksum, reinterpret_cast<const u32*>(header), count + 1);
}

// tlg: TLG_DCB_STATS=1 — structure of graphics command buffers (read-only scan, printed every
// 5 s): how many buffers, draws per buffer, state set before the first draw. Input for
// processing command buffers on several threads.
namespace {
struct DcbStats {
    u64 buffers[2]{}, with_draws[2]{}, draws[2]{}, dispatches[2]{}, max_draws[2]{};
    u64 clear_first[2]{}, ctx_before[2]{}, sh_before[2]{}, ibs[2]{}, dwords[2]{};
    u64 hist[2][6]{}; // draws per buffer: 0, 1-9, 10-99, 100-499, 500-1999, 2000+
    std::chrono::steady_clock::time_point window = std::chrono::steady_clock::now();
};
DcbStats g_dcb_stats;
int g_dcb_depth;

bool IsDrawOpcode(PM4ItOpcode op) {
    switch (op) {
    case PM4ItOpcode::DrawIndex2:
    case PM4ItOpcode::DrawIndexOffset2:
    case PM4ItOpcode::DrawIndexAuto:
    case PM4ItOpcode::DrawIndirect:
    case PM4ItOpcode::DrawIndirectMulti:
    case PM4ItOpcode::DrawIndexIndirect:
    case PM4ItOpcode::DrawIndexIndirectMulti:
    case PM4ItOpcode::DrawIndexIndirectCountMulti:
        return true;
    default:
        return false;
    }
}

void ScanDcb(std::span<const u32> dcb, int depth) {
    auto& st = g_dcb_stats;
    const int d = depth > 0 ? 1 : 0;
    u64 draws = 0, dispatches = 0, ctx = 0, sh = 0, ibs = 0;
    bool clear_first = false;
    st.dwords[d] += dcb.size();
    for (size_t at = 0; at < dcb.size();) {
        const auto* header = reinterpret_cast<const PM4Header*>(dcb.data() + at);
        if (header->type == 2) {
            ++at;
            continue;
        }
        if (header->type != 3) {
            break;
        }
        const PM4ItOpcode op = header->type3.opcode;
        if (IsDrawOpcode(op)) {
            ++draws;
        } else if (op == PM4ItOpcode::DispatchDirect || op == PM4ItOpcode::DispatchIndirect) {
            ++dispatches;
        } else if (op == PM4ItOpcode::IndirectBuffer) {
            ++ibs;
        } else if (draws == 0) {
            if (op == PM4ItOpcode::ClearState) {
                clear_first = true;
            } else if (op == PM4ItOpcode::SetContextReg) {
                ctx += header->type3.NumWords() - 1;
            } else if (op == PM4ItOpcode::SetShReg) {
                sh += header->type3.NumWords() - 1;
            }
        }
        at += header->type3.NumWords() + 1;
    }
    ++st.buffers[d];
    st.draws[d] += draws;
    st.dispatches[d] += dispatches;
    st.ibs[d] += ibs;
    st.max_draws[d] = std::max(st.max_draws[d], draws);
    if (draws) {
        ++st.with_draws[d];
        st.clear_first[d] += clear_first;
        st.ctx_before[d] += ctx;
        st.sh_before[d] += sh;
    }
    const int bucket = draws == 0 ? 0 : draws < 10 ? 1 : draws < 100 ? 2 : draws < 500 ? 3
                     : draws < 2000 ? 4 : 5;
    ++st.hist[d][bucket];

    const auto now = std::chrono::steady_clock::now();
    const double secs = std::chrono::duration<double>(now - st.window).count();
    if (depth == 0 && secs >= 5.0) {
        for (int k = 0; k < 2; ++k) {
            const double with = std::max<u64>(st.with_draws[k], 1);
            std::printf("DCB stats %s: %.0f buffers/s (%.0f with draws), %.0f draws/s, %.0f "
                        "dispatches/s, max %llu draws in one buffer, %.0f IBs/s, %.0f kdw/s; "
                        "draw buffers: %.0f%% start with ClearState, %.0f ctx + %.0f sh reg "
                        "writes before first draw; draws/buffer hist 0:%llu 1-9:%llu 10-99:%llu "
                        "100-499:%llu 500-1999:%llu 2000+:%llu\n",
                        k ? "indirect" : "submitted", st.buffers[k] / secs, st.with_draws[k] / secs,
                        st.draws[k] / secs, st.dispatches[k] / secs,
                        static_cast<unsigned long long>(st.max_draws[k]), st.ibs[k] / secs,
                        st.dwords[k] / secs / 1000.0, 100.0 * st.clear_first[k] / with,
                        st.ctx_before[k] / with, st.sh_before[k] / with,
                        static_cast<unsigned long long>(st.hist[k][0]),
                        static_cast<unsigned long long>(st.hist[k][1]),
                        static_cast<unsigned long long>(st.hist[k][2]),
                        static_cast<unsigned long long>(st.hist[k][3]),
                        static_cast<unsigned long long>(st.hist[k][4]),
                        static_cast<unsigned long long>(st.hist[k][5]));
        }
        st = DcbStats{};
    }
}
} // namespace

Liverpool::Task Liverpool::ProcessGraphics(std::span<const u32> dcb, std::span<const u32> ccb,
                                           u64 seq) {
    FIBER_ENTER(dcb_task_name);
    // Top-level buffers enqueued for the draw preparation workers (nested IBs are not).
    Vulkan::DrawPreparation* draw_prep =
        seq != NoSeq && rasterizer ? &rasterizer->GetDrawPreparation() : nullptr;
    if (draw_prep) {
        draw_prep->BeginSubmission(seq, regs, gfx_reg_checksum);
    }
    static const bool dcb_stats = EmulatorSettingsImpl::Flag("TLG_DCB_STATS", false);
    const int dcb_depth = g_dcb_depth;
    if (dcb_stats) {
        ScanDcb(dcb, dcb_depth);
    }

    cblock.Reset();

    // TODO: potentially, ASCs also can depend on CE and in this case the
    // CE task should be moved into more global scope
    Task ce_task{};

    if (!ccb.empty()) {
        // In case of CCB provided kick off CE asap to have the constant heap ready to use
        ce_task = ProcessCeUpdate(ccb);
        RESUME_GFX(ce_task);
    }

    const auto base_addr = reinterpret_cast<uintptr_t>(dcb.data());
    // tlg: TLG_COMPUTE_FAIRNESS=N (0 off): the PS4 runs its compute queues alongside graphics,
    // and the guest reads their results (ISS' particle counts) early. Here a compute
    // submission was recorded only when the graphics queue blocked, behind all the graphics before
    // it in the one Vulkan queue. Every N graphics packets, with compute work queued, the graphics
    // queue gives way to it. From the weshayoub92 shadPS4 fork (asc_yield_packets, 153a5aa7), on
    // with 16 in the Castlesea port (ISS_COMPUTE_FAIRNESS).
    static const u32 fairness_packets = [] {
        const char* env = std::getenv("TLG_COMPUTE_FAIRNESS");
        return env && *env ? static_cast<u32>(std::strtoul(env, nullptr, 10)) : 0u;
    }();
    while (!dcb.empty()) {
        ProcessCommands();
        if (fairness_packets != 0 && asc_submits.load(std::memory_order_relaxed) != 0 &&
            ++gfx_packets_since_yield >= fairness_packets) {
            gfx_packets_since_yield = 0;
            YIELD_GFX();
        }

        const auto* header = reinterpret_cast<const PM4Header*>(dcb.data());
        const u32 type = header->type;

        switch (type) {
        default:
            UNREACHABLE_MSG("Wrong PM4 type {}", type);
            break;
        case 0:
            UNREACHABLE_MSG("Unimplemented PM4 type 0, base reg: {}, size: {}",
                            header->type0.base.Value(), header->type0.NumWords());
            break;
        case 2:
            // Type-2 packet are used for padding purposes
            dcb = NextPacket(dcb, 1);
            continue;
        case 3:
            const u32 count = header->type3.NumWords();
            const PM4ItOpcode opcode = header->type3.opcode;
            ApplyGraphicsRegisterPacket(regs, header, gfx_reg_checksum, &pipe_dirty);
            // DmaData to 0x3022C does nothing here (skipped below): no need to wait.
            if (rasterizer && !PipelinedOpcode(opcode) &&
                !(opcode == PM4ItOpcode::DmaData &&
                  reinterpret_cast<const PM4DmaData*>(header)->dst_addr_lo == 0x3022C)) {
                rasterizer->DrainDrawPipe(static_cast<u32>(opcode));
                // They may write guest memory: not before fences deferred earlier.
                rasterizer->WaitDeferredSignals();
            }
            // tlg: TLG_FRAME_RECORD_TRIGGER (vk_frame_record.h).
            if (Vulkan::FrameRecord::Active()) [[unlikely]] {
                Vulkan::FrameRecord::Packet(-1, header, &regs);
            }
            // tlg: TLG_GFX_UNORDERED: only register packets keep a run of dispatches going.
            switch (opcode) {
            case PM4ItOpcode::DispatchDirect:
            case PM4ItOpcode::DispatchIndirect:
            case PM4ItOpcode::SetShReg:
            case PM4ItOpcode::SetContextReg:
            case PM4ItOpcode::SetUconfigReg:
            case PM4ItOpcode::SetConfigReg:
            case PM4ItOpcode::ContextControl:
            case PM4ItOpcode::IndexType:
            case PM4ItOpcode::Nop:
            case PM4ItOpcode::IndirectBuffer:
                break;
            default:
                gfx_sync_pending = true;
                GfxRunPacket(false);
                break;
            }
            switch (opcode) {
            case PM4ItOpcode::Nop: {
                const auto* nop = reinterpret_cast<const PM4CmdNop*>(header);
                if (nop->header.count.Value() == 0) {
                    break;
                }
                // tlg: the temporal upscaling marker the game's AA hook writes (src/iss_temporal.h:
                // 'ITT' magic, 33 payload dwords), handed to the recording thread in order with the
                // draws (after the AA pass, before grain and the UI).
                if ((nop->data_block[0] & 0xffffff00u) == 0x49545400u &&
                    nop->header.count.Value() + 1 >= 33 && rasterizer) {
                    rasterizer->RunInOrder(&RunIssTemporalMarker, nop->data_block, 33 * sizeof(u32));
                    break;
                }

                switch (nop->data_block[0]) {
                case PM4CmdNop::PayloadType::PatchedFlip: {
                    tlg_flips_parsed.fetch_add(1, std::memory_order_release);
                    // There is no evidence that GPU CP drives flip events by parsing
                    // special NOP packets. For convenience lets assume that it does.
                    // tlg: after the writes before it (the buffer label: WriteData, which
                    // may still be queued on the draw recording thread).
                    if (rasterizer) {
                        rasterizer->RunInOrder(&SignalFlip, header, sizeof(u32),
                                               TlgToggle::PipelinedMemoryWrites);
                    } else {
                        Platform::IrqC::Instance()->Signal(Platform::InterruptId::GfxFlip);
                    }
                    break;
                }
                case PM4CmdNop::PayloadType::DebugMarkerPush: {
                    if (guest_markers_enabled) {
                        const auto marker_sz = nop->header.count.Value() * 2;
                        const std::string_view label{
                            reinterpret_cast<const char*>(&nop->data_block[1]), marker_sz};
                        rasterizer->ScopeMarkerBegin(label, true);
                    }
                    break;
                }
                case PM4CmdNop::PayloadType::DebugColorMarkerPush: {
                    if (guest_markers_enabled) {
                        const auto marker_sz = nop->header.count.Value() * 2;
                        const std::string_view label{
                            reinterpret_cast<const char*>(&nop->data_block[1]), marker_sz};
                        const u32 color = *reinterpret_cast<const u32*>(
                            reinterpret_cast<const u8*>(&nop->data_block[1]) + marker_sz);
                        rasterizer->ScopedMarkerInsertColor(label, color, true);
                    }
                    break;
                }
                case PM4CmdNop::PayloadType::DebugMarkerPop: {
                    if (guest_markers_enabled) {
                        rasterizer->ScopeMarkerEnd(true);
                    }
                    break;
                }
                default:
                    break;
                }
                break;
            }
            case PM4ItOpcode::ContextControl: {
                break;
            }
            case PM4ItOpcode::ClearState:
            case PM4ItOpcode::SetConfigReg: {
                break; // registers: ApplyGraphicsRegisterPacket
            }
            case PM4ItOpcode::SetContextReg: {
                const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
                const auto reg_addr = Regs::ContextRegWordOffset + set_data->reg_offset;
                const auto* payload = reinterpret_cast<const u32*>(header + 2);

                // In the case of HW, render target memory has alignment as color block operates on
                // tiles. There is no information of actual resource extents stored in CB context
                // regs, so any deduction of it from slices/pitch will lead to a larger surface
                // created. The same applies to the depth targets. Fortunately, the guest always
                // sends a trailing NOP packet right after the context regs setup, so we can use the
                // heuristic below and extract the hint to determine actual resource dims.

                switch (reg_addr) {
                case ContextRegs::CbColor0Base:
                case ContextRegs::CbColor1Base:
                case ContextRegs::CbColor2Base:
                case ContextRegs::CbColor3Base:
                case ContextRegs::CbColor4Base:
                case ContextRegs::CbColor5Base:
                case ContextRegs::CbColor6Base:
                case ContextRegs::CbColor7Base: {
                    const auto col_buf_id = (reg_addr - ContextRegs::CbColor0Base) /
                                            (ContextRegs::CbColor1Base - ContextRegs::CbColor0Base);
                    ASSERT(col_buf_id < NUM_COLOR_BUFFERS);

                    const auto nop_offset = header->type3.count;
                    if (nop_offset == 0x0e || nop_offset == 0x0d || nop_offset == 0x0b) {
                        ASSERT_MSG(payload[nop_offset] == 0xc0001000,
                                   "NOP hint is missing in CB setup sequence");
                        last_cb_extent[col_buf_id].raw = payload[nop_offset + 1];
                    } else {
                        last_cb_extent[col_buf_id].raw = 0;
                    }
                    break;
                }
                case ContextRegs::CbColor0Cmask:
                case ContextRegs::CbColor1Cmask:
                case ContextRegs::CbColor2Cmask:
                case ContextRegs::CbColor3Cmask:
                case ContextRegs::CbColor4Cmask:
                case ContextRegs::CbColor5Cmask:
                case ContextRegs::CbColor6Cmask:
                case ContextRegs::CbColor7Cmask: {
                    const auto col_buf_id =
                        (reg_addr - ContextRegs::CbColor0Cmask) /
                        (ContextRegs::CbColor1Cmask - ContextRegs::CbColor0Cmask);
                    ASSERT(col_buf_id < NUM_COLOR_BUFFERS);

                    const auto nop_offset = header->type3.count;
                    if (nop_offset == 0x04) {
                        ASSERT_MSG(payload[nop_offset] == 0xc0001000,
                                   "NOP hint is missing in CB setup sequence");
                        last_cb_extent[col_buf_id].raw = payload[nop_offset + 1];
                    }
                    break;
                }
                case ContextRegs::DbZInfo: {
                    if (header->type3.count == 8) {
                        ASSERT_MSG(payload[20] == 0xc0001000,
                                   "NOP hint is missing in DB setup sequence");
                        last_db_extent.raw = payload[21];
                    } else {
                        last_db_extent.raw = 0;
                    }
                    break;
                }
                default:
                    break;
                }
                break;
            }
            case PM4ItOpcode::SetShReg: {
                const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
                const auto set_size = (count - 1) * sizeof(u32);

                if (set_data->reg_offset >= 0x200 &&
                    set_data->reg_offset <= (0x200 + sizeof(ComputeProgram) / 4)) {
                    ASSERT(set_size <= sizeof(ComputeProgram));
                    auto* addr = reinterpret_cast<u32*>(&mapped_queues[GfxQueueId].cs_state) +
                                 (set_data->reg_offset - 0x200);
                    std::memcpy(addr, header + 2, set_size);
                } // other SH registers: ApplyGraphicsRegisterPacket
                break;
            }
            case PM4ItOpcode::SetUconfigReg: {
                break; // registers: ApplyGraphicsRegisterPacket
            }
            case PM4ItOpcode::SetPredication: {
                // tlg: once; God of War III sets it around most draws (~1000 lines a frame).
                static std::once_flag predication_logged;
                std::call_once(predication_logged,
                               [] { LOG_WARNING(Render, "Unimplemented IT_SET_PREDICATION"); });
                break;
            }
            case PM4ItOpcode::IndexType: {
                break; // registers: ApplyGraphicsRegisterPacket
            }
            case PM4ItOpcode::DrawIndex2: {
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                const auto* prepared = draw_prep ? draw_prep->NextDraw() : nullptr;
                rasterizer->ScopeMarker("gfx:{}:DrawIndex2", fmt::make_format_args(cmd_address),
                                        [&] { rasterizer->Draw(true, 0, prepared); });
                break;
            }
            case PM4ItOpcode::DrawIndexOffset2: {
                const auto* draw_index_off =
                    reinterpret_cast<const PM4CmdDrawIndexOffset2*>(header);
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                const auto* prepared = draw_prep ? draw_prep->NextDraw() : nullptr;
                rasterizer->ScopeMarker(
                    "gfx:{}:DrawIndexOffset2", fmt::make_format_args(cmd_address),
                    [&] { rasterizer->Draw(true, draw_index_off->index_offset, prepared); });
                break;
            }
            case PM4ItOpcode::DrawIndexAuto: {
                const auto* draw_index = reinterpret_cast<const PM4CmdDrawIndexAuto*>(header);
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                const auto* prepared = draw_prep ? draw_prep->NextDraw() : nullptr;
                rasterizer->ScopeMarker("gfx:{}:DrawIndexAuto", fmt::make_format_args(cmd_address),
                                        [&] { rasterizer->Draw(false, 0, prepared); });
                break;
            }
            case PM4ItOpcode::DrawIndirect: {
                const auto* draw_indirect = reinterpret_cast<const PM4CmdDrawIndirect*>(header);
                const auto offset = draw_indirect->data_offset;
                const auto stride = sizeof(DrawIndirectArgs);
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker(
                    "gfx:{}:DrawIndirect", fmt::make_format_args(cmd_address), [&] {
                        rasterizer->DrawIndirect(false, indirect_args_addr, offset, stride, 1, 0,
                                                 draw_indirect->base_vtx_loc,
                                                 draw_indirect->start_inst_loc);
                    });
                break;
            }
            case PM4ItOpcode::DrawIndirectMulti: {
                const auto* draw_indirect =
                    reinterpret_cast<const PM4CmdDrawIndirectMulti*>(header);
                const auto offset = draw_indirect->data_offset;
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker(
                    "gfx:{}:DrawIndirectMulti", fmt::make_format_args(cmd_address), [&] {
                        rasterizer->DrawIndirect(false, indirect_args_addr, offset,
                                                 draw_indirect->stride, draw_indirect->count, 0,
                                                 draw_indirect->base_vtx_loc,
                                                 draw_indirect->start_inst_loc);
                    });
                break;
            }
            case PM4ItOpcode::DrawIndexIndirect: {
                const auto* draw_index_indirect =
                    reinterpret_cast<const PM4CmdDrawIndexIndirect*>(header);
                const auto offset = draw_index_indirect->data_offset;
                const auto stride = sizeof(DrawIndexedIndirectArgs);
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker(
                    "gfx:{}:DrawIndexIndirect", fmt::make_format_args(cmd_address), [&] {
                        rasterizer->DrawIndirect(true, indirect_args_addr, offset, stride, 1, 0,
                                                 draw_index_indirect->base_vtx_loc,
                                                 draw_index_indirect->start_inst_loc);
                    });
                break;
            }
            case PM4ItOpcode::DrawIndexIndirectMulti: {
                const auto* draw_index_indirect =
                    reinterpret_cast<const PM4CmdDrawIndexIndirectMulti*>(header);
                const auto offset = draw_index_indirect->data_offset;
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker(
                    "gfx:{}:DrawIndexIndirectMulti", fmt::make_format_args(cmd_address), [&] {
                        rasterizer->DrawIndirect(
                            true, indirect_args_addr, offset, draw_index_indirect->stride,
                            draw_index_indirect->count, 0, draw_index_indirect->base_vtx_loc,
                            draw_index_indirect->start_inst_loc);
                    });
                break;
            }
            case PM4ItOpcode::DrawIndexIndirectCountMulti: {
                const auto* draw_index_indirect =
                    reinterpret_cast<const PM4CmdDrawIndexIndirectCountMulti*>(header);
                const auto offset = draw_index_indirect->data_offset;
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDump(base_addr, reinterpret_cast<uintptr_t>(header), regs);
                }
                if (!rasterizer) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker(
                    "gfx:{}:DrawIndexIndirectCountMulti", fmt::make_format_args(cmd_address), [&] {
                        rasterizer->DrawIndirect(
                            true, indirect_args_addr, offset, draw_index_indirect->stride,
                            draw_index_indirect->count,
                            draw_index_indirect->count_indirect_enable.Value()
                                ? draw_index_indirect->count_addr
                                : 0,
                            draw_index_indirect->base_vtx_loc, draw_index_indirect->start_inst_loc);
                    });
                break;
            }
            case PM4ItOpcode::DispatchDirect: {
                const auto* dispatch_direct = reinterpret_cast<const PM4CmdDispatchDirect*>(header);
                auto& cs_program = GetCsRegs();
                cs_program.dim_x = dispatch_direct->dim_x;
                cs_program.dim_y = dispatch_direct->dim_y;
                cs_program.dim_z = dispatch_direct->dim_z;
                cs_program.dispatch_initiator = dispatch_direct->dispatch_initiator;
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDumpCompute(base_addr, reinterpret_cast<uintptr_t>(header),
                                                   cs_program);
                }
                if (!rasterizer || (cs_program.dispatch_initiator & 1) == 0) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker("gfx:{}:DispatchDirect", fmt::make_format_args(cmd_address),
                                        [&] {
                                            rasterizer->next_dispatch_flags = GfxDispatchFlags();
                                            rasterizer->DispatchDirect();
                                        });
                break;
            }
            case PM4ItOpcode::DispatchIndirect: {
                const auto* dispatch_indirect =
                    reinterpret_cast<const PM4CmdDispatchIndirect*>(header);
                auto& cs_program = GetCsRegs();
                const auto offset = dispatch_indirect->data_offset;
                const auto size = sizeof(PM4CmdDispatchIndirect::GroupDimensions);
                if (DebugState.DumpingCurrentReg()) {
                    DebugState.PushRegsDumpCompute(base_addr, reinterpret_cast<uintptr_t>(header),
                                                   cs_program);
                }
                if (!rasterizer || (cs_program.dispatch_initiator & 1) == 0) {
                    break;
                }
                const auto cmd_address = reinterpret_cast<const void*>(header);
                rasterizer->ScopeMarker(
                    "gfx:{}:DispatchIndirect", fmt::make_format_args(cmd_address),
                    [&] {
                        rasterizer->next_dispatch_flags = GfxDispatchFlags();
                        rasterizer->DispatchIndirect(indirect_args_addr, offset, size);
                    });
                break;
            }
            case PM4ItOpcode::NumInstances:
            case PM4ItOpcode::IndexBase:
            case PM4ItOpcode::IndexBufferSize: {
                break; // registers: ApplyGraphicsRegisterPacket
            }
            case PM4ItOpcode::SetBase: {
                const auto* set_base = reinterpret_cast<const PM4CmdSetBase*>(header);
                ASSERT(set_base->base_index == PM4CmdSetBase::BaseIndex::DrawIndexIndirPatchTable);
                indirect_args_addr = set_base->Address<u64>();
                break;
            }
            case PM4ItOpcode::EventWrite: {
                const auto* event = reinterpret_cast<const PM4CmdEventWrite*>(header);
                LOG_DEBUG(Render, "Encountered EventWrite: event_type = {}, event_index = {}",
                          magic_enum::enum_name(event->event_type.Value()),
                          magic_enum::enum_name(event->event_index.Value()));
                if (event->event_type.Value() == EventType::SoVgtStreamoutFlush) {
                    // registers: ApplyGraphicsRegisterPacket
                } else if (event->event_index.Value() == EventIndex::ZpassDone) {
                    if (event->event_type.Value() == EventType::PixelPipeStatDump) {
                        static constexpr u64 OcclusionCounterValidMask = 0x8000000000000000ULL;
                        static constexpr u64 OcclusionCounterStep = 0x2FFFFFFULL;
                        u64* results = event->Address<u64*>();
                        // tlg: mode 4 = real occlusion queries, in order with the draws.
                        // tlg: mode 5 = mode 4's ordered path with every query hidden (no Vulkan
                        // queries, no pass breaks): occluded lens flares never show through walls.
                        if (rasterizer && (Common::Backports::OcclusionMode() == 4 ||
                                           Common::Backports::OcclusionMode() == 5)) {
                            const OcclusionDumpTask task{event->Address<VAddr>(),
                                                         static_cast<u32>(num_counter_pairs)};
                            NoteOcclusionDump(task.address, task.num_pairs);
                            if (rasterizer->RunInOrder(&RunOcclusionDump, &task, sizeof(task))) {
                                rasterizer->NotePendingGpuWrite(
                                    task.address & ~VAddr{15},
                                    std::clamp<u32>(task.num_pairs, 1, 16) * 2 * sizeof(u64) + 16);
                            }
                            break;
                        }
                        // tlg: occlusion probe (TLG_OCCLUSION_LOG=1 logs the events; TLG_OCCLUSION_MODE
                        // 0 = fake counter as before, 1 = both slots equal (nothing visible), 2 = end far
                        // above begin (everything visible), 3 = zero counts: the default).
                        const int occ_mode = Common::Backports::OcclusionMode();
                        static const bool occ_log = [] {
                            const char* v = std::getenv("TLG_OCCLUSION_LOG");
                            return v && *v && std::atoi(v) != 0;
                        }();
                        static std::atomic<u64> occ_events{0};
                        const u64 occ_n = occ_events.fetch_add(1, std::memory_order_relaxed);
                        if (occ_log && (occ_n < 48 || occ_n % 2000 == 0)) {
                            std::printf("Occlusion: event %llu addr %p pairs %d before: %016llx %016llx %016llx %016llx\n",
                                        static_cast<unsigned long long>(occ_n), static_cast<void*>(results),
                                        num_counter_pairs, static_cast<unsigned long long>(results[0]),
                                        static_cast<unsigned long long>(results[1]),
                                        static_cast<unsigned long long>(results[2]),
                                        static_cast<unsigned long long>(results[3]));
                        }
                        if (occ_mode == 0) {
                            for (s32 i = 0; i < num_counter_pairs; ++i, results += 2) {
                                *results = pixel_counter | OcclusionCounterValidMask;
                            }
                        } else {
                            for (s32 i = 0; i < num_counter_pairs; ++i, results += 2) {
                                const u64 v = pixel_counter | OcclusionCounterValidMask;
                                results[0] = occ_mode == 3 ? OcclusionCounterValidMask : v;
                                results[1] = occ_mode == 1 ? v : occ_mode == 2 ? v + (OcclusionCounterStep << 8) :
                                             OcclusionCounterValidMask;
                            }
                        }
                        pixel_counter += OcclusionCounterStep;
                    }
                }
                break;
            }
            case PM4ItOpcode::EventWriteEos: {
                const auto* event_eos = reinterpret_cast<const PM4CmdEventWriteEos*>(header);
                if (rasterizer &&
                    rasterizer->RunInOrder(&RunEventWriteEos, event_eos, sizeof(*event_eos))) {
                    NotePendingFences(*event_eos);
                }
                break;
            }
            case PM4ItOpcode::EventWriteEop: {
                const auto* event_eop = reinterpret_cast<const PM4CmdEventWriteEop*>(header);
                if (rasterizer) {
                    if (rasterizer->RunInOrder(&RunEventWriteEop, event_eop, sizeof(*event_eop))) {
                        NotePendingFences(*event_eop);
                    }
                } else {
                    SignalEop(*event_eop);
                }
                break;
            }
            case PM4ItOpcode::DmaData: {
                const auto* dma_data = reinterpret_cast<const PM4DmaData*>(header);
                if (dma_data->dst_addr_lo == 0x3022C || !rasterizer) {
                    break;
                }
                if (rasterizer->RunInOrder(&RunDmaData, dma_data, sizeof(PM4DmaData),
                                           TlgToggle::PipelinedMemoryWrites) &&
                    (dma_data->dst_sel == DmaDataDst::Memory ||
                     dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
                    rasterizer->NotePendingGpuWrite(dma_data->DstAddress<VAddr>(),
                                                    dma_data->NumBytes());
                }
                break;
            }
            case PM4ItOpcode::WriteData: {
                const auto* write_data = reinterpret_cast<const PM4CmdWriteData*>(header);
                ASSERT(write_data->dst_sel.Value() == 2 || write_data->dst_sel.Value() == 5);
                ASSERT(!write_data->wr_one_addr.Value());
                if (rasterizer) {
                    // In order with the draws (on the draw recording thread when in use).
                    TlgWriteLog::NoteIntent(write_data->Address<u64>(), write_data->data,
                                           (count - 2) * sizeof(u32),
                                           TlgWriteLog::WriteDataIntent);
                    if (rasterizer->RunInOrder(&RunWriteData, header, (count + 1) * sizeof(u32),
                                               TlgToggle::PipelinedMemoryWrites)) {
                        NotePendingWrite(*write_data, (count - 2) * sizeof(u32));
                        rasterizer->NotePendingGpuWrite(write_data->Address<VAddr>(),
                                                        (count - 2) * sizeof(u32));
                    }
                } else {
                    std::memcpy(write_data->Address<u64*>(), write_data->data, (count - 2) * 4);
                }
                break;
            }
            case PM4ItOpcode::CopyData: {
                const auto* copy_data = reinterpret_cast<const PM4CmdCopyData*>(header);
                LOG_WARNING(Render,
                            "unhandled IT_COPY_DATA src_sel = {}, dst_sel = {}, "
                            "count_sel = {}, wr_confirm = {}, engine_sel = {}",
                            u32(copy_data->src_sel.Value()), u32(copy_data->dst_sel.Value()),
                            copy_data->count_sel.Value(), copy_data->wr_confirm.Value(),
                            u32(copy_data->engine_sel.Value()));
                break;
            }
            case PM4ItOpcode::MemSemaphore: {
                const auto* mem_semaphore = reinterpret_cast<const PM4CmdMemSemaphore*>(header);
                if (mem_semaphore->IsSignaling()) {
                    mem_semaphore->Signal();
                } else {
                    while (!mem_semaphore->Signaled()) {
                        YIELD_GFX();
                    }
                    mem_semaphore->Decrement();
                }
                break;
            }
            case PM4ItOpcode::AcquireMem: {
                // const auto* acquire_mem = reinterpret_cast<PM4CmdAcquireMem*>(header);
                break;
            }
            case PM4ItOpcode::Rewind: {
                if (!rasterizer) {
                    break;
                }
                const PM4CmdRewind* rewind = reinterpret_cast<const PM4CmdRewind*>(header);
                while (!rewind->Valid()) {
                    YIELD_GFX();
                }
                break;
            }
            case PM4ItOpcode::WaitRegMem: {
                const auto* wait_reg_mem = reinterpret_cast<const PM4CmdWaitRegMem*>(header);
                // ASSERT(wait_reg_mem->engine.Value() == PM4CmdWaitRegMem::Engine::Me);
                // Optimization: VO label waits are special because the emulator
                // will write to the label when presentation is finished. So if
                // there are no other submits to yield to we can sleep the thread
                // instead and allow other tasks to run.
                const u64* wait_addr = wait_reg_mem->Address<u64*>();
                // tlg: a label wait already met (TLG_VO_EARLY_RELEASE resets labels when the next flip
                // is prepared) neither drains the draw pipe nor sleeps.
                if (vo_port->IsVoLabel(wait_addr) && wait_reg_mem->Test(regs.reg_array)) {
                    break;
                }
                if (vo_port->IsVoLabel(wait_addr) &&
                    num_submits == mapped_queues[GfxQueueId].submits.size()) {
                    if (rasterizer) {
                        static const bool drain_log = std::getenv("TLG_WAIT_DRAIN_LOG") != nullptr;
                        if (drain_log && !rasterizer->DrawPipeIdle()) [[unlikely]] {
                            static u64 vo_drains = 0;
                            if (++vo_drains % 500 == 0) {
                                std::printf("WaitRegMem VO-label drains so far: %llu\n", (unsigned long long)vo_drains);
                            }
                        }
                        rasterizer->DrainDrawPipe(static_cast<u32>(opcode));
                    }
                    vo_port->WaitVoLabel([&] { return wait_reg_mem->Test(regs.reg_array); });
                    break;
                }
                // tlg: occlusion results (mode 4) whose value is known: no readback; and a wait
                // that is always met reads nothing (mode 4 only, the other modes as before).
                if (wait_reg_mem->mem_space.Value() == PM4CmdWaitRegMem::MemSpace::Memory &&
                    Common::Backports::OcclusionMode() >= 4) {
                    if (wait_reg_mem->function.Value() == PM4CmdWaitRegMem::Function::Always) {
                        break;
                    }
                    if (u32 value; KnownOcclusionValue(wait_reg_mem->Address<VAddr>(), value) &&
                                   wait_reg_mem->TestValue(value)) {
                        break;
                    }
                }
                // tlg: a fence handed to the draw recording thread counts as written: that
                // thread runs everything in stream order.
                if (u32 value; wait_reg_mem->mem_space.Value() ==
                                   PM4CmdWaitRegMem::MemSpace::Memory &&
                               !TlgToggle::Disabled(TlgToggle::PendingFenceWaits) &&
                               PendingFenceValue(wait_reg_mem->Address<VAddr>(), value) &&
                               wait_reg_mem->TestValue(value)) {
                    break;
                }
                // tlg: TLG_UNIFIED_MEMORY: a fence the recording thread deferred to GPU completion
                // is met in stream order too (Rasterizer::DeferredFenceValue).
                if (u32 value; rasterizer &&
                               wait_reg_mem->mem_space.Value() ==
                                   PM4CmdWaitRegMem::MemSpace::Memory &&
                               !TlgToggle::Disabled(TlgToggle::PendingFenceWaits) &&
                               rasterizer->DeferredFenceValue(wait_reg_mem->Address<VAddr>(), value) &&
                               wait_reg_mem->TestValue(value)) {
                    break;
                }
                // tlg: TLG_UNIFIED_MEMORY: memory the GPU writes in place is read once the GPU
                // writes recorded before this wait are done.
                if (rasterizer &&
                    wait_reg_mem->mem_space.Value() == PM4CmdWaitRegMem::MemSpace::Memory) {
                    rasterizer->SyncUnifiedRead(wait_reg_mem->Address<VAddr>(), sizeof(u32));
                }
                // Else the value may come from a fence that thread has yet to write: let it
                // catch up before yielding to other queues.
                // tlg: TLG_WAIT_LOG=1 (diagnostic): every 5 s, the graphics waits that were not met
                // at once, per address: count, ms waited in all, last value and reference.
                static const bool wait_log = [] {
                    const char* env = std::getenv("TLG_WAIT_LOG");
                    return env && *env == '1';
                }();
                const bool met_at_once = wait_reg_mem->Test(regs.reg_array);
                const auto wait_start = wait_log && !met_at_once ? std::chrono::steady_clock::now()
                                                                 : std::chrono::steady_clock::time_point{};
                while (!wait_reg_mem->Test(regs.reg_array)) {
                    if (rasterizer && !rasterizer->DrawPipeIdle()) {
                        // tlg: TLG_WAIT_DRAIN_LOG=1 (diagnostic): which waits drain the draw pipe.
                        static const bool drain_log = [] {
                            const char* env = std::getenv("TLG_WAIT_DRAIN_LOG");
                            return env && *env == '1';
                        }();
                        if (drain_log) [[unlikely]] {
                            static std::map<u64, u32> drained;
                            static auto last = std::chrono::steady_clock::now();
                            const u64 a = wait_reg_mem->mem_space.Value() == PM4CmdWaitRegMem::MemSpace::Memory
                                              ? wait_reg_mem->Address<VAddr>() : u64(wait_reg_mem->poll_addr_lo_raw);
                            ++drained[a];
                            if (std::chrono::steady_clock::now() - last > std::chrono::seconds(5)) {
                                last = std::chrono::steady_clock::now();
                                std::printf("WaitRegMem drains (5 s):");
                                for (const auto& [addr, n] : drained) {
                                    std::printf(" [%#llx n %u ref %#x func %u vo %d]", (unsigned long long)addr, n,
                                                wait_reg_mem->ref, u32(wait_reg_mem->function.Value()),
                                                int(vo_port && vo_port->IsVoLabel(reinterpret_cast<const u64*>(addr))));
                                }
                                std::printf("\n");
                                drained.clear();
                            }
                        }
                        rasterizer->DrainDrawPipe(static_cast<u32>(opcode));
                        continue;
                    }
                    YIELD_GFX();
                }
                if (wait_log && !met_at_once) {
                    struct Entry {
                        u32 count;
                        double ms;
                        u32 ref, mask, func, space, last;
                    };
                    static std::map<u64, Entry> waits;
                    static auto last_print = std::chrono::steady_clock::now();
                    const auto now = std::chrono::steady_clock::now();
                    auto& e = waits[wait_reg_mem->mem_space.Value() == PM4CmdWaitRegMem::MemSpace::Memory
                                        ? wait_reg_mem->Address<VAddr>()
                                        : u64(wait_reg_mem->poll_addr_lo_raw)];
                    ++e.count;
                    e.ms += std::chrono::duration<double, std::milli>(now - wait_start).count();
                    e.ref = wait_reg_mem->ref;
                    e.mask = wait_reg_mem->mask;
                    e.func = u32(wait_reg_mem->function.Value());
                    e.space = u32(wait_reg_mem->mem_space.Value());
                    e.last = wait_reg_mem->mem_space.Value() == PM4CmdWaitRegMem::MemSpace::Memory
                                 ? *wait_reg_mem->Address<const u32*>()
                                 : 0;
                    if (now - last_print > std::chrono::seconds(5)) {
                        last_print = now;
                        std::printf("Graphics waits not met at once (5 s):");
                        for (const auto& [addr, w] : waits) {
                            std::printf(" [%#llx n %u %.1f ms ref %#x mask %#x func %u space %u val %#x]",
                                        static_cast<unsigned long long>(addr), w.count, w.ms, w.ref,
                                        w.mask, w.func, w.space, w.last);
                        }
                        std::printf("\n");
                        waits.clear();
                    }
                }
                break;
            }
            case PM4ItOpcode::IndirectBuffer: {
                const auto* indirect_buffer = reinterpret_cast<const PM4CmdIndirectBuffer*>(header);
                auto task = ProcessGraphics(
                    {indirect_buffer->Address<const u32>(), indirect_buffer->ib_size}, {});
                // Tasks start suspended: the nested body (and its scan) runs on this resume.
                g_dcb_depth = dcb_depth + 1;
                RESUME_GFX(task);
                g_dcb_depth = dcb_depth;

                while (!task.handle.done()) {
                    YIELD_GFX();
                    RESUME_GFX(task);
                }
                // tlg: BP01 (shadPS4 #5258) free the finished nested task frame
                if (Common::Backports::On(Common::Backports::Id::IndirectFrameLeak)) {
                    Common::Backports::Hit(Common::Backports::Id::IndirectFrameLeak);
                    task.handle.destroy();
                }
                break;
            }
            case PM4ItOpcode::IncrementDeCounter: {
                ++cblock.de_count;
                break;
            }
            case PM4ItOpcode::WaitOnCeCounter: {
                while (cblock.ce_count <= cblock.de_count && !ce_task.handle.done()) {
                    RESUME_GFX(ce_task);
                }
                break;
            }
            case PM4ItOpcode::PfpSyncMe: {
                break;
            }
            case PM4ItOpcode::StrmoutBufferUpdate: {
                const auto* strmout = reinterpret_cast<const PM4CmdStrmoutBufferUpdate*>(header);
                LOG_WARNING(Render_Vulkan,
                            "Unimplemented IT_STRMOUT_BUFFER_UPDATE, update_memory = {}, "
                            "source_select = {}, buffer_select = {}",
                            strmout->update_memory.Value(),
                            magic_enum::enum_name(strmout->source_select.Value()),
                            strmout->buffer_select.Value());
                break;
            }
            case PM4ItOpcode::GetLodStats: {
                LOG_WARNING(Render_Vulkan, "Unimplemented IT_GET_LOD_STATS");
                break;
            }
            case PM4ItOpcode::CondExec: {
                const auto* cond_exec = reinterpret_cast<const PM4CmdCondExec*>(header);
                if (cond_exec->command.Value() != 0) {
                    LOG_WARNING(Render, "IT_COND_EXEC used a reserved command");
                }
                const auto skip = *cond_exec->Address() == false;
                if (skip) {
                    dcb = NextPacket(dcb,
                                     header->type3.NumWords() + 1 + cond_exec->exec_count.Value());
                    continue;
                }
                break;
            }
            default:
                UNREACHABLE_MSG("Unknown PM4 type 3 opcode {:#x} with count {}",
                                static_cast<u32>(opcode), count);
            }
            dcb = NextPacket(dcb, header->type3.NumWords() + 1);
            break;
        }
    }

    if (ce_task.handle) {
        while (!ce_task.handle.done()) {
            RESUME_GFX(ce_task);
        }
        ce_task.handle.destroy();
    }

    if (rasterizer && seq != NoSeq) {
        rasterizer->RetireSubmission(); // prepared draws live until the recording thread is past
    }
    if (draw_prep) {
        draw_prep->EndSubmission();
    }
    if (seq != NoSeq && TlgStats::enabled) {
        TlgStats::submissions.fetch_add(1, std::memory_order_relaxed);
#if defined(__APPLE__)
        // No RUSAGE_THREAD: per-thread times from Mach (no fault or switch counts).
        thread_basic_info_data_t info{};
        mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
        const mach_port_t thread = mach_thread_self();
        if (thread_info(thread, THREAD_BASIC_INFO, reinterpret_cast<thread_info_t>(&info), &count) ==
            KERN_SUCCESS) {
            TlgStats::gpu_user_us.store(u64(info.user_time.seconds) * 1000000 + info.user_time.microseconds,
                                        std::memory_order_relaxed);
            TlgStats::gpu_sys_us.store(u64(info.system_time.seconds) * 1000000 + info.system_time.microseconds,
                                       std::memory_order_relaxed);
        }
        mach_port_deallocate(mach_task_self(), thread);
#elif !defined(_WIN32) // tlg: per-thread rusage statistics are Linux-only
        if (rusage usage{}; getrusage(RUSAGE_THREAD, &usage) == 0) {
            TlgStats::gpu_user_us.store(u64(usage.ru_utime.tv_sec) * 1000000 + usage.ru_utime.tv_usec,
                                       std::memory_order_relaxed);
            TlgStats::gpu_sys_us.store(u64(usage.ru_stime.tv_sec) * 1000000 + usage.ru_stime.tv_usec,
                                      std::memory_order_relaxed);
            TlgStats::gpu_invol_switches.store(usage.ru_nivcsw, std::memory_order_relaxed);
            TlgStats::gpu_vol_switches.store(usage.ru_nvcsw, std::memory_order_relaxed);
            TlgStats::gpu_minor_faults.store(usage.ru_minflt, std::memory_order_relaxed);
        }
#endif
    }

    FIBER_EXIT;
}

// tlg: TLG_DCB_STATS - cycles the packets nested inside the one being timed took, so
// a packet that re-enters this loop (IndirectBuffer) reports its own time only. At file
// scope on purpose: ProcessCompute is a template and both instantiations share it.
static thread_local u64 compute_child_cycles = 0;

/// tlg: compute queue fences and waits use the pending fence list too (a WAIT_REG_MEM on a label
/// the recording thread has yet to write is met in stream order). TLG_ACB_FENCE_WAITS=0: off.
static bool AcbFenceWaits() {
    static const bool on = [] {
        const char* env = std::getenv("TLG_ACB_FENCE_WAITS");
        return !(env && *env == '0');
    }();
    return on;
}

/// tlg: TLG_ACB_UNORDERED (Rasterizer::AcbUnordered): a compute-queue sync packet was seen since the
/// last compute-queue dispatch (any queue: conservative), so the next dispatch starts a run that
/// must see everything before it.
static bool acb_sync_pending = true;
bool Liverpool::AcbMainVqid(u32 vqid) {
    static const u64 mask = [] {
        u64 m = 0;
        if (const char* v = std::getenv("TLG_ACB_MAIN_VQIDS")) {
            for (const char* p = v; *p;) {
                char* end = nullptr;
                const unsigned long n = std::strtoul(p, &end, 10);
                if (end == p) break;
                if (n < 64) m |= 1ull << n;
                p = *end == ',' ? end + 1 : end;
            }
        }
        return m;
    }();
    return vqid < 64 && (mask >> vqid & 1);
}

static u32 AcbDispatchFlags(u32 vqid) {
    // tlg: TLG_ACB_VQID_STATS=1: dispatches per compute queue, every 5 s.
    static const bool stats = [] {
        const char* v = std::getenv("TLG_ACB_VQID_STATS");
        return v && *v == '1';
    }();
    if (stats) [[unlikely]] {
        static std::array<u64, 64> counts{};
        static auto last = std::chrono::steady_clock::now();
        ++counts[vqid & 63];
        const auto now = std::chrono::steady_clock::now();
        if (now - last > std::chrono::seconds(5)) {
            last = now;
            std::printf("ACB vqid dispatches (5 s):");
            for (u32 i = 0; i < 64; ++i) {
                if (counts[i]) std::printf(" %u=%llu", i, (unsigned long long)counts[i]);
            }
            std::printf("\n");
            counts.fill(0);
        }
    }
    const bool main = Liverpool::AcbMainVqid(vqid);
    Liverpool::tlg_acb_vqid_main.store(main, std::memory_order_relaxed);
    const u32 flags = (main ? 0u : 1u) | (acb_sync_pending ? 2u : 0u);
    acb_sync_pending = false;
    return flags;
}

// tlg: TLG_ACB_PACKETS=1: what the compute queues do besides dispatches, every 5 s.
static void AcbPacket(const char* what) {
    static const bool on = [] {
        const char* v = std::getenv("TLG_ACB_PACKETS");
        return v && *v == '1';
    }();
    if (!on) {
        return;
    }
    static std::map<std::string, u64> counts;
    static auto last = std::chrono::steady_clock::now();
    ++counts[what];
    const auto now = std::chrono::steady_clock::now();
    if (now - last > std::chrono::seconds(5)) {
        last = now;
        std::printf("ACB packets (5 s):");
        for (const auto& [k, v] : counts) {
            std::printf(" %s=%llu", k.c_str(), (unsigned long long)v);
        }
        std::printf("\n");
        counts.clear();
    }
}

// tlg: #206: a compute queue packet that is not a PM4 packet (zeros on a base M5 in the native build, 30 s after a
// load) used to stop the game (UNREACHABLE). It is logged with what surrounds it and the rest of that submission is
// skipped: at worst one frame misses some compute work. TLG_ACB_STRICT=1 keeps the old stop.
static bool AcbGarbage(const char* why, u32 vqid, bool indirect, const u32* at, size_t left_dw, VAddr base,
                       u32 read_dw, u32 ring_dw) {
    static const bool strict = [] {
        const char* v = std::getenv("TLG_ACB_STRICT");
        return v && *v == '1';
    }();
    static std::atomic<u32> logged{0};
    if (logged.fetch_add(1, std::memory_order_relaxed) < 20) {
        std::printf("Compute queue %u: %s at dword %llu of %s (%zu dwords left, read %u of %u):", vqid, why,
                    (unsigned long long)((reinterpret_cast<VAddr>(at) - base) / 4),
                    indirect ? "an indirect buffer" : "the ring", left_dw, read_dw, ring_dw);
        for (size_t i = 0; i < left_dw && i < 12; ++i) std::printf(" %08x", at[i]);
        std::printf("%s\n", strict ? "" : "; rest of the submission skipped");
        std::fflush(stdout);
    }
    return !strict;
}

template <bool is_indirect>
Liverpool::Task Liverpool::ProcessCompute(std::span<const u32> acb, u32 vqid, u64 flips_before) {
    FIBER_ENTER(acb_task_name[vqid]);
    auto& queue = asc_queues[{vqid}];
    // tlg: TLG_ACB_FRAME_SYNC (with two frames in flight): frame N's compute (particles) must not overtake frame
    // N-1's graphics, which still draws the buffers it rewrites. Let the graphics queue parse the flips submitted
    // before this submission (bounded: 5 ms); Rasterizer::AcbTarget then waits once per flip on the GPU.
    static const bool by_recorder = [] {
        const char* v = std::getenv("TLG_ACB_FRAME_SYNC");
        return v && (*v == '2' || *v == '3');
    }();
    auto& flips_done = by_recorder ? tlg_flips_recorded : tlg_flips_parsed;
    if (flips_before && flips_done.load(std::memory_order_acquire) < flips_before) {
        const auto start = std::chrono::steady_clock::now();
        while (flips_done.load(std::memory_order_acquire) < flips_before &&
               std::chrono::steady_clock::now() - start < std::chrono::milliseconds(5)) {
            YIELD_ASC(vqid);
        }
    }

    struct IndirectPatch {
        const PM4Header* header;
        VAddr indirect_addr;
    };
    boost::container::small_vector<IndirectPatch, 4> indirect_patches;

    auto base_addr = reinterpret_cast<VAddr>(acb.data());
    size_t acb_size = acb.size_bytes();
    // tlg: TLG_DCB_STATS — where this queue spends stage A, step by step. With the queue
    // pipelined (#148) the drains are gone and ProcessCompute still costs the thread (#169,
    // 9.3% on an RTX 4070); on RADV that time hides behind the drains.
    static const bool step_stats = EmulatorSettingsImpl::Flag("TLG_DCB_STATS", false);
    while (!acb.empty()) {
        tlg_acb_vqid_main.store(AcbMainVqid(vqid), std::memory_order_relaxed);
        const u64 commands_start = step_stats ? Common::CpuCycles() : 0;
        ProcessCommands();
        if (step_stats && rasterizer) {
            rasterizer->AddComputeStep(Vulkan::DrawPipe::ReasonCommands,
                                       Common::CpuCycles() - commands_start);
        }

        auto* header = reinterpret_cast<const PM4Header*>(acb.data());
        u32 next_dw_off = header->type3.NumWords() + 1;

        // If we have a buffered packet, use it.
        if (queue.tmp_dwords > 0) [[unlikely]] {
            header = reinterpret_cast<const PM4Header*>(queue.tmp_packet.data());
            next_dw_off = header->type3.NumWords() + 1 - queue.tmp_dwords;
            std::memcpy(queue.tmp_packet.data() + queue.tmp_dwords, acb.data(),
                        next_dw_off * sizeof(u32));
            queue.tmp_dwords = 0;
        }

        // If the packet is split across ring boundary, buffer until next submission
        if (next_dw_off > acb.size()) [[unlikely]] {
            std::memcpy(queue.tmp_packet.data(), acb.data(), acb.size_bytes());
            queue.tmp_dwords = acb.size();
            if constexpr (!is_indirect) {
                *queue.read_addr += acb.size();
                *queue.read_addr %= queue.ring_size_dw;
            }
            break;
        }

        if (header->type == 2) {
            // Type-2 packet are used for padding purposes
            next_dw_off = 1;
            acb = NextPacket(acb, next_dw_off);
            if constexpr (!is_indirect) {
                *queue.read_addr += next_dw_off;
                *queue.read_addr %= queue.ring_size_dw;
            }
            continue;
        }

        if (header->type != 3) {
            // No other types of packets were spotted so far
            if (AcbGarbage("not a PM4 packet", vqid, is_indirect, acb.data(), acb.size(), base_addr,
                           is_indirect ? 0u : *queue.read_addr, is_indirect ? 0u : queue.ring_size_dw)) {
                if constexpr (!is_indirect) {
                    *queue.read_addr += static_cast<u32>(acb.size());
                    *queue.read_addr %= queue.ring_size_dw;
                }
                break;
            }
            UNREACHABLE_MSG("Invalid PM4 type {}", header->type.Value());
        }

        const PM4ItOpcode opcode = header->type3.opcode;

        // tlg: TLG_DCB_STATS, the packet itself (ProcessCommands above is counted apart).
        // Destroyed at the end of the iteration, including its early exits.
        struct StepTimer {
            Vulkan::Rasterizer* rasterizer;
            u32 slot;
            u64 start;
            u64 outer_children;
            StepTimer(Vulkan::Rasterizer* rasterizer_, u32 slot_)
                : rasterizer{rasterizer_}, slot{slot_}, start{rasterizer_ ? Common::CpuCycles() : 0},
                  outer_children{std::exchange(compute_child_cycles, u64{0})} {}
            ~StepTimer() {
                if (!rasterizer) {
                    return;
                }
                // A packet that runs nested packets (IndirectBuffer re-enters this loop)
                // reports its own time only; the nested ones report theirs under their own
                // opcode, so the steps of a window add up to the queue, not to more.
                const u64 total = Common::CpuCycles() - start;
                rasterizer->AddComputeStep(slot, total - std::min(total, compute_child_cycles));
                compute_child_cycles = outer_children + total;
            }
        } const step_timer{step_stats ? rasterizer : nullptr, static_cast<u32>(opcode)};
        // tlg: compute work uses the caches: without PipelinedCompute every packet first waits
        // for the draw recording thread to run dry.
        const bool pipelined = rasterizer && !TlgToggle::Disabled(TlgToggle::PipelinedCompute);
        if (!pipelined) {
            if (rasterizer) {
                rasterizer->DrainDrawPipe(Vulkan::DrawPipe::ReasonCompute);
            }
        } else if (!PipelinedComputeOpcode(opcode)) {
            rasterizer->DrainDrawPipe(static_cast<u32>(opcode));
        }

        const auto* it_body = reinterpret_cast<const u32*>(header) + 1;
        if (Vulkan::FrameRecord::Active()) [[unlikely]] {
            Vulkan::FrameRecord::Packet(static_cast<int>(vqid), header, nullptr);
        }
        switch (opcode) {
        case PM4ItOpcode::Nop: {
            const auto* nop = reinterpret_cast<const PM4CmdNop*>(header);
            break;
        }
        case PM4ItOpcode::IndirectBuffer: {
            const auto* indirect_buffer = reinterpret_cast<const PM4CmdIndirectBuffer*>(header);
            auto task = ProcessCompute<true>(
                {indirect_buffer->Address<const u32>(), indirect_buffer->ib_size}, vqid);
            RESUME_ASC(task, vqid);

            while (!task.handle.done()) {
                YIELD_ASC(vqid);
                RESUME_ASC(task, vqid);
            }
            // tlg: BP01 (shadPS4 #5258) free the finished nested task frame
            if (Common::Backports::On(Common::Backports::Id::IndirectFrameLeak)) {
                Common::Backports::Hit(Common::Backports::Id::IndirectFrameLeak);
                task.handle.destroy();
            }
            break;
        }
        case PM4ItOpcode::DmaData: {
            acb_sync_pending = true;
            const auto* dma_data = reinterpret_cast<const PM4DmaData*>(header);
            if (dma_data->dst_addr_lo == 0x3022C || !rasterizer) {
                break;
            }
            AcbPacket(fmt::format("dma[src{},dst{}]", u32(dma_data->src_sel), u32(dma_data->dst_sel)).c_str());
            ASSERT(dma_data->command.das == 0);
            if (pipelined) {
                const bool to_memory = dma_data->dst_sel == DmaDataDst::Memory ||
                                       dma_data->dst_sel == DmaDataDst::MemoryUsingL2;
                const bool from_memory = dma_data->src_sel == DmaDataSrc::Memory ||
                                         dma_data->src_sel == DmaDataSrc::MemoryUsingL2;
                const VAddr dst_addr = dma_data->DstAddress<VAddr>();
                const auto* patched =
                    reinterpret_cast<const PM4Header*>(dst_addr - sizeof(PM4Header));
                if (from_memory && to_memory && dst_addr >= base_addr &&
                    dst_addr < base_addr + acb_size &&
                    dma_data->NumBytes() == sizeof(PM4CmdDispatchIndirect::GroupDimensions) &&
                    patched->type == 3 && patched->type3.opcode == PM4ItOpcode::DispatchDirect) {
                    indirect_patches.emplace_back(patched, dma_data->SrcAddress<VAddr>());
                    break;
                }
                // In order with the draws and dispatches (on the draw recording thread).
                if (rasterizer->RunInOrder(&RunAcbDmaData, dma_data, sizeof(PM4DmaData),
                                           TlgToggle::PipelinedMemoryWrites) &&
                    to_memory) {
                    rasterizer->NotePendingGpuWrite(dst_addr, dma_data->NumBytes());
                }
                break;
            }
            if (dma_data->src_sel == DmaDataSrc::Data && dma_data->dst_sel == DmaDataDst::Gds) {
                rasterizer->FillBuffer(dma_data->dst_addr_lo, dma_data->NumBytes(), dma_data->data,
                                       true);
            } else if ((dma_data->src_sel == DmaDataSrc::Memory ||
                        dma_data->src_sel == DmaDataSrc::MemoryUsingL2) &&
                       dma_data->dst_sel == DmaDataDst::Gds) {
                rasterizer->CopyBuffer(dma_data->dst_addr_lo, dma_data->SrcAddress<VAddr>(),
                                       dma_data->NumBytes(), true, false);
            } else if (dma_data->src_sel == DmaDataSrc::Data &&
                       (dma_data->dst_sel == DmaDataDst::Memory ||
                        dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
                rasterizer->FillBuffer(dma_data->DstAddress<VAddr>(), dma_data->NumBytes(),
                                       dma_data->data, false);
            } else if (dma_data->src_sel == DmaDataSrc::Gds &&
                       (dma_data->dst_sel == DmaDataDst::Memory ||
                        dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
                rasterizer->CopyBuffer(dma_data->DstAddress<VAddr>(), dma_data->src_addr_lo,
                                       dma_data->NumBytes(), false, true);
            } else if ((dma_data->src_sel == DmaDataSrc::Memory ||
                        dma_data->src_sel == DmaDataSrc::MemoryUsingL2) &&
                       (dma_data->dst_sel == DmaDataDst::Memory ||
                        dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
                const u32 num_bytes = dma_data->NumBytes();
                const VAddr src_addr = dma_data->SrcAddress<VAddr>();
                const VAddr dst_addr = dma_data->DstAddress<VAddr>();
                const PM4Header* header =
                    reinterpret_cast<const PM4Header*>(dst_addr - sizeof(PM4Header));
                if (dst_addr >= base_addr && dst_addr < base_addr + acb_size &&
                    num_bytes == sizeof(PM4CmdDispatchIndirect::GroupDimensions) &&
                    header->type == 3 && header->type3.opcode == PM4ItOpcode::DispatchDirect) {
                    indirect_patches.emplace_back(header, src_addr);
                } else {
                    rasterizer->CopyBuffer(dst_addr, src_addr, num_bytes, false, false);
                }
            } else {
                UNREACHABLE_MSG("WriteData src_sel = {}, dst_sel = {}", u32(dma_data->src_sel),
                                u32(dma_data->dst_sel));
            }
            break;
        }
        case PM4ItOpcode::AcquireMem: {
            acb_sync_pending = true;
            AcbPacket("acquire_mem");
            break;
        }
        case PM4ItOpcode::Rewind: {
            if (!rasterizer) {
                break;
            }
            const PM4CmdRewind* rewind = reinterpret_cast<const PM4CmdRewind*>(header);
            while (!rewind->Valid()) {
                YIELD_ASC(vqid);
            }
            break;
        }
        case PM4ItOpcode::SetShReg: {
            const auto* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
            const auto set_size = (header->type3.NumWords() - 1) * sizeof(u32);

            if (set_data->reg_offset >= 0x200 &&
                set_data->reg_offset <= (0x200 + sizeof(ComputeProgram) / 4)) {
                ASSERT(set_size <= sizeof(ComputeProgram));
                auto* addr = reinterpret_cast<u32*>(&mapped_queues[vqid + 1].cs_state) +
                             (set_data->reg_offset - 0x200);
                std::memcpy(addr, header + 2, set_size);
            } else {
                std::memcpy(&regs.reg_array[Regs::ShRegWordOffset + set_data->reg_offset],
                            header + 2, set_size);
                // tlg: interleaves with the graphics stream at an unpredictable point, so
                // draw-preparation workers cannot reproduce it: make their checksums differ.
                gfx_reg_checksum = HashRegisterPacket(gfx_reg_checksum ^ 0xA5C0A5C0A5C0ull,
                                                      reinterpret_cast<const u32*>(header),
                                                      header->type3.NumWords() + 1);
            }
            break;
        }
        case PM4ItOpcode::SetQueueReg: {
            const auto* set_data = reinterpret_cast<const PM4CmdSetQueueReg*>(header);
            LOG_WARNING(Render, "Encountered compute SetQueueReg: vqid = {}, reg_offset = {:#x}",
                        set_data->vqid.Value(), set_data->reg_offset.Value());
            break;
        }
        case PM4ItOpcode::DispatchDirect: {
            const auto* dispatch_direct = reinterpret_cast<const PM4CmdDispatchDirect*>(header);
            if (auto it = std::ranges::find(indirect_patches, header, &IndirectPatch::header);
                it != indirect_patches.end()) {
                const auto size = sizeof(PM4CmdDispatchIndirect::GroupDimensions);
                rasterizer->next_dispatch_flags = AcbDispatchFlags(vqid);
                rasterizer->DispatchIndirect(it->indirect_addr, 0, size);
                break;
            }
            auto& cs_program = GetCsRegs();
            cs_program.dim_x = dispatch_direct->dim_x;
            cs_program.dim_y = dispatch_direct->dim_y;
            cs_program.dim_z = dispatch_direct->dim_z;
            cs_program.dispatch_initiator = dispatch_direct->dispatch_initiator;
            if (DebugState.DumpingCurrentReg()) {
                DebugState.PushRegsDumpCompute(base_addr, reinterpret_cast<uintptr_t>(header),
                                               cs_program);
            }
            if (!rasterizer || (cs_program.dispatch_initiator & 1) == 0) {
                break;
            }
            const auto cmd_address = reinterpret_cast<const void*>(header);
            rasterizer->ScopeMarker("asc[{}]:{}:DispatchDirect",
                                    fmt::make_format_args(vqid, cmd_address),
                                    [&] {
                                        rasterizer->next_dispatch_flags = AcbDispatchFlags(vqid);
                                        rasterizer->DispatchDirect();
                                    });
            break;
        }
        case PM4ItOpcode::DispatchIndirect: {
            const auto* dispatch_indirect =
                reinterpret_cast<const PM4CmdDispatchIndirectMec*>(header);
            auto& cs_program = GetCsRegs();
            const auto ib_address = dispatch_indirect->Address<VAddr>();
            const auto size = sizeof(PM4CmdDispatchIndirect::GroupDimensions);
            if (DebugState.DumpingCurrentReg()) {
                DebugState.PushRegsDumpCompute(base_addr, reinterpret_cast<uintptr_t>(header),
                                               cs_program);
            }
            if (!rasterizer || (cs_program.dispatch_initiator & 1) == 0) {
                break;
            }
            const auto cmd_address = reinterpret_cast<const void*>(header);
            rasterizer->ScopeMarker("asc[{}]:{}:DispatchIndirect",
                                    fmt::make_format_args(vqid, cmd_address),
                                    [&] {
                                        rasterizer->next_dispatch_flags = AcbDispatchFlags(vqid);
                                        rasterizer->DispatchIndirect(ib_address, 0, size);
                                    });
            break;
        }
        case PM4ItOpcode::WriteData: {
            acb_sync_pending = true;
            AcbPacket("write_data");
            const auto* write_data = reinterpret_cast<const PM4CmdWriteData*>(header);
            ASSERT(write_data->dst_sel.Value() == 2 || write_data->dst_sel.Value() == 5);
            ASSERT(!write_data->wr_one_addr.Value());
            const u32 data_size = (header->type3.count.Value() - 2) * 4;
            if (pipelined) {
                // In order with the draws and dispatches (on the draw recording thread).
                if (rasterizer->RunInOrder(&RunWriteData, header,
                                           (header->type3.count.Value() + 1) * sizeof(u32),
                                           TlgToggle::PipelinedMemoryWrites)) {
                    rasterizer->NotePendingGpuWrite(write_data->Address<VAddr>(), data_size);
                }
                break;
            }
            // tlg: copies deferred to the recording thread precede writes the guest sees, and
            // so do graphics fences deferred to it (the pipe was drained before this packet).
            if (rasterizer) {
                rasterizer->WaitHostCopies();
                rasterizer->WaitDeferredSignals();
            }
            std::memcpy(write_data->Address<void*>(), write_data->data, data_size);
            break;
        }
        case PM4ItOpcode::MemSemaphore: {
            acb_sync_pending = true;
            AcbPacket("mem_semaphore");
            const auto* mem_semaphore = reinterpret_cast<const PM4CmdMemSemaphore*>(header);
            if (mem_semaphore->IsSignaling()) {
                mem_semaphore->Signal();
            } else {
                while (!mem_semaphore->Signaled()) {
                    YIELD_ASC(vqid);
                }
                mem_semaphore->Decrement();
            }
            break;
        }
        case PM4ItOpcode::WaitRegMem: {
            acb_sync_pending = true;
            const auto* wait_reg_mem = reinterpret_cast<const PM4CmdWaitRegMem*>(header);
            ASSERT(wait_reg_mem->engine.Value() == PM4CmdWaitRegMem::Engine::Me);
            // tlg: a fence handed to the draw recording thread counts as written here too, as on
            // the graphics queue: compute work is recorded on the same in-order queue.
            bool wait_from_compute = false;
            if (u32 value; AcbFenceWaits() && pipelined &&
                           wait_reg_mem->mem_space.Value() == PM4CmdWaitRegMem::MemSpace::Memory &&
                           PendingFenceValue(wait_reg_mem->Address<VAddr>(), value, &wait_from_compute) &&
                           wait_reg_mem->TestValue(value)) {
                AcbPacket(wait_from_compute ? "wait_met_by_compute_fence" : "wait_met_by_graphics_fence");
                // A graphics fence in stream order: with its own queue, this queue must wait for
                // the graphics work before it.
                if (!wait_from_compute) {
                    rasterizer->RunInOrder(&RunAcbAfterMainWork, &wait_from_compute, 1);
                }
                break;
            }
            AcbPacket(wait_reg_mem->Test(regs.reg_array) ? "wait_met_now" : "wait_had_to_wait");
            while (!wait_reg_mem->Test(regs.reg_array)) {
                // tlg: the value may come from a fence the recording thread has yet to write.
                if (pipelined && !rasterizer->DrawPipeIdle()) {
                    rasterizer->DrainDrawPipe(static_cast<u32>(opcode));
                    continue;
                }
                YIELD_ASC(vqid);
            }
            break;
        }
        case PM4ItOpcode::ReleaseMem: {
            // tlg: TLG_ACB_RELEASE_SYNC=0 (experiment): a RELEASE_MEM only signals when the work before it is done;
            // on GCN the dispatches after it do not wait for it. Off: the next dispatch keeps the unordered run.
            static const bool release_sync = [] {
                const char* v = std::getenv("TLG_ACB_RELEASE_SYNC");
                return !(v && *v == '0');
            }();
            if (release_sync) {
                acb_sync_pending = true;
            }
            AcbPacket(fmt::format("release_mem[data{},int{}]",
                                  u32(reinterpret_cast<const PM4CmdReleaseMem*>(header)->data_sel.Value()),
                                  u32(reinterpret_cast<const PM4CmdReleaseMem*>(header)->int_sel.Value())).c_str());
            if (pipelined) {
                ComputeReleaseMem task;
                std::memcpy(task.packet, header, sizeof(task.packet));
                task.pipe_id = queue.pipe_id;
                task.main_routed = Liverpool::AcbMainVqid(vqid);
                task.seen_ns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
                rasterizer->RunInOrder(&RunComputeReleaseMem, &task, sizeof(task));
                // tlg: its label is known to the waits in stream order (AcbFenceWaits).
                const auto* release = reinterpret_cast<const PM4CmdReleaseMem*>(header);
                if (AcbFenceWaits() && (release->data_sel.Value() == DataSelect::Data32Low ||
                                        release->data_sel.Value() == DataSelect::Data64)) {
                    const u32 bytes = release->data_sel.Value() == DataSelect::Data64 ? 8 : 4;
                    pending_fences.push_back({release->Address<VAddr>(), release->DataQWord(),
                                              bytes, rasterizer->DrawPipeHead(), true});
                }
                break;
            }
            // tlg: copies deferred to the recording thread precede writes the guest sees, and
            // so do graphics fences deferred to it (the pipe was drained before this packet).
            if (rasterizer) {
                rasterizer->WaitHostCopies();
                rasterizer->WaitDeferredSignals();
            }
            const auto* release_mem = reinterpret_cast<const PM4CmdReleaseMem*>(header);
            if (rasterizer) {
                rasterizer->ProcessDownloadImages();
                rasterizer->EagerCopyAtFence();
            }
            release_mem->SignalFence(
                [pipe_id = queue.pipe_id] {
                    Platform::IrqC::Instance()->Signal(static_cast<Platform::InterruptId>(pipe_id));
                },
                [this](VAddr dst, u16 gds_index, u16 num_dwords) {
                    rasterizer->CopyBuffer(dst, gds_index, num_dwords * sizeof(u32), false, true);
                });
            break;
        }
        case PM4ItOpcode::EventWrite: {
            acb_sync_pending = true;
            AcbPacket("event_write");
            // const auto* event = reinterpret_cast<const PM4CmdEventWrite*>(header);
            break;
        }
        default:
            if (AcbGarbage("unknown PM4 opcode", vqid, is_indirect, acb.data(), acb.size(), base_addr,
                           is_indirect ? 0u : *queue.read_addr, is_indirect ? 0u : queue.ring_size_dw)) {
                next_dw_off = static_cast<u32>(acb.size());   // skip the rest of the submission
                break;
            }
            UNREACHABLE_MSG("Unknown PM4 type 3 opcode {:#x} with count {}",
                            static_cast<u32>(opcode), header->type3.NumWords());
        }

        acb = NextPacket(acb, next_dw_off);

        if constexpr (!is_indirect) {
            *queue.read_addr += next_dw_off;
            *queue.read_addr %= queue.ring_size_dw;
        }
    }

    FIBER_EXIT;
}

Liverpool::CmdBuffer Liverpool::CopyCmdBuffers(std::span<const u32> dcb, std::span<const u32> ccb) {
    auto& queue = mapped_queues[GfxQueueId];
    ASSERT_MSG(queue.dcb_buffer.capacity() >= queue.dcb_buffer_offset + dcb.size(),
               "dcb copy buffer out of reserved space");
    ASSERT_MSG(queue.ccb_buffer.capacity() >= queue.ccb_buffer_offset + ccb.size(),
               "ccb copy buffer out of reserved space");

    queue.dcb_buffer.resize(
        std::max(queue.dcb_buffer.size(), queue.dcb_buffer_offset + dcb.size()));
    queue.ccb_buffer.resize(
        std::max(queue.ccb_buffer.size(), queue.ccb_buffer_offset + ccb.size()));

    const u32 prev_dcb_buffer_offset = queue.dcb_buffer_offset;
    const u32 prev_ccb_buffer_offset = queue.ccb_buffer_offset;
    if (!dcb.empty()) {
        std::memcpy(queue.dcb_buffer.data() + queue.dcb_buffer_offset, dcb.data(),
                    dcb.size_bytes());
        queue.dcb_buffer_offset += dcb.size();
        dcb = std::span<const u32>{queue.dcb_buffer.begin() + prev_dcb_buffer_offset,
                                   queue.dcb_buffer.begin() + queue.dcb_buffer_offset};
    }

    if (!ccb.empty()) {
        std::memcpy(queue.ccb_buffer.data() + queue.ccb_buffer_offset, ccb.data(),
                    ccb.size_bytes());
        queue.ccb_buffer_offset += ccb.size();
        ccb = std::span<const u32>{queue.ccb_buffer.begin() + prev_ccb_buffer_offset,
                                   queue.ccb_buffer.begin() + queue.ccb_buffer_offset};
    }

    return std::make_pair(dcb, ccb);
}

void Liverpool::SubmitGfx(std::span<const u32> dcb, std::span<const u32> ccb) {
    auto& queue = mapped_queues[GfxQueueId];

    if (EmulatorSettings.IsCopyGpuBuffers()) {
        std::tie(dcb, ccb) = CopyCmdBuffers(dcb, ccb);
    }

    // The copy for the draw preparation workers is made before taking the queue lock, which
    // the GPU thread needs to pick up work.
    auto* draw_prep = rasterizer ? &rasterizer->GetDrawPreparation() : nullptr;
    auto prep_submission = draw_prep ? draw_prep->Build(dcb) : nullptr;
    {
        // Numbering, enqueueing and queueing under one lock keep the three orders identical.
        std::scoped_lock lock{queue.m_access};
        u64 seq = NoSeq;
        if (draw_prep) {
            seq = gfx_submit_seq++;
            draw_prep->Enqueue(seq, std::move(prep_submission));
        }
        auto task = ProcessGraphics(dcb, ccb, seq);
        queue.submits.emplace(task.handle);
    }

    std::scoped_lock lk{submit_mutex};
    ++num_submits;
    work_retired = false;
    submit_cv.notify_one();
}

void Liverpool::SubmitAsc(u32 gnm_vqid, std::span<const u32> acb) {
    ASSERT_MSG(gnm_vqid > 0 && gnm_vqid < NumTotalQueues, "Invalid virtual ASC queue index");
    auto& queue = mapped_queues[gnm_vqid];

    const auto vqid = gnm_vqid - 1;
    static const bool frame_sync = [] {
        const char* v = std::getenv("TLG_ACB_FRAME_SYNC");
        return v && (*v == '1' || *v == '2' || *v == '3');
    }();
    const auto& task = ProcessCompute(acb, vqid, frame_sync ? tlg_flips_submitted.load(std::memory_order_acquire) : 0);
    // Counted before the command processor can see (and complete) the submission.
    asc_submits.fetch_add(1, std::memory_order_relaxed);
    {
        std::scoped_lock lock{queue.m_access};
        queue.submits.emplace(task.handle);
    }

    std::scoped_lock lk{submit_mutex};
    num_mapped_queues = std::max(num_mapped_queues, gnm_vqid + 1);
    ++num_submits;
    work_retired = false;
    submit_cv.notify_one();
}

} // namespace AmdGpu
