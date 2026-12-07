#pragma once

#include <narval/api/api_catalog.h>
#include <narval/domain/compatibility.h>
#include <narval/domain/error.h>
#include <narval/loader/fap_package.h>
#include <span>

namespace narval {

struct FapInspectionReport {
    FapPackage package;
    CompatibilityReport compatibility;
};

class FapInspector {
public:
    explicit FapInspector(ApiCatalog catalog);

    Result<FapInspectionReport> inspect(std::span<const std::byte> bytes) const;

private:
    ApiCatalog catalog_;
};

} // namespace narval
