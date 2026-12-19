#include <narval/api/api_import_layout.h>

#include <algorithm>
#include <array>

namespace narval {
namespace {

constexpr std::size_t thunk_entry_size = 8;
constexpr std::uint8_t stt_object = 1;
constexpr std::uint8_t stt_func = 2;

std::uint64_t align_up(std::uint64_t value, std::uint64_t alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

Error api_layout_error(ErrorCode code, std::string message) {
    return Error::make(code, "API import layout: " + std::move(message));
}

ApiSymbolKind infer_kind(const ImportSymbol& import) {
    if(import.elf_type == stt_object) return ApiSymbolKind::Variable;
    if(import.elf_type == stt_func) return ApiSymbolKind::Function;
    return ApiSymbolKind::Function;
}

} // namespace

Result<ApiImportLayoutPlan> ApiImportPlanner::plan(
    const std::vector<ImportSymbol>& imports,
    const ApiCatalog& catalog,
    ApiResolutionMode mode,
    GuestPtr thunk_base,
    GuestPtr variable_base,
    const std::vector<std::pair<std::uint32_t, std::uint32_t>>* extra_symbols) {
    ApiImportLayoutPlan plan;
    plan.thunk_base = thunk_base;
    plan.variable_base = variable_base;

    std::uint64_t thunk_cursor = thunk_base.value;
    std::uint64_t variable_cursor = variable_base.value;

    for(const auto& import : imports) {
        ApiImportPlacement placement;
        placement.name = import.name;
        placement.hash = import.hash;

        const ApiSymbolDescription* symbol = catalog.find_by_hash(import.hash);
        // Composite-resolver symbols fill exactly the gap firmware consults
        // the resolver interface for: the catalog misses, and the plugin
        // tables answer in chain order — first hit wins.
        bool direct_hit = false;
        std::uint32_t direct_address = 0;
        if(symbol == nullptr && extra_symbols != nullptr) {
            for(const auto& entry : *extra_symbols) {
                if(entry.first == import.hash) {
                    direct_hit = true;
                    direct_address = entry.second;
                    break;
                }
            }
        }
        if(direct_hit) {
            placement.kind = ApiSymbolKind::Function;
            placement.state = ApiResolutionState::Implemented;
            placement.direct_guest_code = true;
            placement.resolved_address = GuestPtr{direct_address | 1u};
            plan.placements.push_back(std::move(placement));
            continue;
        }
        if(symbol == nullptr) {
            placement.state = ApiResolutionState::Missing;
            placement.kind = infer_kind(import);
            plan.missing_imports.push_back(import.name);
            if(mode != ApiResolutionMode::Lenient) {
                return Result<ApiImportLayoutPlan>::failure(api_layout_error(
                    ErrorCode::NotFound,
                    "missing API import '" + import.name + "' in " + to_string(mode) + " mode"));
            }
        } else {
            placement.kind = symbol->kind;
            placement.state = symbol->availability == ApiSymbolAvailability::Implemented
                ? ApiResolutionState::Implemented
                : ApiResolutionState::Stubbed;
        }

        if(placement.kind == ApiSymbolKind::Function) {
            thunk_cursor = align_up(thunk_cursor, 4);
            if(thunk_cursor + thunk_entry_size > 0x100000000ull) {
                return Result<ApiImportLayoutPlan>::failure(api_layout_error(
                    ErrorCode::OutOfBounds,
                    "API thunk area crosses guest address space end"));
            }
            placement.thunk_offset = static_cast<std::uint32_t>(thunk_cursor - thunk_base.value);
            placement.resolved_address = GuestPtr{static_cast<std::uint32_t>(thunk_cursor) | 1u};
            thunk_cursor += thunk_entry_size;
        } else {
            std::size_t backing_size = 4;
            std::size_t alignment = 4;
            if(symbol != nullptr) {
                backing_size = symbol->backing_size == 0 ? 4 : symbol->backing_size;
                alignment = symbol->backing_alignment == 0 ? 4 : symbol->backing_alignment;
            }
            if((alignment & (alignment - 1u)) != 0) {
                return Result<ApiImportLayoutPlan>::failure(api_layout_error(
                    ErrorCode::InvalidArgument,
                    "variable backing alignment is not a power of two for '" + import.name + "'"));
            }
            variable_cursor = align_up(variable_cursor, alignment);
            if(variable_cursor + backing_size > 0x100000000ull) {
                return Result<ApiImportLayoutPlan>::failure(api_layout_error(
                    ErrorCode::OutOfBounds,
                    "API variable area crosses guest address space end"));
            }
            placement.backing_offset = static_cast<std::uint32_t>(variable_cursor - variable_base.value);
            placement.backing_size = backing_size;
            placement.resolved_address = GuestPtr{static_cast<std::uint32_t>(variable_cursor)};
            variable_cursor += backing_size;
        }

        plan.placements.push_back(std::move(placement));
    }

    // Always map at least the synthetic-thunk window as well: services may hand
    // out guest-callable function pointers (device vtables) that land above the
    // per-import placements and must still hit the API boundary hook.
    plan.thunk_span_size = std::max<std::size_t>(
        static_cast<std::size_t>(thunk_cursor - thunk_base.value),
        0x20000);
    plan.variable_span_size = static_cast<std::size_t>(variable_cursor - variable_base.value);
    return Result<ApiImportLayoutPlan>::success(std::move(plan));
}

Result<void> ApiImportMapper::materialize(
    const ApiImportLayoutPlan& plan,
    GuestMemory& memory) {
    if(plan.thunk_span_size != 0) {
        const auto rw_x = MemoryPermission::Read | MemoryPermission::Write | MemoryPermission::Execute;
        auto map_result = memory.map(plan.thunk_base, plan.thunk_span_size, rw_x, "api:function-thunks");
        if(!map_result) return map_result;

        for(const auto& placement : plan.placements) {
            if(placement.kind != ApiSymbolKind::Function) continue;
            // Direct guest-code resolutions point inside another plugin's
            // .text — no interception thunk exists for them, and stamping
            // udf at thunk_base+0 would corrupt the first real thunk.
            if(placement.direct_guest_code) continue;
            const GuestPtr address = plan.thunk_base + placement.thunk_offset;
            const std::array<std::byte, 8> thunk{
                std::byte{0x00}, std::byte{0xde}, // udf #0: execution must be intercepted before this
                std::byte{0x01}, std::byte{0xde}, // udf #1
                std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0},
            };
            auto write_result = memory.write(address, thunk);
            if(!write_result) return write_result;
        }

        const auto rx = MemoryPermission::Read | MemoryPermission::Execute;
        auto protect_result = memory.protect(plan.thunk_base, plan.thunk_span_size, rx);
        if(!protect_result) return protect_result;
    }

    if(plan.variable_span_size != 0) {
        const auto rw = MemoryPermission::Read | MemoryPermission::Write;
        auto map_result = memory.map(plan.variable_base, plan.variable_span_size, rw, "api:variable-backing");
        if(!map_result) return map_result;
    }

    return Result<void>::success();
}

const char* to_string(ApiResolutionMode mode) {
    switch(mode) {
    case ApiResolutionMode::Strict:
        return "strict";
    case ApiResolutionMode::Compatibility:
        return "compatibility";
    case ApiResolutionMode::Lenient:
        return "lenient";
    }
    return "unknown";
}

} // namespace narval
