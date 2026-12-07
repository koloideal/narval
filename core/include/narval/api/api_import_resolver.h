#pragma once

#include <narval/api/api_import_layout.h>
#include <narval/loader/relocation_applier.h>

namespace narval {

class ApiImportSymbolResolver final : public ExternalSymbolResolver {
public:
    explicit ApiImportSymbolResolver(const ApiImportLayoutPlan& plan);
    Result<GuestPtr> resolve_external(const ElfSymbol& symbol) const override;

private:
    const ApiImportLayoutPlan& plan_;
};

} // namespace narval
