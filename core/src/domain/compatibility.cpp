#include <narval/domain/compatibility.h>

namespace narval {

std::size_t CompatibilityReport::implemented_count() const {
    std::size_t count = 0;
    for(const auto& import : imports) {
        if(import.state == ApiResolutionState::Implemented) ++count;
    }
    return count;
}

std::size_t CompatibilityReport::stubbed_count() const {
    std::size_t count = 0;
    for(const auto& import : imports) {
        if(import.state == ApiResolutionState::Stubbed) ++count;
    }
    return count;
}

std::size_t CompatibilityReport::missing_count() const {
    std::size_t count = 0;
    for(const auto& import : imports) {
        if(import.state == ApiResolutionState::Missing) ++count;
    }
    return count;
}

const char* to_string(CompatibilityLevel level) {
    switch(level) {
    case CompatibilityLevel::Compatible:
        return "compatible";
    case CompatibilityLevel::Loadable:
        return "loadable";
    case CompatibilityLevel::PartiallyCompatible:
        return "partially-compatible";
    case CompatibilityLevel::Incompatible:
        return "incompatible";
    }
    return "unknown";
}

const char* to_string(ApiResolutionState state) {
    switch(state) {
    case ApiResolutionState::Implemented:
        return "implemented";
    case ApiResolutionState::Stubbed:
        return "stubbed";
    case ApiResolutionState::Missing:
        return "missing";
    }
    return "unknown";
}

} // namespace narval
