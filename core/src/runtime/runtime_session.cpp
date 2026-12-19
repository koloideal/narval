#include <narval/runtime/runtime_session.h>
#include <unordered_set>
#include <chrono>

#include <algorithm>
#include <sstream>

namespace narval {

namespace {

bool trace_api_enabled() {
    static const bool enabled = std::getenv("NARVAL_TRACE_API") != nullptr;
    return enabled;
}

} // namespace
namespace {

std::size_t align_up_size(std::size_t value, std::size_t alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

Error runtime_error(ErrorCode code, std::string message) {
    return Error::make(code, "runtime: " + std::move(message));
}

std::string hex32(std::uint32_t value) {
    std::ostringstream out;
    out << "0x" << std::hex << value;
    return out.str();
}

} // namespace

Result<std::unique_ptr<RuntimeSession>> RuntimeSession::create(
    std::span<const std::byte> fap_bytes,
    CpuEngine& cpu,
    GuestMemory& memory,
    const ApiCatalog& catalog,
    const ApiDispatcher& dispatcher,
    FapLoadOptions load_options,
    RuntimeMemoryOptions memory_options,
    GuestPtr entry_args) {
    load_options.section_start_alignment = std::max<std::size_t>(load_options.section_start_alignment, 4096);
    auto image_result = FapImageLoader::load(fap_bytes, memory, catalog, load_options);
    if(!image_result) {
        return Result<std::unique_ptr<RuntimeSession>>::failure(image_result.error());
    }
    auto image = std::move(image_result.value());

    if(image.package.manifest.is_plugin()) {
        FapImageLoader::unload(image, memory);
        return Result<std::unique_ptr<RuntimeSession>>::failure(runtime_error(
            ErrorCode::Unsupported,
            "plugin FAPs do not have a standalone entry point yet"));
    }

    auto heap_result = GuestHeap::create(memory, memory_options.heap_base, memory_options.heap_size);
    if(!heap_result) {
        FapImageLoader::unload(image, memory);
        return Result<std::unique_ptr<RuntimeSession>>::failure(heap_result.error());
    }
    auto heap = std::move(heap_result.value());

    const std::size_t requested_stack = std::max<std::size_t>(
        image.package.manifest.stack_size,
        memory_options.minimum_stack_size);
    const std::size_t stack_size = align_up_size(requested_stack, 4096);
    auto stack_mapped = memory.map(
        memory_options.stack_base,
        stack_size,
        MemoryPermission::Read | MemoryPermission::Write,
        "guest-main-stack");
    if(!stack_mapped) {
        (void)memory.unmap(memory_options.heap_base, memory_options.heap_size);
        FapImageLoader::unload(image, memory);
        return Result<std::unique_ptr<RuntimeSession>>::failure(stack_mapped.error());
    }
    auto callback_stack_mapped = memory.map(
        memory_options.callback_stack_base,
        memory_options.callback_stack_size,
        MemoryPermission::Read | MemoryPermission::Write,
        "guest-callback-stack");
    if(!callback_stack_mapped) {
        (void)memory.unmap(memory_options.stack_base, stack_size);
        (void)memory.unmap(memory_options.heap_base, memory_options.heap_size);
        FapImageLoader::unload(image, memory);
        return Result<std::unique_ptr<RuntimeSession>>::failure(callback_stack_mapped.error());
    }
    // STM32WB55 system-memory data page: unique device id + flash/package
    // engineering bytes. Apps read them raw for identity (device_info,
    // wav_recorder). Plain read-only RAM seeded with plausible constants.
    auto sysrom_mapped = memory.map(
        GuestPtr{0x1FFF7000}, 0x2000,
        MemoryPermission::Read | MemoryPermission::Write,
        "stm32-system-data");
    if(sysrom_mapped) {
        const auto w32 = [&memory](std::uint32_t at, std::uint32_t v) {
            std::vector<std::byte> b(4);
            for(int i = 0; i < 4; ++i) b[i] = static_cast<std::byte>((v >> (8u * i)) & 0xffu);
            return memory.write(GuestPtr{at}, b);
        };
        (void)w32(0x1FFF7500, 0x0000E495); // package/reg
        (void)w32(0x1FFF7590, 0x00380034); // UID word 0
        (void)w32(0x1FFF7594, 0x4E4D5000); // UID word 1
        (void)w32(0x1FFF7598, 0x20314151); // UID word 2
        (void)w32(0x1FFF75E0, 0x00000400); // flash size: 1024 KB
    }

    // The fetch hook watches the entire thunk neighborhood rather than the
    // main image's exact span: plugin images load their own thunk windows
    // into the same neighborhood later and their hits must dispatch too.
    // Guest code never executes inside the neighborhood except on thunks, so
    // the wider watch costs nothing.
    auto thunk_region = cpu.set_api_thunk_region(
        image.api_import_plan.thunk_base,
        0x10000000 - (image.api_import_plan.thunk_base.value - 0x60000000));
    if(!thunk_region) {
        (void)memory.unmap(memory_options.callback_stack_base, memory_options.callback_stack_size);
        (void)memory.unmap(memory_options.stack_base, stack_size);
        (void)memory.unmap(memory_options.heap_base, memory_options.heap_size);
        FapImageLoader::unload(image, memory);
        return Result<std::unique_ptr<RuntimeSession>>::failure(thunk_region.error());
    }

    return Result<std::unique_ptr<RuntimeSession>>::success(std::unique_ptr<RuntimeSession>(new RuntimeSession(
        std::move(image),
        std::move(heap),
        memory_options.stack_base,
        stack_size,
        cpu,
        memory,
        dispatcher,
        memory_options,
        entry_args)));
}

RuntimeSession::RuntimeSession(
    LoadedFapImage image,
    GuestHeap heap,
    GuestPtr stack_base,
    std::size_t stack_size,
    CpuEngine& cpu,
    GuestMemory& memory,
    const ApiDispatcher& dispatcher,
    RuntimeMemoryOptions memory_options,
    GuestPtr entry_args)
    : image_(std::move(image)),
      heap_(std::move(heap)),
      stack_base_(stack_base),
      stack_size_(stack_size),
      cpu_(&cpu),
      memory_(&memory),
      dispatcher_(&dispatcher),
      memory_options_(memory_options),
      entry_args_(entry_args) {
    if(entry_args_.value == 0) {
        auto allocated = heap_.allocate(4, 4);
        if(allocated) {
            empty_args_storage_ = allocated.value().value;
        }
    }

    // In-hook fast dispatch: for allowlisted never-blocking pure-host apis the
    // handler runs inside the unicorn hook and execution resumes at lr with
    // no emu_stop/capture/restore cycle at all — the cycle whose fixed cost
    // dominated io-heavy workloads (mode7_demo: one dispatch per ~35 guest
    // instructions). Handlers not on the list, and any call that blocks, fall
    // back to the classic stop path unchanged. The list is deliberately
    // conservative: eligibility requires integer-only arguments (aapcs r0-r3
    // plus stack — fp argument registers are not captured in the fast path),
    // no blocking, no synchronous guest re-invocation, and no writes to
    // registers other than the r0/r1 result pair.
    static const std::unordered_set<std::string> fast_eligible = {
        "storage_file_read", "storage_file_write", "storage_file_seek",
        "storage_file_tell", "storage_file_size", "storage_file_eof",
        "storage_file_is_open",
        "malloc", "free", "calloc", "realloc",
        "memcpy", "memmove", "memset", "memcmp", "strlen", "strcmp",
        "strncmp", "strncpy", "strcpy",
        // Canvas drawing dominates classic dispatch counts in every
        // framebuffer-heavy game measured (tetris: canvas_draw_dot 445k and
        // canvas_set_color 223k of 856k classic dispatches in 4s). Pure host
        // framebuffer state mutation, integer/pointer arguments only.
        "canvas_set_color", "canvas_draw_dot", "canvas_draw_rframe",
        "canvas_draw_line", "canvas_draw_box", "canvas_draw_frame",
        "canvas_draw_str", "canvas_draw_str_aligned", "canvas_draw_circle",
        "canvas_draw_disc", "canvas_draw_triangle", "canvas_draw_icon",
        "canvas_draw_xbm", "canvas_clear", "canvas_set_font",
        "canvas_width", "canvas_height", "canvas_set_bitmap_mode",
        // Blocking-capable but safe by construction: the synchronous-success
        // path completes in-hook; contention/empty-queue arms a wait and the
        // fallback path handles it exactly like the classic flow.
        "furi_mutex_acquire", "furi_mutex_release",
        "furi_message_queue_get", "furi_message_queue_put",
        // Frame-commit notification — host-side dirty marking.
        "view_port_update",
    };
    cpu.set_fast_thunk_handler([this](const ThunkFastRegs& regs) -> FastThunkResult {
        FastThunkResult result;
        const std::string* name = dispatcher_->peek_placement_name(
            image_.api_import_plan, GuestPtr{regs.thunk_pc});
        if(name == nullptr || fast_eligible.find(*name) == fast_eligible.end()) {
            return result;
        }
        fast_context_ = CpuContext{};
        fast_context_.r[0] = regs.r[0];
        fast_context_.r[1] = regs.r[1];
        fast_context_.r[2] = regs.r[2];
        fast_context_.r[3] = regs.r[3];
        fast_context_.sp = regs.sp;
        fast_context_.lr = regs.lr;
        fast_context_.pc = regs.thunk_pc;
        if(trace_api_enabled()) {
            fprintf(stderr, "[api-fast] %s r0=%08x r1=%08x r2=%08x r3=%08x lr=%08x sp=%08x\n",
                name->c_str(), regs.r[0], regs.r[1], regs.r[2], regs.r[3], regs.lr, regs.sp);
        }
        auto dispatched = dispatcher_->dispatch(
            image_.api_import_plan,
            GuestPtr{regs.thunk_pc},
            fast_context_,
            *memory_);
        if(!dispatched) return result;
        if(dispatched.value().placement_name != nullptr) {
            trail_record(*dispatched.value().placement_name, fast_context_);
        }
        if(dispatched.value().block_requested) {
            // The handler ran and armed its wait — the classic path must not
            // dispatch it again. Execution stops as usual; execute_context
            // consumes the slot.
            pending_fast_outcome_ = std::move(dispatched.value());
            return result;
        }
        if(trace_api_enabled() && std::getenv("NARVAL_TRACE_RESULTS") != nullptr) {
            fprintf(stderr, "  -> r0=%08x\n", fast_context_.r[0]);
        }
        result.handled = true;
        result.r0 = fast_context_.r[0];
        if(fast_context_.r[1] != regs.r[1]) {
            result.has_r1 = true;
            result.r1 = fast_context_.r[1];
        }
        return result;
    });
}

RuntimeSession::~RuntimeSession() {
    // The engine can outlive the session — never leave it holding a handler
    // closure that captures this.
    if(cpu_ != nullptr) cpu_->set_fast_thunk_handler(nullptr);
    if(memory_ == nullptr) return;
    (void)memory_->unmap(memory_options_.callback_stack_base, memory_options_.callback_stack_size);
    (void)memory_->unmap(stack_base_, stack_size_);
    (void)memory_->unmap(heap_.base(), heap_.size());
    FapImageLoader::unload(image_, *memory_);
}

void RuntimeSession::trail_record(std::string label, const CpuContext& context) {
    trail_.push_back(TrailEntry{std::move(label), context.pc, context.sp, context.lr});
    if(trail_.size() > 24) trail_.pop_front();
}

std::string RuntimeSession::trail_dump() const {
    std::string out;
    for(const auto& entry : trail_) {
        out += " | ";
        out += entry.label;
        out += " pc=";
        out += hex32(entry.pc);
        out += " sp=";
        out += hex32(entry.sp);
        out += " lr=";
        out += hex32(entry.lr);
    }
    return out;
}

Result<RuntimeSliceResult> RuntimeSession::execute_context(CpuContext& context, std::uint64_t max_instructions) {
    RuntimeSliceResult result;
    std::uint64_t remaining = max_instructions;
    std::uint64_t executed_total = 0;
    trail_record("exec", context);

    // emu-vs-host decomposition behind NARVAL_PERF: the answer decides whether
    // optimization effort belongs in emulation throughput or in the dispatch
    // machinery around it.
    static const bool perf_trace = std::getenv("NARVAL_PERF") != nullptr;
    static double perf_emu_ms = 0, perf_host_ms = 0;
    static std::uint64_t perf_dispatches = 0;
    static std::chrono::steady_clock::time_point perf_window = std::chrono::steady_clock::now();

    static double perf_regops_ms = 0, perf_dispatch_ms = 0;
    // Post-capture pre-dispatch register snapshot: at the next iteration's
    // restore, qemu still holds exactly this state (nothing but the dispatch
    // ran in between, and dispatches mutate only the context copy) — the
    // engine diffs against it and skips unchanged registers. Reset on any
    // path where execution doesn't immediately continue the same context.
    std::optional<CpuContext> dispatch_baseline;
    while(remaining != 0) {
        const auto iter_t0 = perf_trace ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        double iter_emu_ms = 0;
        double iter_reg_ms = 0;
        (void)iter_emu_ms;
        if(perf_trace && perf_dispatches != 0 &&
           std::chrono::duration<double>(std::chrono::steady_clock::now() - perf_window).count() >= 5.0) {
            const double host_only = perf_host_ms - perf_emu_ms;
            fprintf(stderr,
                "[perf-exec] emu=%.0fms host-dispatch=%.0fms dispatches=%llu host/dispatch=%.1fus regops/dispatch=%.1fus service/dispatch=%.1fus\n",
                perf_emu_ms, host_only, static_cast<unsigned long long>(perf_dispatches),
                perf_dispatches ? host_only * 1000.0 / perf_dispatches : 0.0,
                perf_dispatches ? perf_regops_ms * 1000.0 / perf_dispatches : 0.0,
                perf_dispatches ? perf_dispatch_ms * 1000.0 / perf_dispatches : 0.0);
            perf_regops_ms = perf_dispatch_ms = 0;
            perf_emu_ms = perf_host_ms = 0;
            perf_dispatches = 0;
            perf_window = std::chrono::steady_clock::now();
        }
        const auto reg_t0 = perf_trace ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        auto restored = cpu_->restore(context, dispatch_baseline ? &*dispatch_baseline : nullptr);
        if(!restored) return Result<RuntimeSliceResult>::failure(restored.error());
        dispatch_baseline.reset();
        if(perf_trace) iter_reg_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - reg_t0).count();

        RunBudget budget;
        budget.max_instructions = remaining;
        budget.stop_pc = memory_options_.magic_return_pc;
        budget.has_stop_pc = true;
        const auto emu_t0 = perf_trace ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        auto run = cpu_->run_slice(budget);
        if(perf_trace) {
            const double emu_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - emu_t0).count();
            perf_emu_ms += emu_ms;
            iter_emu_ms += emu_ms;
        }
        if(!run) return Result<RuntimeSliceResult>::failure(run.error());

        const auto cap_t0 = perf_trace ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        auto captured = cpu_->capture();
        if(perf_trace) iter_reg_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - cap_t0).count();
        if(!captured) return Result<RuntimeSliceResult>::failure(captured.error());
        context = captured.value();
        if(run.value().reason == RunStopReason::ApiThunkHit) {
            dispatch_baseline = context;
        }
        executed_total += run.value().instructions_executed;
        if(run.value().instructions_executed <= remaining) {
            remaining -= run.value().instructions_executed;
        } else {
            remaining = 0;
        }

        if(run.value().reason == RunStopReason::Finished) {
            result.status = RuntimeSliceStatus::Finished;
            result.instructions_executed = executed_total;
            result.return_value = context.r[0];
            return Result<RuntimeSliceResult>::success(result);
        }
        if(run.value().reason == RunStopReason::BudgetExhausted) {
            result.status = RuntimeSliceStatus::Suspended;
            result.instructions_executed = executed_total;
            return Result<RuntimeSliceResult>::success(result);
        }
        if(run.value().reason != RunStopReason::ApiThunkHit) {
            std::string diagnostic =
                std::string("guest execution stopped: ") + to_string(run.value().reason) +
                " at pc " + hex32(run.value().pc) +
                (run.value().diagnostic ? " (" + *run.value().diagnostic + ")" : "");
            if(run.value().fault_address != 0) {
                // Nearest variable placement below the fault — catches reads
                // past a variable backing's end as well as hits inside it.
                const ApiImportPlacement* nearest = nullptr;
                for(const auto& placement : image_.api_import_plan.placements) {
                    const std::uint32_t base = placement.resolved_address.value;
                    if(base <= run.value().fault_address &&
                       (nearest == nullptr || base > nearest->resolved_address.value)) {
                        nearest = &placement;
                    }
                }
                if(nearest != nullptr &&
                   run.value().fault_address - nearest->resolved_address.value < 0x800) {
                    diagnostic += " [nearest import '" + nearest->name + "' +0x" +
                        hex32(run.value().fault_address - nearest->resolved_address.value).substr(2) + "]";
                }
            }
            diagnostic += " [trail" + trail_dump() + "]";
            return Result<RuntimeSliceResult>::failure(runtime_error(ErrorCode::IoFailure, diagnostic));
        }

        if(trace_api_enabled()) {
            static const bool dump_imports = std::getenv("NARVAL_DUMP_IMPORTS") != nullptr;
            if(dump_imports) {
                for(const auto& p : image_.api_import_plan.placements) {
                    if(p.kind == ApiSymbolKind::Variable) {
                        fprintf(stderr, "[var] %s @0x%08x size=%zu\n",
                            p.name.c_str(), p.resolved_address.value, p.backing_size);
                    }
                }
            }
            for(const auto& placement : image_.api_import_plan.placements) {
                const std::uint32_t even = placement.resolved_address.value & ~1u;
                if(even == (run.value().pc & ~1u)) {
                    fprintf(stderr, "[api] %s r0=%08x r1=%08x r2=%08x r3=%08x r4=%08x r5=%08x lr=%08x sp=%08x\n",
                        placement.name.c_str(), context.r[0], context.r[1], context.r[2], context.r[3],
                        context.r[4], context.r[5], context.lr, context.sp);
                    break;
                }
            }
        }

        if(perf_trace) {
            ++perf_dispatches;
            perf_regops_ms += iter_reg_ms;
        }
        const auto disp_t0 = perf_trace ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        Result<ApiDispatchOutcome> dispatched = Result<ApiDispatchOutcome>::failure(
            Error::make(ErrorCode::Unimplemented, "dispatch result unset"));
        if(pending_fast_outcome_) {
            // Fast-path handler already ran this call inside the hook and it
            // blocked — the slot IS the dispatch outcome.
            dispatched = Result<ApiDispatchOutcome>::success(std::move(*pending_fast_outcome_));
            pending_fast_outcome_.reset();
        } else {
            dispatched = dispatcher_->dispatch(
                image_.api_import_plan,
                GuestPtr{run.value().pc},
                context,
                *memory_);
        }
        if(!dispatched) return Result<RuntimeSliceResult>::failure(dispatched.error());
        // The dispatch resolved the placement through its cache — recording
        // the trail from the outcome is what keeps this loop free of the
        // per-dispatch placement scan the cache replaced.
        if(dispatched.value().placement_name != nullptr) {
            trail_record(*dispatched.value().placement_name, context);
        }
        if(trace_api_enabled() && std::getenv("NARVAL_TRACE_RESULTS") != nullptr) {
            fprintf(stderr, "  -> r0=%08x\n", context.r[0]);
        }

        if(perf_trace) {
            const double iter_total = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - iter_t0).count();
            perf_host_ms += iter_total - iter_emu_ms;
        }
        if(perf_trace) {
            perf_dispatch_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - disp_t0).count();
        }
        if(dispatched.value().block_requested) {
            result.status = RuntimeSliceStatus::Blocked;
            result.instructions_executed = executed_total;
            result.wait = *dispatched.value().wait;
            result.result_when_woken = dispatched.value().result_when_woken;
            return Result<RuntimeSliceResult>::success(result);
        }
    }

    result.status = RuntimeSliceStatus::Suspended;
    result.instructions_executed = executed_total;
    return Result<RuntimeSliceResult>::success(result);
}

Result<RuntimeSliceResult> RuntimeSession::run_slice(std::uint64_t max_instructions) {
    if(failed_) {
        return Result<RuntimeSliceResult>::failure(runtime_error(ErrorCode::InvalidArgument, failure_diagnostic_));
    }
    if(max_instructions == 0) {
        return Result<RuntimeSliceResult>::failure(runtime_error(ErrorCode::InvalidArgument, "run slice requires non-zero instruction budget"));
    }

    RuntimeSliceResult immediate;
    if(finished_) {
        immediate.status = RuntimeSliceStatus::Finished;
        immediate.return_value = context_.r[0];
        return Result<RuntimeSliceResult>::success(immediate);
    }
    if(blocked_) {
        immediate.status = RuntimeSliceStatus::Blocked;
        immediate.wait = blocked_wait_;
        return Result<RuntimeSliceResult>::success(immediate);
    }

    if(!started_) {
        context_ = make_initial_context();
        started_ = true;
    }

    auto executed = execute_context(context_, max_instructions);
    if(!executed) {
        mark_failed(executed.error().message);
        return Result<RuntimeSliceResult>::failure(executed.error());
    }
    auto result = executed.value();
    if(result.status == RuntimeSliceStatus::Finished) {
        finished_ = true;
    } else if(result.status == RuntimeSliceStatus::Blocked) {
        blocked_ = true;
        blocked_wait_ = *result.wait;
        blocked_result_ = result.result_when_woken.value_or(0);
        if(std::getenv("NARVAL_TRACE_WAIT") != nullptr) {
            fprintf(stderr, "[wait] MAIN blocked reason=%u handle=%u sp=%x\n",
                static_cast<unsigned>(blocked_wait_->reason), blocked_wait_->object_handle, context_.sp);
        }
    }
    return Result<RuntimeSliceResult>::success(result);
}

Result<bool> RuntimeSession::pump_guest_work(std::uint64_t max_instructions) {
    if(work_queue_ == nullptr) return Result<bool>::success(false);
    auto item = work_queue_->pop();
    if(!item) return Result<bool>::success(false);

    // Stale-work lifetime gate: teardown may have freed the object this
    // callback draws or probes while the item waited in the queue. Firmware
    // never fires these because removal serializes through the owning
    // thread; the gate is that serialization, and dropping is silent because
    // the frame simply never happened — exactly like a removal that won the
    // race on hardware.
    if(item->validate && !item->validate()) {
        return Result<bool>::success(true);
    }

    CpuContext callback_context;
    const bool resuming = item->suspended_context.has_value();
    if(resuming) {
        callback_context = *item->suspended_context;
        if(item->blocked_wait) {
            // A blocking wait suspended this invocation; only resume once the
            // host-side satisfier chain reports completion, exactly like the
            // main-context path. Until then the item sleeps at the back of
            // the queue so other callbacks keep flowing.
            if(!wait_satisfier) {
                work_queue_->push(std::move(*item));
                return Result<bool>::success(true);
            }
            auto satisfied = wait_satisfier(*item->blocked_wait, callback_context);
            if(std::getenv("NARVAL_TRACE_WAIT") != nullptr) {
                fprintf(stderr, "[wait] nested eval '%s' reason=%u handle=%u satisfied=%d\n",
                    item->debug_name.c_str(), static_cast<unsigned>(item->blocked_wait->reason),
                    item->blocked_wait->object_handle, satisfied ? 1 : 0);
            }
            if(!satisfied) {
                work_queue_->push(std::move(*item));
                return Result<bool>::success(true);
            }
            item->blocked_wait.reset();
            callback_context.r[0] = *satisfied;
            // The satisfier chain completes the blocked operation fully
            // (message written out, mutex acquired, dialog result produced),
            // so resumption must continue past the call exactly like the
            // main-context wake_blocked path — re-entering the thunk would
            // re-execute the api and, for non-idempotent calls like
            // dialog_file_browser_show, spawn the object graph a second time.
            // lr is the thunk-entry return address and must be nonzero; a zero
            // here means the captured context was corrupted while suspended
            // and resuming would fault at pc=0 far from the cause.
            if(callback_context.lr == 0) {
                fprintf(stderr, "[work] '%s' resume with lr=0 — suspended context corrupted, dropping item\n",
                    item->debug_name.c_str());
                return Result<bool>::success(true);
            }
            callback_context.pc = callback_context.lr;
        }
        if(!item->saved_stack.empty()) {
            // The shared callback stack belongs to whatever ran while this
            // invocation slept; restore the captured window before touching
            // the cpu state.
            auto restored = memory_->write(GuestPtr{item->saved_stack_base}, item->saved_stack);
            if(!restored) {
                return Result<bool>::failure(runtime_error(
                    ErrorCode::IoFailure,
                    "failed to restore callback stack: " + restored.error().message));
            }
            item->saved_stack.clear();
        }
    } else {
        if(item->prepare) item->prepare();
        callback_context.pc = item->function.value;
        callback_context.lr = memory_options_.magic_return_pc | 1u;
        std::uint32_t sp = (memory_options_.callback_stack_base.value +
            static_cast<std::uint32_t>(memory_options_.callback_stack_size)) & ~7u;

        GuestPtr payload_ptr{0};
        if(!item->stack_payload.empty()) {
            const std::uint32_t payload_size = static_cast<std::uint32_t>(item->stack_payload.size());
            const std::uint32_t aligned_size = (payload_size + 7u) & ~7u;
            sp -= aligned_size;
            payload_ptr = GuestPtr{sp};
            auto written = memory_->write(payload_ptr, item->stack_payload);
            if(!written) {
                return Result<bool>::failure(runtime_error(
                    ErrorCode::IoFailure,
                    "failed to write callback payload to guest stack: " + written.error().message));
            }
        }

        callback_context.sp = sp;
        for(std::size_t i = 0; i < item->arg_count && i < 4; ++i) {
            callback_context.r[i] = item->args[i] == GuestWorkItem::payload_arg_marker
                ? payload_ptr.value
                : item->args[i];
        }
    }

    if(trace_api_enabled()) {
        fprintf(stderr, "[work] %s exec\n", item->debug_name.c_str());
    }
    auto executed = execute_context(callback_context, max_instructions);
    if(!executed) {
        mark_failed(executed.error().message + " while running " + item->debug_name);
        return Result<bool>::failure(executed.error());
    }
    if(executed.value().status == RuntimeSliceStatus::Suspended ||
        executed.value().status == RuntimeSliceStatus::Blocked) {
        // Resumable nested execution: the captured cpu state travels with the
        // work item and a later pump continues exactly where this slice
        // stopped. Blocking waits additionally carry their descriptor so the
        // resumption only happens after the host-side satisfier completes.
        item->suspended_context = callback_context;
        if(executed.value().status == RuntimeSliceStatus::Blocked) {
            if(executed.value().wait) {
                item->blocked_wait = *executed.value().wait;
                item->blocked_result = executed.value().result_when_woken.value_or(0);
            }
        }
        if(std::getenv("NARVAL_TRACE_WAIT") != nullptr) {
            fprintf(stderr, "[wait] work '%s' suspended status=%d reason=%u sp=%x\n",
                item->debug_name.c_str(), static_cast<int>(executed.value().status),
                item->blocked_wait ? static_cast<unsigned>(item->blocked_wait->reason) : 999u,
                callback_context.sp);
        }
        // Preserve the live stack window: the callback stack is shared, and
        // anything running before resumption would otherwise overwrite the
        // frames this invocation still needs.
        const std::uint32_t stack_end = memory_options_.callback_stack_base.value +
            static_cast<std::uint32_t>(memory_options_.callback_stack_size);
        if(callback_context.sp >= memory_options_.callback_stack_base.value &&
           callback_context.sp < stack_end) {
            const std::uint32_t window = stack_end - callback_context.sp;
            auto bytes = memory_->read(GuestPtr{callback_context.sp}, window);
            if(bytes) {
                item->saved_stack = bytes.value();
                item->saved_stack_base = callback_context.sp;
            }
        }
        work_queue_->push(std::move(*item));
        return Result<bool>::success(true);
    }
    if(item->finish) item->finish(*memory_);
    if(item->result) {
        item->result->done = true;
        item->result->r0 = callback_context.r[0];
    }
    return Result<bool>::success(true);
}

Result<RuntimeSliceResult> RuntimeSession::run_context_slice(CpuContext& context, std::uint64_t max_instructions) {
    return execute_context(context, max_instructions);
}

std::uint32_t RuntimeSession::magic_return_pc() const {
    return memory_options_.magic_return_pc;
}

void RuntimeSession::set_guest_work_queue(GuestWorkQueue& queue) {
    work_queue_ = &queue;
}

void RuntimeSession::enqueue_guest_work(GuestWorkItem item) {
    if(work_queue_ != nullptr) {
        work_queue_->push(std::move(item));
    }
}

Result<void> RuntimeSession::wake_blocked(std::uint32_t result_override) {
    if(!blocked_) {
        return Result<void>::failure(runtime_error(ErrorCode::InvalidArgument, "runtime context is not blocked"));
    }
    if(context_.lr == 0) {
        return Result<void>::failure(runtime_error(ErrorCode::InvalidArgument,
            "blocked context has lr=0 — captured state corrupted, refusing to resume at pc=0"));
    }
    context_.r[0] = result_override;
    context_.pc = context_.lr;
    blocked_ = false;
    blocked_wait_ = std::nullopt;
    return Result<void>::success();
}

const std::optional<WaitDescriptor>& RuntimeSession::blocked_wait() const {
    return blocked_wait_;
}

const CpuContext& RuntimeSession::main_context() const {
    return context_;
}

const LoadedFapImage& RuntimeSession::image() const {
    return image_;
}

GuestHeap& RuntimeSession::heap() {
    return heap_;
}

bool RuntimeSession::finished() const {
    return finished_;
}

bool RuntimeSession::blocked() const {
    return blocked_;
}

CpuContext RuntimeSession::make_initial_context() const {
    CpuContext context;
    context.pc = image_.entry_point.value;
    context.lr = memory_options_.magic_return_pc | 1u;
    context.sp = (stack_base_.value + static_cast<std::uint32_t>(stack_size_)) & ~7u;
    if(entry_args_.value == 0 && empty_args_storage_ != 0) {
        context.r[0] = empty_args_storage_;
    } else {
        context.r[0] = entry_args_.value;
    }
    return context;
}

void RuntimeSession::mark_failed(std::string diagnostic) {
    failed_ = true;
    failure_diagnostic_ = std::move(diagnostic);
}

} // namespace narval
