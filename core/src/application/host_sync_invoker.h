#pragma once

// Internal header — NOT part of the installed include tree. HostSyncInvoker
// lives here (rather than anonymous in runtime_host.cpp) so the regression
// tests can exercise the nested-invocation stack-slot bookkeeping directly.
// Production wiring is unchanged: RuntimeHost instantiates this exact class.

#include <array>
#include <cstdint>
#include <optional>

#include <narval/runtime/guest_invoker.h>
#include <narval/runtime/runtime_session.h>

namespace narval {

struct HostSyncInvoker : GuestInvoker {
    RuntimeSession* session = nullptr;

    Result<std::uint32_t> invoke_sync(
        std::uint32_t function,
        std::array<std::uint32_t, 4> args,
        std::uint8_t arg_count) override {
        if(session == nullptr) {
            return Result<std::uint32_t>::failure(Error::make(
                ErrorCode::InvalidArgument, "sync invoke without a session"));
        }
        if(depth >= 4) {
            return Result<std::uint32_t>::failure(Error::make(
                ErrorCode::Unsupported, "sync guest invocation recursion limit"));
        }
        if(stacks[depth] == 0) {
            auto allocation = session->heap().allocate(2048, 8);
            if(!allocation) return Result<std::uint32_t>::failure(allocation.error());
            stacks[depth] = allocation.value().value;
        }
        CpuContext context;
        context.pc = function;
        context.lr = session->magic_return_pc() | 1u;
        context.sp = (stacks[depth] + 2048u) & ~7u;
        for(std::uint8_t i = 0; i < arg_count && i < 4; ++i) context.r[i] = args[i];

        ++depth;
        // Nested contexts are resumable for pure budget exhaustion: the slice
        // loop continues the captured cpu state exactly like the scheduler
        // time-slices the main context. A hard total cap still protects
        // against guest infinite loops. A blocking wait inside the nested
        // invocation cannot suspend the outer caller — the host stack frame
        // of invoke_sync itself is in the way — so the captured guest context
        // is converted into a resumable work item and the invocation reports
        // success early. The detached continuation completes the callback when
        // the wait satisfies; void scene enter/exit handlers (the dominant
        // blocking case — modal file browser flows) are unaffected by the
        // early return because nothing consumes their completion.
        constexpr std::uint64_t slice_budget = 200000;
        constexpr std::uint64_t total_budget_cap = 2000000;
        std::uint64_t total_executed = 0;
        RuntimeSliceStatus status = RuntimeSliceStatus::Suspended;
        std::optional<WaitDescriptor> blocked_wait;
        std::uint32_t blocked_result = 0;
        while(status == RuntimeSliceStatus::Suspended && total_executed < total_budget_cap) {
            auto result = session->run_context_slice(context, slice_budget);
            if(!result) {
                --depth;
                return Result<std::uint32_t>::failure(result.error());
            }
            total_executed += result.value().instructions_executed;
            status = result.value().status;
            if(status == RuntimeSliceStatus::Blocked && result.value().wait) {
                blocked_wait = *result.value().wait;
                blocked_result = result.value().result_when_woken.value_or(0);
            }
        }
        if(status == RuntimeSliceStatus::Blocked && blocked_wait) {
            // The private stack frame this context is suspended inside must
            // outlive the slot: hand the slot a fresh buffer so later nested
            // invocations cannot clobber the frames the continuation needs.
            // depth was already incremented above, so the consumed slot is
            // depth - 1 — writing the replacement into stacks[depth] would
            // leave the suspended frames exposed as the active slot at this
            // depth and the next same-depth invocation would reuse them
            // (observed as pc=0/lr=0 crashes after modal file-browser picks).
            auto replacement = session->heap().allocate(2048, 8);
            if(replacement) {
                stacks[depth - 1] = replacement.value().value;
            }
            GuestWorkItem item;
            item.suspended_context = context;
            item.blocked_wait = *blocked_wait;
            item.blocked_result = blocked_result;
            item.debug_name = "nested-blocking-callback";
            session->enqueue_guest_work(std::move(item));
            --depth;
            return Result<std::uint32_t>::success(0);
        }
        --depth;
        if(status != RuntimeSliceStatus::Finished) {
            return Result<std::uint32_t>::failure(Error::make(
                ErrorCode::Unsupported,
                "sync guest callback did not finish within its budget"));
        }
        return Result<std::uint32_t>::success(context.r[0]);
    }

    std::array<std::uint32_t, 4> stacks{};
    std::uint32_t depth = 0;
};

} // namespace narval
