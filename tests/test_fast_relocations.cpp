#include <gtest/gtest.h>

#include <cstddef>
#include <fstream>
#include <iterator>
#include <narval/loader/elf_file.h>
#include <narval/loader/relocation_plan.h>
#include <vector>

namespace {

std::vector<std::byte> read_fixture(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if(!in) return {};
    std::vector<std::byte> out;
    char ch;
    while(in.get(ch)) out.push_back(static_cast<std::byte>(ch));
    return out;
}

const char* tetris_fixture_path() {
    return NARVAL_TEST_DATA_DIR "/tetris.fap";
}

} // namespace

TEST(FastRelocationTest, RealTetrisFapUsesFastRelocationsWithPrecedence) {
    const auto bytes = read_fixture(tetris_fixture_path());
    ASSERT_FALSE(bytes.empty()) << "fixture missing: " << tetris_fixture_path();

    auto elf_result = narval::ElfFile::parse(bytes);
    ASSERT_TRUE(elf_result.has_value()) << elf_result.error().message;
    const auto& elf = elf_result.value();
    ASSERT_TRUE(elf.has_fast_relocations());
    ASSERT_FALSE(elf.fast_relocation_sections().empty());

    const auto& fast = elf.fast_relocation_sections().front();
    EXPECT_EQ(fast.name, ".fast.rel.text");
    EXPECT_EQ(fast.target_name, ".text");

    auto plan_result = narval::RelocationPlanner::build(elf);
    ASSERT_TRUE(plan_result.has_value()) << plan_result.error().message;
    const auto& plan = plan_result.value();

    std::size_t fast_entries = 0;
    std::size_t normal_entries = 0;
    std::size_t hash_entries = 0;
    std::size_t section_entries = 0;
    for(const auto& entry : plan.entries) {
        switch(entry.symbol_kind) {
        case narval::RelocationSymbolKind::ElfSymbolIndex:
            ++normal_entries;
            break;
        case narval::RelocationSymbolKind::FastApiHash:
            ++fast_entries;
            ++hash_entries;
            break;
        case narval::RelocationSymbolKind::FastInternalSection:
            ++fast_entries;
            ++section_entries;
            break;
        }
    }

    // tetris.fap: all .text relocations come from fast format; the standard
    // .rel.text section must be superseded, not double-applied.
    EXPECT_GT(fast_entries, 0u);
    EXPECT_GT(hash_entries, 0u);
    EXPECT_GT(section_entries, 0u);

    bool superseded_diagnostic = false;
    for(const auto& diagnostic : plan.diagnostics) {
        if(diagnostic.message.find("superseded") != std::string::npos) {
            superseded_diagnostic = true;
        }
        EXPECT_NE(diagnostic.severity, narval::RelocationDiagnosticSeverity::Error)
            << diagnostic.message;
    }
    EXPECT_TRUE(superseded_diagnostic);

    // Every fast offset must land inside the .text section bounds.
    const narval::ElfSection* text = elf.find_section(".text");
    ASSERT_NE(text, nullptr);
    for(const auto& entry : plan.entries) {
        if(entry.symbol_kind == narval::RelocationSymbolKind::ElfSymbolIndex) continue;
        EXPECT_LT(entry.offset_in_target + 4u, text->size + 4u);
    }
}

TEST(FastRelocationTest, ApiHashEntriesMatchImportedSymbols) {
    const auto bytes = read_fixture(tetris_fixture_path());
    ASSERT_FALSE(bytes.empty());
    auto elf_result = narval::ElfFile::parse(bytes);
    ASSERT_TRUE(elf_result.has_value());
    const auto& elf = elf_result.value();
    auto plan_result = narval::RelocationPlanner::build(elf);
    ASSERT_TRUE(plan_result.has_value());
    const auto& plan = plan_result.value();

    for(const auto& entry : plan.entries) {
        if(entry.symbol_kind != narval::RelocationSymbolKind::FastApiHash) continue;
        bool found = false;
        for(const auto& import : elf.imports()) {
            if(import.hash == entry.fast_hash) {
                found = true;
                break;
            }
        }
        EXPECT_TRUE(found) << "hash 0x" << std::hex << entry.fast_hash << " not in imports";
    }
}
