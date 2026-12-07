#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace narval {

enum class CompatibilityLevel {
    Compatible,
    Loadable,
    PartiallyCompatible,
    Incompatible,
};

enum class ApiResolutionState {
    Implemented,
    Stubbed,
    Missing,
};

struct ApiImportResolution {
    std::string name;
    std::uint32_t hash = 0;
    ApiResolutionState state = ApiResolutionState::Missing;
};

struct CompatibilityReport {
    CompatibilityLevel level = CompatibilityLevel::Incompatible;
    std::vector<ApiImportResolution> imports;

    std::size_t implemented_count() const;
    std::size_t stubbed_count() const;
    std::size_t missing_count() const;
};

const char* to_string(CompatibilityLevel level);
const char* to_string(ApiResolutionState state);

} // namespace narval
