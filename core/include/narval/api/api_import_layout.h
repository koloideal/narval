#pragma once

#include <cstddef>
#include <cstdint>
#include <narval/api/api_catalog.h>
#include <narval/domain/error.h>
#include <narval/domain/guest_ptr.h>
#include <narval/loader/elf_types.h>
#include <narval/memory/guest_memory.h>
#include <vector>

namespace narval {

enum class ApiResolutionMode {
    Strict,
    Compatibility,
    Lenient,
};

struct ApiImportPlacement {
    std::string name;
    std::uint32_t hash = 0;
    ApiSymbolKind kind = ApiSymbolKind::Function;
    ApiResolutionState state = ApiResolutionState::Missing;
    GuestPtr resolved_address;
    std::uint32_t thunk_offset = 0;
    std::uint32_t backing_offset = 0;
    std::size_t backing_size = 0;
};

struct ApiImportLayoutPlan {
    GuestPtr thunk_base;
    std::size_t thunk_span_size = 0;
    GuestPtr variable_base;
    std::size_t variable_span_size = 0;
    std::vector<ApiImportPlacement> placements;
    std::vector<std::string> missing_imports;
};

class ApiImportPlanner {
public:
    static Result<ApiImportLayoutPlan> plan(
        const std::vector<ImportSymbol>& imports,
        const ApiCatalog& catalog,
        ApiResolutionMode mode,
        GuestPtr thunk_base,
        GuestPtr variable_base);
};

class ApiImportMapper {
public:
    static Result<void> materialize(
        const ApiImportLayoutPlan& plan,
        GuestMemory& memory);
};

const char* to_string(ApiResolutionMode mode);

} // namespace narval
