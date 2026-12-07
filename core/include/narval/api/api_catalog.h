#pragma once

#include <cstdint>
#include <narval/domain/compatibility.h>
#include <narval/domain/error.h>
#include <narval/loader/elf_types.h>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace narval {

enum class ApiSymbolKind {
    Function,
    Variable,
};

enum class ApiSymbolAvailability {
    Implemented,
    Stubbed,
};

struct ApiProfile {
    std::string name;
    std::uint16_t major = 0;
    std::uint16_t minor = 0;
};

struct ApiSymbolDescription {
    std::string name;
    std::uint32_t hash = 0;
    ApiSymbolKind kind = ApiSymbolKind::Function;
    ApiSymbolAvailability availability = ApiSymbolAvailability::Implemented;
    std::size_t backing_size = 0;
    std::size_t backing_alignment = 4;
};

class ApiCatalog {
public:
    explicit ApiCatalog(ApiProfile profile);

    const ApiProfile& profile() const {
        return profile_;
    }

    Result<void> register_symbol(ApiSymbolDescription symbol);
    const ApiSymbolDescription* find_by_hash(std::uint32_t hash) const;
    const ApiSymbolDescription* find_by_name(std::string_view name) const;
    CompatibilityReport assess(const std::vector<ImportSymbol>& imports) const;
    std::size_t size() const;

private:
    ApiProfile profile_;
    std::unordered_map<std::uint32_t, ApiSymbolDescription> by_hash_;
};

} // namespace narval
