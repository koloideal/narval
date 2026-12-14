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

// Registers every implemented variable symbol (firmware-extracted tables plus
// hardware backing structs) into the catalog. Shared by the running host and
// the static probe so the two can never drift apart again — the pre-extraction
// duplicate copies did, and the report went pessimistic while runtime backing
// stayed empty.
void register_runtime_variable_symbols(ApiCatalog& catalog);

} // namespace narval
