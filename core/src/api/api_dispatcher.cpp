#include <narval/api/api_dispatcher.h>

#include <cstdio>
#include <cstdlib>

namespace narval {

Result<void> ApiDispatcher::register_handler(std::string name, ApiHandler handler) {
    if(name.empty()) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "API handler name is empty"));
    }
    if(!handler) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "API handler is empty: " + name));
    }
    const auto [_, inserted] = handlers_.emplace(std::move(name), std::move(handler));
    if(!inserted) {
        return Result<void>::failure(Error::make(ErrorCode::AlreadyExists, "API handler is already registered"));
    }
    return Result<void>::success();
}

std::vector<std::string> ApiDispatcher::handler_names() const {
    std::vector<std::string> names;
    names.reserve(handlers_.size());
    for(const auto& [name, _] : handlers_) names.push_back(name);
    return names;
}

const ApiHandler* ApiDispatcher::handler_for(const std::string& name) const {
    const auto it = handlers_.find(name);
    return it == handlers_.end() ? nullptr : &it->second;
}

void ApiDispatcher::set_fallback_handler(ApiHandler handler) {
    fallback_ = std::move(handler);
}

void ApiDispatcher::set_trace_sink(ApiTraceSink sink) {
    trace_sink_ = std::move(sink);
}

Result<ApiDispatchOutcome> ApiDispatcher::dispatch(
    const ApiImportLayoutPlan& imports,
    GuestPtr thunk_pc,
    CpuContext& cpu,
    GuestMemory& memory) const {
    const ApiImportPlacement* placement = nullptr;
    for(const auto& candidate : imports.placements) {
        if(candidate.kind == ApiSymbolKind::Function &&
           (candidate.resolved_address.value & ~1u) == thunk_pc.value) {
            placement = &candidate;
            break;
        }
    }
    if(placement == nullptr) {
        return Result<ApiDispatchOutcome>::failure(Error::make(
            ErrorCode::NotFound,
            "API thunk hit is not associated with an import"));
    }

    if(trace_sink_) {
        trace_sink_(ApiTraceEvent{
            placement->name,
            thunk_pc,
            {cpu.r[0], cpu.r[1], cpu.r[2], cpu.r[3]},
        });
    }

    ApiInvocation invocation{*placement, cpu, memory};
    const auto handler = handlers_.find(placement->name);
    Result<void> result = Result<void>::failure(Error::make(ErrorCode::Unimplemented, "API handler result was not set"));
    if(handler != handlers_.end()) {
        result = handler->second(invocation);
    } else if(fallback_) {
        // Compatibility measurement: which unimplemented imports a run
        // actually reaches, as opposed to merely importing.
        static const bool trace_stubs = std::getenv("NARVAL_TRACE_STUBS") != nullptr;
        if(trace_stubs) std::fprintf(stderr, "[stub] %s\n", placement->name.c_str());
        result = fallback_(invocation);
    } else {
        result = Result<void>::failure(Error::make(
            ErrorCode::Unimplemented,
            "no API handler registered for import: " + placement->name));
    }
    if(!result) return Result<ApiDispatchOutcome>::failure(result.error());

    if(!invocation.block_requested()) {
        invocation.complete_return();
    }
    return Result<ApiDispatchOutcome>::success(ApiDispatchOutcome{
        invocation.block_requested(),
        invocation.wait(),
        invocation.result_when_woken(),
    });
}

} // namespace narval
