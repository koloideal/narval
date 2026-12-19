#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <narval/application/fap_image_loader.h>
#include <narval/application/fap_inspector.h>
#include <narval/domain/symbol_hash.h>
#include <narval/loader/fap_package.h>
#include <narval/loader/memory_layout.h>
#include <narval/loader/relocation_applier.h>
#include <narval/loader/relocation_plan.h>
#include <narval/loader/section_loader.h>
#include <narval/memory/segmented_guest_memory.h>
#include <span>
#include <string>
#include <vector>

namespace {

void put_u16(std::vector<std::byte>& bytes, std::size_t offset, std::uint16_t value) {
    bytes[offset] = static_cast<std::byte>(value & 0xffu);
    bytes[offset + 1] = static_cast<std::byte>((value >> 8u) & 0xffu);
}

void put_u32(std::vector<std::byte>& bytes, std::size_t offset, std::uint32_t value) {
    for(std::size_t i = 0; i < 4; ++i) {
        bytes[offset + i] = static_cast<std::byte>((value >> (i * 8u)) & 0xffu);
    }
}

void align_to(std::vector<std::byte>& bytes, std::size_t alignment) {
    while(bytes.size() % alignment != 0) bytes.push_back(std::byte{0});
}

std::size_t append_bytes(std::vector<std::byte>& bytes, const std::vector<std::byte>& data, std::size_t alignment = 1) {
    align_to(bytes, alignment);
    const std::size_t offset = bytes.size();
    bytes.insert(bytes.end(), data.begin(), data.end());
    return offset;
}

std::vector<std::byte> bytes_from_string(const std::string& value) {
    std::vector<std::byte> result;
    result.reserve(value.size());
    for(char c : value) result.push_back(static_cast<std::byte>(c));
    return result;
}

void write_section_header(
    std::vector<std::byte>& bytes,
    std::size_t section_table_offset,
    std::size_t index,
    std::uint32_t name,
    std::uint32_t type,
    std::uint32_t flags,
    std::uint32_t address,
    std::uint32_t offset,
    std::uint32_t size,
    std::uint32_t link,
    std::uint32_t info,
    std::uint32_t alignment,
    std::uint32_t entry_size) {
    const std::size_t base = section_table_offset + index * 40;
    put_u32(bytes, base + 0, name);
    put_u32(bytes, base + 4, type);
    put_u32(bytes, base + 8, flags);
    put_u32(bytes, base + 12, address);
    put_u32(bytes, base + 16, offset);
    put_u32(bytes, base + 20, size);
    put_u32(bytes, base + 24, link);
    put_u32(bytes, base + 28, info);
    put_u32(bytes, base + 32, alignment);
    put_u32(bytes, base + 36, entry_size);
}

std::vector<std::byte> make_test_fap(
    std::uint32_t relocation_type = 2,
    std::vector<std::byte> text = {std::byte{0x70}, std::byte{0x47}, std::byte{0}, std::byte{0}}) {
    constexpr std::size_t section_count = 7;
    std::vector<std::byte> bytes(52, std::byte{0});

    bytes[0] = std::byte{0x7f};
    bytes[1] = std::byte{'E'};
    bytes[2] = std::byte{'L'};
    bytes[3] = std::byte{'F'};
    bytes[4] = std::byte{1}; // ELFCLASS32
    bytes[5] = std::byte{1}; // little endian
    bytes[6] = std::byte{1}; // current version
    bytes[8] = std::byte{5}; // EABI version

    const std::size_t text_offset = append_bytes(bytes, text, 4);

    std::vector<std::byte> manifest(85, std::byte{0});
    put_u32(manifest, 0, 0x52474448);
    put_u32(manifest, 4, 1);
    put_u16(manifest, 8, 1); // API minor
    put_u16(manifest, 10, 87); // API major
    put_u16(manifest, 12, 7); // target
    put_u16(manifest, 14, 2048);
    put_u32(manifest, 16, 1);
    const std::string app_name = "Tetris";
    for(std::size_t i = 0; i < app_name.size(); ++i) {
        manifest[20 + i] = static_cast<std::byte>(app_name[i]);
    }
    const std::size_t manifest_offset = append_bytes(bytes, manifest, 4);

    std::vector<std::byte> symtab(3 * 16, std::byte{0});
    put_u32(symtab, 16 + 0, 1); // "malloc"
    symtab[16 + 12] = std::byte{0x12}; // global function
    put_u16(symtab, 16 + 14, 0); // undefined
    put_u32(symtab, 32 + 0, 8); // "main"
    put_u32(symtab, 32 + 4, 4); // st_value — the +8 field is st_size
    symtab[32 + 12] = std::byte{0x12};
    put_u16(symtab, 32 + 14, 1); // .text
    const std::size_t symtab_offset = append_bytes(bytes, symtab, 4);

    const auto strtab = bytes_from_string(std::string("\0malloc\0main\0", 13));
    const std::size_t strtab_offset = append_bytes(bytes, strtab, 1);

    std::vector<std::byte> rel(8, std::byte{0});
    put_u32(rel, 0, 0); // patch start of .text
    put_u32(rel, 4, (1u << 8u) | relocation_type);
    const std::size_t rel_offset = append_bytes(bytes, rel, 4);

    const std::string shstrtab_text("\0.text\0.fapmeta\0.symtab\0.strtab\0.rel.text\0.shstrtab\0", 52);
    const auto shstrtab = bytes_from_string(shstrtab_text);
    const std::size_t shstrtab_offset = append_bytes(bytes, shstrtab, 1);

    align_to(bytes, 4);
    const std::size_t section_table_offset = bytes.size();
    bytes.resize(bytes.size() + section_count * 40, std::byte{0});

    put_u16(bytes, 16, 1); // ET_REL
    put_u16(bytes, 18, 40); // EM_ARM
    put_u32(bytes, 20, 1);
    put_u32(bytes, 24, 0); // entry offset in .text
    put_u32(bytes, 32, static_cast<std::uint32_t>(section_table_offset));
    put_u32(bytes, 36, 0x05000000); // EABI5-ish flags
    put_u16(bytes, 40, 52);
    put_u16(bytes, 46, 40);
    put_u16(bytes, 48, section_count);
    put_u16(bytes, 50, 6);

    write_section_header(bytes, section_table_offset, 1, 1, 1, 0x6, 0, text_offset, text.size(), 0, 0, 4, 0);
    write_section_header(bytes, section_table_offset, 2, 7, 1, 0, 0, manifest_offset, manifest.size(), 0, 0, 1, 0);
    write_section_header(bytes, section_table_offset, 3, 16, 2, 0, 0, symtab_offset, symtab.size(), 4, 1, 4, 16);
    write_section_header(bytes, section_table_offset, 4, 24, 3, 0, 0, strtab_offset, strtab.size(), 0, 0, 1, 0);
    write_section_header(bytes, section_table_offset, 5, 32, 9, 0, 0, rel_offset, rel.size(), 3, 1, 4, 8);
    write_section_header(bytes, section_table_offset, 6, 42, 3, 0, 0, shstrtab_offset, shstrtab.size(), 0, 0, 1, 0);

    return bytes;
}

std::span<const std::byte> as_span(const std::vector<std::byte>& bytes) {
    return std::span<const std::byte>(bytes.data(), bytes.size());
}

TEST(FapPackageTest, ParsesManifestSectionsSymbolsAndRelocations) {
    const auto bytes = make_test_fap();
    auto package_result = narval::FapPackage::parse(as_span(bytes));
    ASSERT_TRUE(package_result) << package_result.error().message;

    const auto& package = package_result.value();
    EXPECT_EQ(package.manifest.magic, 0x52474448u);
    EXPECT_EQ(package.manifest.manifest_version, 1u);
    EXPECT_EQ(package.manifest.api_version.major, 87u);
    EXPECT_EQ(package.manifest.api_version.minor, 1u);
    EXPECT_EQ(package.manifest.hardware_target_id, 7u);
    EXPECT_EQ(package.manifest.stack_size, 2048u);
    EXPECT_EQ(package.manifest.name, "Tetris");
    EXPECT_FALSE(package.manifest.is_plugin());

    EXPECT_EQ(package.elf.type(), 1u);
    EXPECT_EQ(package.elf.machine(), 40u);
    ASSERT_NE(package.elf.find_section(".text"), nullptr);
    ASSERT_NE(package.elf.find_section(".fapmeta"), nullptr);
    EXPECT_FALSE(package.elf.has_fast_relocations());

    ASSERT_EQ(package.elf.imports().size(), 1u);
    EXPECT_EQ(package.elf.imports()[0].name, "malloc");
    EXPECT_EQ(package.elf.imports()[0].hash, narval::elf_symbol_hash("malloc"));

    ASSERT_EQ(package.elf.relocation_sections().size(), 1u);
    EXPECT_EQ(package.elf.relocation_sections()[0].name, ".rel.text");
    EXPECT_EQ(package.elf.relocation_sections()[0].target_section_index, 1u);
    EXPECT_EQ(package.elf.relocation_sections()[0].relocation_count, 1u);
}

TEST(FapPackageTest, RejectsNonElfInput) {
    const std::array<std::byte, 8> garbage{};
    const auto result = narval::FapPackage::parse(std::span<const std::byte>(garbage.data(), garbage.size()));
    ASSERT_FALSE(result);
}

TEST(FapInspectorTest, CombinesPackageAndCompatibilityReport) {
    const auto bytes = make_test_fap();
    narval::ApiCatalog catalog{narval::ApiProfile{"test", 87, 1}};
    ASSERT_TRUE(catalog.register_symbol(narval::ApiSymbolDescription{
        "malloc", 0, narval::ApiSymbolKind::Function, narval::ApiSymbolAvailability::Implemented}));

    narval::FapInspector inspector{catalog};
    auto report = inspector.inspect(as_span(bytes));
    ASSERT_TRUE(report) << report.error().message;
    EXPECT_EQ(report.value().compatibility.implemented_count(), 1u);
    EXPECT_EQ(report.value().compatibility.missing_count(), 0u);
    EXPECT_EQ(report.value().compatibility.level, narval::CompatibilityLevel::Loadable);
}

} // namespace

namespace {





TEST(FapImageLoaderTest, LoadsSyntheticImageEndToEnd) {
    const auto bytes = make_test_fap();
    narval::ApiCatalog catalog{narval::ApiProfile{"test", 87, 1}};
    narval::ApiSymbolDescription malloc;
    malloc.name = "malloc";
    malloc.kind = narval::ApiSymbolKind::Function;
    malloc.availability = narval::ApiSymbolAvailability::Implemented;
    ASSERT_TRUE(catalog.register_symbol(malloc));

    narval::SegmentedGuestMemory memory;
    narval::FapLoadOptions options;
    auto image = narval::FapImageLoader::load(as_span(bytes), memory, catalog, options);
    ASSERT_TRUE(image) << image.error().message;

    EXPECT_EQ(image.value().entry_point.value, 0x10000000u);
    ASSERT_EQ(image.value().api_import_plan.placements.size(), 1u);
    EXPECT_EQ(image.value().api_import_plan.placements[0].name, "malloc");

    auto patched = memory.read_u32(narval::GuestPtr{0x10000000});
    ASSERT_TRUE(patched) << patched.error().message;
    EXPECT_EQ(patched.value(), image.value().api_import_plan.placements[0].resolved_address.value + 0x4770u);

    const std::array<std::byte, 1> patch{std::byte{0}};
    EXPECT_FALSE(memory.write(narval::GuestPtr{0x10000000}, patch));
}

TEST(RelocationApplierTest, AppliesAbs32AgainstExternalSymbol) {
    const auto bytes = make_test_fap();
    auto package_result = narval::FapPackage::parse(as_span(bytes));
    ASSERT_TRUE(package_result) << package_result.error().message;

    auto layout_result = narval::MemoryLayoutPlanner::plan(package_result.value().elf, narval::GuestPtr{0x10000000});
    ASSERT_TRUE(layout_result) << layout_result.error().message;
    auto plan_result = narval::RelocationPlanner::build(package_result.value().elf);
    ASSERT_TRUE(plan_result) << plan_result.error().message;

    narval::SegmentedGuestMemory memory;
    ASSERT_TRUE(narval::SectionLoader::load(package_result.value().elf, layout_result.value(), memory));

    narval::StaticExternalSymbolResolver external;
    external.add("malloc", narval::GuestPtr{0x40000001});
    ASSERT_TRUE(narval::RelocationApplier::apply(
        package_result.value().elf,
        layout_result.value(),
        plan_result.value(),
        memory,
        external));

    auto patched = memory.read_u32(narval::GuestPtr{0x10000000});
    ASSERT_TRUE(patched) << patched.error().message;
    EXPECT_EQ(patched.value(), 0x40004771u);
}

TEST(SectionLoaderTest, CopiesSectionsThenAppliesFinalPermissions) {
    const auto bytes = make_test_fap();
    auto package_result = narval::FapPackage::parse(as_span(bytes));
    ASSERT_TRUE(package_result) << package_result.error().message;

    auto layout_result = narval::MemoryLayoutPlanner::plan(package_result.value().elf, narval::GuestPtr{0x10000000});
    ASSERT_TRUE(layout_result) << layout_result.error().message;

    narval::SegmentedGuestMemory memory;
    ASSERT_TRUE(narval::SectionLoader::load(package_result.value().elf, layout_result.value(), memory));

    auto loaded = memory.read(narval::GuestPtr{0x10000000}, 4);
    ASSERT_TRUE(loaded) << loaded.error().message;
    EXPECT_EQ(loaded.value()[0], std::byte{0x70});
    EXPECT_EQ(loaded.value()[1], std::byte{0x47});

    ASSERT_TRUE(narval::SectionLoader::protect(layout_result.value(), memory));
    const std::array<std::byte, 1> patch{std::byte{0}};
    EXPECT_FALSE(memory.write(narval::GuestPtr{0x10000000}, patch));
}

TEST(MemoryLayoutPlannerTest, PlacesAllocatableSectionsInGuestSpace) {
    const auto bytes = make_test_fap();
    auto package_result = narval::FapPackage::parse(as_span(bytes));
    ASSERT_TRUE(package_result) << package_result.error().message;

    auto layout_result = narval::MemoryLayoutPlanner::plan(package_result.value().elf, narval::GuestPtr{0x10000000});
    ASSERT_TRUE(layout_result) << layout_result.error().message;
    const auto& layout = layout_result.value();

    ASSERT_EQ(layout.placements.size(), 1u);
    EXPECT_EQ(layout.placements[0].name, ".text");
    EXPECT_EQ(layout.placements[0].address.value, 0x10000000u);
    EXPECT_EQ(layout.placements[0].size, 4u);
    EXPECT_TRUE(narval::has_permission(layout.placements[0].permissions, narval::MemoryPermission::Execute));
    EXPECT_EQ(layout.placements[0].source, narval::SectionLoadSource::FileBytes);
    EXPECT_EQ(layout.end_address().value, 0x10000004u);
}

TEST(RelocationPlannerTest, ParsesSyntheticAbs32Entry) {
    const auto bytes = make_test_fap();
    auto package_result = narval::FapPackage::parse(as_span(bytes));
    ASSERT_TRUE(package_result) << package_result.error().message;

    auto plan_result = narval::RelocationPlanner::build(package_result.value().elf);
    ASSERT_TRUE(plan_result) << plan_result.error().message;
    const auto& plan = plan_result.value();

    ASSERT_EQ(plan.entries.size(), 1u);
    EXPECT_EQ(plan.entries[0].type, 2u);
    EXPECT_EQ(plan.entries[0].symbol_index, 1u);
    EXPECT_TRUE(plan.entries[0].supported);
    EXPECT_EQ(plan.unsupported_count(), 0u);
    EXPECT_EQ(plan.error_count(), 0u);
}


TEST(RelocationApplierTest, AppliesDirectThumbBranchRelocation) {
    const std::vector<std::byte> branch_template{
        std::byte{0x00}, std::byte{0xf0},
        std::byte{0x00}, std::byte{0xf8},
    };
    const auto bytes = make_test_fap(10, branch_template);
    auto package_result = narval::FapPackage::parse(as_span(bytes));
    ASSERT_TRUE(package_result) << package_result.error().message;

    auto layout_result = narval::MemoryLayoutPlanner::plan(package_result.value().elf, narval::GuestPtr{0x10000000});
    ASSERT_TRUE(layout_result) << layout_result.error().message;
    auto plan_result = narval::RelocationPlanner::build(package_result.value().elf);
    ASSERT_TRUE(plan_result) << plan_result.error().message;

    narval::SegmentedGuestMemory memory;
    ASSERT_TRUE(narval::SectionLoader::load(package_result.value().elf, layout_result.value(), memory));

    narval::StaticExternalSymbolResolver external;
    external.add("malloc", narval::GuestPtr{0x10002001});
    ASSERT_TRUE(narval::RelocationApplier::apply(
        package_result.value().elf,
        layout_result.value(),
        plan_result.value(),
        memory,
        external));

    auto patched = memory.read(narval::GuestPtr{0x10000000}, 4);
    ASSERT_TRUE(patched) << patched.error().message;
    const std::uint16_t hi = static_cast<std::uint16_t>(patched.value()[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(patched.value()[1]) << 8u);
    const std::uint16_t lo = static_cast<std::uint16_t>(patched.value()[2]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(patched.value()[3]) << 8u);
    const std::uint32_t sign = (hi >> 10u) & 1u;
    const std::uint32_t j1 = (lo >> 13u) & 1u;
    const std::uint32_t j2 = (lo >> 11u) & 1u;
    const std::uint32_t i1 = (j1 ^ sign) ^ 1u;
    const std::uint32_t i2 = (j2 ^ sign) ^ 1u;
    const std::uint32_t decoded =
        (sign << 24u) | (i1 << 23u) | (i2 << 22u) |
        ((hi & 0x3ffu) << 12u) | ((lo & 0x7ffu) << 1u);
    EXPECT_EQ(decoded, 0x2000u);
}

TEST(RelocationApplierTest, AppliesOutOfRangeThumbBranchThroughVeneer) {
    const std::vector<std::byte> branch_template{
        std::byte{0x00}, std::byte{0xf0},
        std::byte{0x00}, std::byte{0xf8},
    };
    const auto bytes = make_test_fap(10, branch_template);
    auto package_result = narval::FapPackage::parse(as_span(bytes));
    ASSERT_TRUE(package_result) << package_result.error().message;

    auto layout_result = narval::MemoryLayoutPlanner::plan(package_result.value().elf, narval::GuestPtr{0x10000000});
    ASSERT_TRUE(layout_result) << layout_result.error().message;
    auto plan_result = narval::RelocationPlanner::build(package_result.value().elf);
    ASSERT_TRUE(plan_result) << plan_result.error().message;

    narval::SegmentedGuestMemory memory;
    ASSERT_TRUE(narval::SectionLoader::load(package_result.value().elf, layout_result.value(), memory));

    narval::StaticExternalSymbolResolver external;
    external.add("malloc", narval::GuestPtr{0x50000001});
    const auto applied = narval::RelocationApplier::apply(
        package_result.value().elf,
        layout_result.value(),
        plan_result.value(),
        memory,
        external);
    ASSERT_TRUE(applied) << applied.error().message;

    const auto& placements = layout_result.value().placements;
    std::uint32_t highest_end = 0;
    for(const auto& placement : placements) {
        const std::uint64_t end = static_cast<std::uint64_t>(placement.address.value) + placement.size;
        if(end > highest_end) highest_end = static_cast<std::uint32_t>(end);
    }
    const std::uint32_t veneer_base = (highest_end + 4095u) & ~4095u;
    const auto veneer = memory.read(narval::GuestPtr{veneer_base}, 8);
    ASSERT_TRUE(veneer);
    const auto& bytes_out = veneer.value();
    // ldr.w pc, [pc, #0] then the absolute target literal with the Thumb bit.
    EXPECT_EQ(bytes_out[0], std::byte{0xdf});
    EXPECT_EQ(bytes_out[1], std::byte{0xf8});
    EXPECT_EQ(bytes_out[2], std::byte{0x00});
    EXPECT_EQ(bytes_out[3], std::byte{0xf0});
    EXPECT_EQ(bytes_out[4], std::byte{0x01});
    EXPECT_EQ(bytes_out[5], std::byte{0x00});
    EXPECT_EQ(bytes_out[6], std::byte{0x00});
    EXPECT_EQ(bytes_out[7], std::byte{0x50});
}

TEST(FapImageLoaderTest, StrictModeAppliesOfficialMajorGate) {
    const auto bytes = make_test_fap();
    narval::ApiCatalog catalog{narval::ApiProfile{"test", 86, 0}};
    narval::ApiSymbolDescription malloc;
    malloc.name = "malloc";
    malloc.kind = narval::ApiSymbolKind::Function;
    malloc.availability = narval::ApiSymbolAvailability::Implemented;
    ASSERT_TRUE(catalog.register_symbol(malloc));

    narval::SegmentedGuestMemory memory;
    narval::FapLoadOptions options;
    options.resolution_mode = narval::ApiResolutionMode::Strict;
    const auto image = narval::FapImageLoader::load(as_span(bytes), memory, catalog, options);
    ASSERT_FALSE(image);
    EXPECT_EQ(image.error().code, narval::ErrorCode::Unsupported);
}

} // namespace
