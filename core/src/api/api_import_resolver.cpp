#include <narval/api/api_import_resolver.h>

#include <narval/domain/symbol_hash.h>

namespace narval {

ApiImportSymbolResolver::ApiImportSymbolResolver(const ApiImportLayoutPlan& plan) : plan_(plan) {}

Result<GuestPtr> ApiImportSymbolResolver::resolve_external(const ElfSymbol& symbol) const {
    const std::uint32_t hash = elf_symbol_hash(symbol.name);
    for(const auto& placement : plan_.placements) {
        if(placement.hash == hash && placement.name == symbol.name) {
            return Result<GuestPtr>::success(placement.resolved_address);
        }
    }
    return Result<GuestPtr>::failure(Error::make(
        ErrorCode::NotFound,
        "API import is not materialized: " + symbol.name));
}

} // namespace narval
