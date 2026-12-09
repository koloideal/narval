#pragma once

#include <vector>
#include <array>
#include <cstdint>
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
};

using ApiTraceSink = std::function<void(const ApiTraceEvent&)>;

class ApiDispatcher {
public:
    Result<void> register_handler(std::string name, ApiHandler handler);
    void set_fallback_handler(ApiHandler handler);
    std::vector<std::string> handler_names() const;
    const ApiHandler* handler_for(const std::string& name) const;
    void set_trace_sink(ApiTraceSink sink);

    Result<ApiDispatchOutcome> dispatch(
        const ApiImportLayoutPlan& imports,
        GuestPtr thunk_pc,
        CpuContext& cpu,
        GuestMemory& memory) const;

private:
    std::unordered_map<std::string, ApiHandler> handlers_;
    ApiHandler fallback_;
    ApiTraceSink trace_sink_;
};

} // namespace narval
