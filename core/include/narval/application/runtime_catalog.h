#pragma once

#include <narval/api/api_catalog.h>
#include <narval/domain/error.h>

namespace narval {

// Builds an ApiCatalog describing what the runtime actually implements:
// the symbols are harvested from the real service handler registrations
// (libc/furi/gui) plus the hardware backing variables, so the catalog can
// never drift away from the implementation. Symbols the runtime answers
// with the generic fallback stub are NOT included.
Result<ApiCatalog> build_runtime_catalog();

} // namespace narval
