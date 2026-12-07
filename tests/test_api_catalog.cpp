#include <gtest/gtest.h>

#include <vector>

#include <narval/api/api_catalog.h>
#include <narval/domain/symbol_hash.h>

namespace {

using narval::ApiCatalog;
using narval::ApiProfile;
using narval::ApiResolutionState;
using narval::ApiSymbolAvailability;
using narval::ApiSymbolDescription;
using narval::ApiSymbolKind;
using narval::ImportSymbol;

TEST(SymbolHashTest, MatchesKnownFirmwareHashValues) {
    EXPECT_EQ(narval::elf_symbol_hash("malloc"), 0x0d39ad3du);
    EXPECT_EQ(narval::elf_symbol_hash("free"), 0x7c96f087u);
    EXPECT_EQ(narval::elf_symbol_hash("canvas_draw_str"), 0xeb357866u);
    EXPECT_EQ(narval::elf_symbol_hash("furi_message_queue_get"), 0xe5008d82u);
    EXPECT_EQ(narval::elf_symbol_hash("gpio_button_right"), 0xb93ab30cu);
}

TEST(ApiCatalogTest, AssessesImplementedStubbedAndMissingImports) {
    ApiCatalog catalog{ApiProfile{"test", 87, 1}};
    ASSERT_TRUE(catalog.register_symbol(ApiSymbolDescription{
        "malloc", 0, ApiSymbolKind::Function, ApiSymbolAvailability::Implemented}));
    ASSERT_TRUE(catalog.register_symbol(ApiSymbolDescription{
        "free", 0, ApiSymbolKind::Function, ApiSymbolAvailability::Stubbed}));

    const std::vector<ImportSymbol> imports{
        ImportSymbol{"malloc", narval::elf_symbol_hash("malloc")},
        ImportSymbol{"free", narval::elf_symbol_hash("free")},
        ImportSymbol{"canvas_draw_str", narval::elf_symbol_hash("canvas_draw_str")},
    };

    const auto report = catalog.assess(imports);
    EXPECT_EQ(report.implemented_count(), 1u);
    EXPECT_EQ(report.stubbed_count(), 1u);
    EXPECT_EQ(report.missing_count(), 1u);
    EXPECT_EQ(report.level, narval::CompatibilityLevel::PartiallyCompatible);

    ASSERT_EQ(report.imports.size(), 3u);
    EXPECT_EQ(report.imports[0].state, ApiResolutionState::Implemented);
    EXPECT_EQ(report.imports[1].state, ApiResolutionState::Stubbed);
    EXPECT_EQ(report.imports[2].state, ApiResolutionState::Missing);
}

TEST(ApiCatalogTest, RejectsHashCollisionBetweenDifferentNames) {
    ApiCatalog catalog{ApiProfile{"test", 87, 1}};
    ASSERT_TRUE(catalog.register_symbol(ApiSymbolDescription{
        "malloc", 123, ApiSymbolKind::Function, ApiSymbolAvailability::Implemented}));
    const auto result = catalog.register_symbol(ApiSymbolDescription{
        "free", 123, ApiSymbolKind::Function, ApiSymbolAvailability::Implemented});
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, narval::ErrorCode::AlreadyExists);
}

} // namespace
