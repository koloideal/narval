#include <gtest/gtest.h>

#include <narval/api/api_import_layout.h>
#include <narval/domain/symbol_hash.h>
#include <narval/memory/segmented_guest_memory.h>

namespace {

using narval::ApiCatalog;
using narval::ApiImportMapper;
using narval::ApiImportPlanner;
using narval::ApiProfile;
using narval::ApiResolutionMode;
using narval::ApiResolutionState;
using narval::ApiSymbolAvailability;
using narval::ApiSymbolDescription;
using narval::ApiSymbolKind;
using narval::GuestPtr;
using narval::ImportSymbol;
using narval::MemoryPermission;
using narval::SegmentedGuestMemory;

std::vector<ImportSymbol> test_imports() {
    return {
        ImportSymbol{"malloc", narval::elf_symbol_hash("malloc"), 2},
        ImportSymbol{"gpio_button_right", narval::elf_symbol_hash("gpio_button_right"), 1},
        ImportSymbol{"missing_variable", narval::elf_symbol_hash("missing_variable"), 1},
    };
}

ApiCatalog test_catalog() {
    ApiCatalog catalog{ApiProfile{"test", 88, 30}};

    ApiSymbolDescription malloc;
    malloc.name = "malloc";
    malloc.kind = ApiSymbolKind::Function;
    malloc.availability = ApiSymbolAvailability::Implemented;
    EXPECT_TRUE(catalog.register_symbol(malloc));

    ApiSymbolDescription gpio;
    gpio.name = "gpio_button_right";
    gpio.kind = ApiSymbolKind::Variable;
    gpio.availability = ApiSymbolAvailability::Implemented;
    gpio.backing_size = 8;
    gpio.backing_alignment = 4;
    EXPECT_TRUE(catalog.register_symbol(gpio));

    return catalog;
}

TEST(ApiImportPlannerTest, PlansFunctionThunksAndVariableBacking) {
    auto catalog = test_catalog();
    auto plan = ApiImportPlanner::plan(
        test_imports(),
        catalog,
        ApiResolutionMode::Lenient,
        GuestPtr{0x40000000},
        GuestPtr{0x50000000});
    ASSERT_TRUE(plan) << plan.error().message;

    ASSERT_EQ(plan.value().placements.size(), 3u);
    const auto& malloc = plan.value().placements[0];
    EXPECT_EQ(malloc.kind, ApiSymbolKind::Function);
    EXPECT_EQ(malloc.state, ApiResolutionState::Implemented);
    EXPECT_EQ(malloc.resolved_address.value & 1u, 1u);
    EXPECT_EQ((malloc.resolved_address.value - 1u) % 4u, 0u);

    const auto& gpio = plan.value().placements[1];
    EXPECT_EQ(gpio.kind, ApiSymbolKind::Variable);
    EXPECT_EQ(gpio.state, ApiResolutionState::Implemented);
    EXPECT_EQ(gpio.resolved_address.value % 4u, 0u);
    EXPECT_EQ(gpio.backing_size, 8u);

    const auto& missing = plan.value().placements[2];
    EXPECT_EQ(missing.state, ApiResolutionState::Missing);
    EXPECT_EQ(missing.backing_size, 4u);
    ASSERT_EQ(plan.value().missing_imports.size(), 1u);
    EXPECT_EQ(plan.value().missing_imports[0], "missing_variable");

    EXPECT_GT(plan.value().thunk_span_size, 0u);
    EXPECT_GT(plan.value().variable_span_size, 0u);
}

TEST(ApiImportPlannerTest, CompatibilityModeRejectsMissingImports) {
    auto catalog = test_catalog();
    auto plan = ApiImportPlanner::plan(
        test_imports(),
        catalog,
        ApiResolutionMode::Compatibility,
        GuestPtr{0x40000000},
        GuestPtr{0x50000000});
    ASSERT_FALSE(plan);
    EXPECT_EQ(plan.error().code, narval::ErrorCode::NotFound);
}

TEST(ApiImportMapperTest, MaterializesThunkAndVariableRegions) {
    auto catalog = test_catalog();
    auto plan = ApiImportPlanner::plan(
        test_imports(),
        catalog,
        ApiResolutionMode::Lenient,
        GuestPtr{0x40000000},
        GuestPtr{0x50000000});
    ASSERT_TRUE(plan) << plan.error().message;

    SegmentedGuestMemory memory;
    ASSERT_TRUE(ApiImportMapper::materialize(plan.value(), memory));

    const auto thunk_address = plan.value().thunk_base + plan.value().placements[0].thunk_offset;
    auto bytes = memory.read(thunk_address, 2);
    ASSERT_TRUE(bytes) << bytes.error().message;
    EXPECT_EQ(bytes.value()[0], std::byte{0x00});
    EXPECT_EQ(bytes.value()[1], std::byte{0xde});

    const std::array<std::byte, 1> patch{std::byte{0}};
    EXPECT_FALSE(memory.write(thunk_address, patch));

    const auto variable_address = GuestPtr{plan.value().placements[1].resolved_address};
    EXPECT_TRUE(memory.write(variable_address, patch));
}

// Composite-resolver extra symbols: plugin hashtable chains consulted exactly
// where the catalog misses, matching firmware's resolver-interface layering.
TEST(ApiImportPlannerTest, ExtraSymbolsResolveCatalogMissesAsDirectGuestCode) {
    auto catalog = test_catalog();
    std::vector<ImportSymbol> imports{
        ImportSymbol{"malloc", narval::elf_symbol_hash("malloc"), 2},
        ImportSymbol{"my_plugin_function", narval::elf_symbol_hash("my_plugin_function"), 2},
    };
    std::vector<std::pair<std::uint32_t, std::uint32_t>> extra{
        {narval::elf_symbol_hash("my_plugin_function"), 0x11004000},
    };
    auto plan = ApiImportPlanner::plan(
        imports,
        catalog,
        ApiResolutionMode::Compatibility, // strict mode must accept the chain hit
        GuestPtr{0x40000000},
        GuestPtr{0x50000000},
        &extra);
    ASSERT_TRUE(plan) << plan.error().message;
    ASSERT_EQ(plan.value().placements.size(), 2u);

    const auto& direct = plan.value().placements[1];
    EXPECT_TRUE(direct.direct_guest_code);
    EXPECT_EQ(direct.kind, ApiSymbolKind::Function);
    EXPECT_EQ(direct.state, ApiResolutionState::Implemented);
    // Thumb bit set, address is the plugin's own .text — no thunk window detour.
    EXPECT_EQ(direct.resolved_address.value, 0x11004001u);
    EXPECT_EQ(direct.thunk_offset, 0u);
    EXPECT_TRUE(plan.value().missing_imports.empty());
}

TEST(ApiImportPlannerTest, CatalogWinsOverExtraSymbols) {
    auto catalog = test_catalog();
    std::vector<ImportSymbol> imports{
        ImportSymbol{"malloc", narval::elf_symbol_hash("malloc"), 2},
    };
    // A chain entry shadowing a firmware symbol must never win: apps add
    // firmware_api_interface to the composite first, so catalog order is
    // authoritative.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> extra{
        {narval::elf_symbol_hash("malloc"), 0x11004000},
    };
    auto plan = ApiImportPlanner::plan(
        imports, catalog, ApiResolutionMode::Lenient,
        GuestPtr{0x40000000}, GuestPtr{0x50000000}, &extra);
    ASSERT_TRUE(plan) << plan.error().message;
    const auto& placement = plan.value().placements[0];
    EXPECT_FALSE(placement.direct_guest_code);
    EXPECT_NE(placement.resolved_address.value, 0x11004001u);
}

TEST(ApiImportPlannerTest, ChainOrderFirstHitWins) {
    auto catalog = test_catalog();
    std::vector<ImportSymbol> imports{
        ImportSymbol{"dup_symbol", narval::elf_symbol_hash("dup_symbol"), 2},
    };
    std::vector<std::pair<std::uint32_t, std::uint32_t>> extra{
        {narval::elf_symbol_hash("dup_symbol"), 0x11004000},
        {narval::elf_symbol_hash("dup_symbol"), 0x11005000},
    };
    auto plan = ApiImportPlanner::plan(
        imports, catalog, ApiResolutionMode::Lenient,
        GuestPtr{0x40000000}, GuestPtr{0x50000000}, &extra);
    ASSERT_TRUE(plan) << plan.error().message;
    EXPECT_EQ(plan.value().placements[0].resolved_address.value, 0x11004001u);
}

TEST(ApiImportMapperTest, DirectPlacementsDoNotCorruptThunkWindow) {
    auto catalog = test_catalog();
    std::vector<ImportSymbol> imports{
        // A catalog-resolved thunk first, then a direct hit: if the direct
        // placement were stamped at thunk_base+0 it would overwrite the udf
        // bytes of the real first thunk.
        ImportSymbol{"malloc", narval::elf_symbol_hash("malloc"), 2},
        ImportSymbol{"my_plugin_function", narval::elf_symbol_hash("my_plugin_function"), 2},
    };
    std::vector<std::pair<std::uint32_t, std::uint32_t>> extra{
        {narval::elf_symbol_hash("my_plugin_function"), 0x11004000},
    };
    auto plan = ApiImportPlanner::plan(
        imports, catalog, ApiResolutionMode::Lenient,
        GuestPtr{0x40000000}, GuestPtr{0x50000000}, &extra);
    ASSERT_TRUE(plan) << plan.error().message;

    SegmentedGuestMemory memory;
    ASSERT_TRUE(ApiImportMapper::materialize(plan.value(), memory));

    // malloc owns thunk slot zero and its udf bytes must survive intact.
    auto bytes = memory.read(plan.value().thunk_base, 2);
    ASSERT_TRUE(bytes) << bytes.error().message;
    EXPECT_EQ(bytes.value()[0], std::byte{0x00});
    EXPECT_EQ(bytes.value()[1], std::byte{0xde});

    // Exactly one thunk was allocated: the direct hit consumed no cursor.
    const auto& malloc_placement = plan.value().placements[0];
    EXPECT_EQ(malloc_placement.thunk_offset, 0u);
    EXPECT_EQ(plan.value().placements[1].direct_guest_code, true);
}

} // namespace
