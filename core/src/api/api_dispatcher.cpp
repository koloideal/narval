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
        return Result<void>::failure(Error::make(ErrorCode::AlreadyExists, "API handler is already registered: " + name));
    }
    return Result<void>::success();
}

void ApiDispatcher::adopt_external_placements(const ApiImportLayoutPlan& plan) {
    for(const auto& placement : plan.placements) {
        if(placement.kind != ApiSymbolKind::Function) continue;
        if(placement.state != ApiResolutionState::Implemented &&
           placement.state != ApiResolutionState::Missing) {
            continue;
        }
        SyntheticThunk entry;
        entry.placement = placement;
        entry.handler = ApiHandler{}; // resolved by name at dispatch time
        synthetic_thunks_.push_back(std::move(entry));
    }
}

GuestPtr ApiDispatcher::register_synthetic_thunk(std::string name, ApiHandler handler) {
    SyntheticThunk entry;
    entry.placement.name = std::move(name);
    entry.placement.kind = ApiSymbolKind::Function;
    entry.placement.state = ApiResolutionState::Implemented;
    entry.placement.resolved_address = GuestPtr{next_synthetic_thunk_ | 1u};
    entry.placement.thunk_offset = next_synthetic_thunk_;
    next_synthetic_thunk_ += 8;
    entry.handler = std::move(handler);
    synthetic_thunks_.push_back(std::move(entry));
    return synthetic_thunks_.back().placement.resolved_address;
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

const std::string* ApiDispatcher::peek_placement_name(
    const ApiImportLayoutPlan& imports,
    GuestPtr thunk_pc) const {
    const std::uint32_t key = thunk_pc.value & ~1u;
    auto cached = lookup_cache_.find(key);
    if(cached != lookup_cache_.end()) return &cached->second.placement.name;
    const ApiImportPlacement* placement = nullptr;
    for(const auto& candidate : imports.placements) {
        if(candidate.kind == ApiSymbolKind::Function &&
           (candidate.resolved_address.value & ~1u) == key) {
            placement = &candidate;
            break;
        }
    }
    const ApiHandler* synthetic_handler = nullptr;
    if(placement == nullptr) {
        for(const auto& entry : synthetic_thunks_) {
            if((entry.placement.resolved_address.value & ~1u) == key) {
                placement = &entry.placement;
                synthetic_handler = &entry.handler;
                break;
            }
        }
    }
    if(placement == nullptr) return nullptr;
    LookupEntry entry;
    entry.placement = *placement;
    entry.synthetic_handler = synthetic_handler;
    return &lookup_cache_.emplace(key, std::move(entry)).first->second.placement.name;
}

Result<ApiDispatchOutcome> ApiDispatcher::dispatch(
    const ApiImportLayoutPlan& imports,
    GuestPtr thunk_pc,
    CpuContext& cpu,
    GuestMemory& memory) const {
    const std::uint32_t key = thunk_pc.value & ~1u;
    auto cached = lookup_cache_.find(key);
    if(cached == lookup_cache_.end()) {
        const ApiImportPlacement* placement = nullptr;
        for(const auto& candidate : imports.placements) {
            if(candidate.kind == ApiSymbolKind::Function &&
               (candidate.resolved_address.value & ~1u) == key) {
                placement = &candidate;
                break;
            }
        }
        const ApiHandler* synthetic_handler = nullptr;
        if(placement == nullptr) {
            for(const auto& entry : synthetic_thunks_) {
                if((entry.placement.resolved_address.value & ~1u) == key) {
                    placement = &entry.placement;
                    synthetic_handler = &entry.handler;
                    break;
                }
            }
        }
        if(placement == nullptr) {
            return Result<ApiDispatchOutcome>::failure(Error::make(
                ErrorCode::NotFound,
                "API thunk hit is not associated with an import"));
        }
        LookupEntry entry;
        entry.placement = *placement;
        entry.synthetic_handler = synthetic_handler;
        cached = lookup_cache_.emplace(key, std::move(entry)).first;
    }
    const ApiImportPlacement* placement = &cached->second.placement;
    const ApiHandler* synthetic_handler = cached->second.synthetic_handler;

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
    if(synthetic_handler != nullptr && *synthetic_handler) {
        result = (*synthetic_handler)(invocation);
    } else if(handler != handlers_.end()) {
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
        &cached->second.placement.name,
    });
}

} // namespace narval
