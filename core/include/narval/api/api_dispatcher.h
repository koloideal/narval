#pragma once

#include <vector>
#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <narval/api/api_import_layout.h>
#include <narval/api/api_invocation.h>
#include <narval/cpu/cpu_context.h>
#include <narval/domain/error.h>
#include <narval/memory/guest_memory.h>
#include <string>
#include <optional>
#include <unordered_map>

namespace narval {

struct ApiTraceEvent {
    std::string name;
    GuestPtr thunk_pc;
    std::array<std::uint32_t, 4> register_args{};
};

using ApiHandler = std::function<Result<void>(ApiInvocation&)>;

struct ApiDispatchOutcome {
    bool block_requested = false;
    std::optional<WaitDescriptor> wait;
    std::uint32_t result_when_woken = 0;
    // Points into the dispatcher's lookup cache — stable for the session
    // lifetime, null when the thunk resolved to nothing. Exists so callers
    // recording trails never rescan the placement list per dispatch.
    const std::string* placement_name = nullptr;
};

using ApiTraceSink = std::function<void(const ApiTraceEvent&)>;

class ApiDispatcher {
public:
    Result<void> register_handler(std::string name, ApiHandler handler);
    // Hands out a guest-callable function pointer inside the mapped thunk
    // window that routes into `handler` through the normal dispatch path —
    // for firmware vtables (SubGhzDeviceInterconnect and friends) where the
    // guest blx'es raw pointers rather than imported symbols.
    GuestPtr register_synthetic_thunk(std::string name, ApiHandler handler);

    // Plugin images bring their own thunk windows whose addresses are fixed by
    // the loader's import plan, so they cannot use register_synthetic_thunk's
    // fresh allocations. Adoption records the placements as-is; an empty
    // handler makes dispatch fall through to the ordinary by-name lookup.
    void adopt_external_placements(const ApiImportLayoutPlan& plan);
    void set_fallback_handler(ApiHandler handler);
    std::vector<std::string> handler_names() const;
    const ApiHandler* handler_for(const std::string& name) const;
    void set_trace_sink(ApiTraceSink sink);

    // Cache-sharing lookup without invocation: the in-hook fast path decides
    // eligibility on the symbol name before committing to a dispatch. Null
    // when the address is not a known thunk — same scan-then-cache semantics
    // as dispatch itself, so a peek warms the entry the dispatch then reuses.
    const std::string* peek_placement_name(
        const ApiImportLayoutPlan& imports,
        GuestPtr thunk_pc) const;

    Result<ApiDispatchOutcome> dispatch(
        const ApiImportLayoutPlan& imports,
        GuestPtr thunk_pc,
        CpuContext& cpu,
        GuestMemory& memory) const;

private:
    std::unordered_map<std::string, ApiHandler> handlers_;
    ApiHandler fallback_;
    ApiTraceSink trace_sink_;
    struct SyntheticThunk {
        ApiImportPlacement placement;
        ApiHandler handler;
    };
    // Stable storage: dispatch() hands out pointers into this deque.
    std::deque<SyntheticThunk> synthetic_thunks_;

    // Per-address dispatch cache. The scans it replaces were the dominant
    // cost of api-heavy workloads: every dispatch linearly scanned the
    // image's placement list (hundreds of entries) — twice when counting
    // the caller's own trail scan. Thunk addresses are unique across all
    // windows by construction and never change post-load, so a first-hit
    // insertion never invalidates; unordered_map node storage keeps the
    // entry references stable across rehashing.
    struct LookupEntry {
        ApiImportPlacement placement;
        const ApiHandler* synthetic_handler = nullptr;
    };
    mutable std::unordered_map<std::uint32_t, LookupEntry> lookup_cache_;
    std::uint32_t next_synthetic_thunk_ = 0x60010000;
};

} // namespace narval
