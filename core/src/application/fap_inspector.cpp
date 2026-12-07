#include <narval/application/fap_inspector.h>

namespace narval {

FapInspector::FapInspector(ApiCatalog catalog) : catalog_(std::move(catalog)) {}

Result<FapInspectionReport> FapInspector::inspect(std::span<const std::byte> bytes) const {
    auto package_result = FapPackage::parse(bytes);
    if(!package_result) {
        return Result<FapInspectionReport>::failure(package_result.error());
    }

    FapPackage package = std::move(package_result.value());
    CompatibilityReport compatibility = catalog_.assess(package.elf.imports());

    return Result<FapInspectionReport>::success(
        FapInspectionReport{std::move(package), std::move(compatibility)});
}

} // namespace narval
