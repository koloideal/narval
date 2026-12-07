#include <narval/api/api_catalog.h>

#include <narval/domain/symbol_hash.h>

namespace narval {

ApiCatalog::ApiCatalog(ApiProfile profile) : profile_(std::move(profile)) {}

Result<void> ApiCatalog::register_symbol(ApiSymbolDescription symbol) {
    if(symbol.name.empty()) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "API symbol name is empty"));
    }

    if(symbol.hash == 0) {
        symbol.hash = elf_symbol_hash(symbol.name);
    }

    if(const auto existing = by_hash_.find(symbol.hash); existing != by_hash_.end()) {
        if(existing->second.name != symbol.name) {
            return Result<void>::failure(Error::make(
                ErrorCode::AlreadyExists,
                "API hash collision between '" + existing->second.name + "' and '" + symbol.name + "'"));
        }
        return Result<void>::failure(Error::make(
            ErrorCode::AlreadyExists,
            "API symbol is already registered: " + symbol.name));
    }

    by_hash_.emplace(symbol.hash, std::move(symbol));
    return Result<void>::success();
}

const ApiSymbolDescription* ApiCatalog::find_by_hash(std::uint32_t hash) const {
    const auto it = by_hash_.find(hash);
    return it == by_hash_.end() ? nullptr : &it->second;
}

const ApiSymbolDescription* ApiCatalog::find_by_name(std::string_view name) const {
    for(const auto& [hash, symbol] : by_hash_) {
        (void)hash;
        if(symbol.name == name) return &symbol;
    }
    return nullptr;
}

CompatibilityReport ApiCatalog::assess(const std::vector<ImportSymbol>& imports) const {
    CompatibilityReport report;
    report.imports.reserve(imports.size());

    for(const auto& import : imports) {
        ApiImportResolution resolution;
        resolution.name = import.name;
        resolution.hash = import.hash;

        if(const auto* symbol = find_by_hash(import.hash)) {
            resolution.state = symbol->availability == ApiSymbolAvailability::Implemented
                ? ApiResolutionState::Implemented
                : ApiResolutionState::Stubbed;
        } else {
            resolution.state = ApiResolutionState::Missing;
        }
        report.imports.push_back(std::move(resolution));
    }

    const bool all_resolved = report.missing_count() == 0;
    const bool any_resolved = report.implemented_count() + report.stubbed_count() > 0;

    if(all_resolved && report.stubbed_count() == 0) {
        report.level = CompatibilityLevel::Loadable;
    } else if(any_resolved || report.imports.empty()) {
        report.level = CompatibilityLevel::PartiallyCompatible;
    } else {
        report.level = CompatibilityLevel::Incompatible;
    }

    return report;
}

std::size_t ApiCatalog::size() const {
    return by_hash_.size();
}

} // namespace narval
