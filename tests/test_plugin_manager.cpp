#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <vector>

#include <narval/api/api_catalog.h>
#include <narval/api/api_dispatcher.h>
#include <narval/domain/symbol_hash.h>
#include <narval/memory/guest_heap.h>
#include <narval/memory/handle_table.h>
#include <narval/memory/segmented_guest_memory.h>
#include <narval/runtime/guest_work_queue.h>
#include <narval/services/kernel/furi_service.h>
#include <narval/services/system/plugin_service.h>
#include <narval/storage/virtual_filesystem.h>

namespace {

using narval::ApiDispatcher;
using narval::CpuContext;
using narval::GuestPtr;
using narval::MemoryPermission;
using narval::PluginService;
using narval::SegmentedGuestMemory;

// ---------------------------------------------------------------------------
// Synthetic plugin ELF fabrication. The shape replicates what the firmware
// toolchain emits: an entry stub whose literal word is relocated to the
// FlipperAppPluginDescriptor, a descriptor whose first field is relocated to
// the appid string, and one private import resolvable only through the
// composite chain. That shape is the whole contract plugin_manager validates.
// ---------------------------------------------------------------------------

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

void write_section_header(
    std::vector<std::byte>& bytes,
    std::size_t table_offset,
    std::size_t index,
    std::uint32_t name,
    std::uint32_t type,
    std::uint32_t flags,
    std::uint32_t offset,
    std::uint32_t size,
    std::uint32_t link,
    std::uint32_t info,
    std::uint32_t alignment,
    std::uint32_t entry_size) {
    const std::size_t base = table_offset + index * 40;
    put_u32(bytes, base + 0, name);
    put_u32(bytes, base + 4, type);
    put_u32(bytes, base + 8, flags);
    put_u32(bytes, base + 12, 0);
    put_u32(bytes, base + 16, offset);
    put_u32(bytes, base + 20, size);
    put_u32(bytes, base + 24, link);
    put_u32(bytes, base + 28, info);
    put_u32(bytes, base + 32, alignment);
    put_u32(bytes, base + 36, entry_size);
}

// Plugin with: entry stub + literal reloc, descriptor+appid in .rodata with
// reloc, one private import "exp_fn". Descriptor ep_api_version is 7.
std::vector<std::byte> make_test_plugin() {
    // section indices: 0 null, 1 .text, 2 .fapmeta, 3 .rodata, 4 .symtab,
    // 5 .strtab, 6 .rel.text, 7 .rel.rodata, 8 .shstrtab
    constexpr std::size_t section_count = 9;
    std::vector<std::byte> bytes(52, std::byte{0});

    bytes[0] = std::byte{0x7f};
    bytes[1] = std::byte{'E'};
    bytes[2] = std::byte{'L'};
    bytes[3] = std::byte{'F'};
    bytes[4] = std::byte{1};
    bytes[5] = std::byte{1};
    bytes[6] = std::byte{1};
    bytes[8] = std::byte{5};

    // .text: `ldr r0, [pc]; bx lr` then the literal word at offset 4 —
    // relocated at load time to the descriptor address.
    std::vector<std::byte> text{
        std::byte{0x00}, std::byte{0x48}, std::byte{0x70}, std::byte{0x47},
        std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}};
    const std::size_t text_offset = append_bytes(bytes, text, 4);

    // .fapmeta: plugin marker is stack_size == 0 (offset 14 stays zero).
    std::vector<std::byte> manifest(85, std::byte{0});
    put_u32(manifest, 0, 0x52474448);
    put_u32(manifest, 4, 1);
    put_u16(manifest, 8, 1);
    put_u16(manifest, 10, 87);
    put_u16(manifest, 12, 7);
    // offset 14 stack_size deliberately zero — the is_plugin marker
    put_u32(manifest, 16, 1);
    const std::string plugin_name = "testplug";
    for(std::size_t i = 0; i < plugin_name.size(); ++i) {
        manifest[20 + i] = static_cast<std::byte>(plugin_name[i]);
    }
    const std::size_t manifest_offset = append_bytes(bytes, manifest, 4);

    // .rodata: descriptor {appid ptr @0 (reloc), ep_api_version 7 @4, entry @8}
    // then the appid string at offset 12.
    std::vector<std::byte> rodata(12, std::byte{0});
    put_u32(rodata, 4, 7); // ep_api_version — matched against manager_alloc arg
    for(char c : std::string("testplug\0", 9)) rodata.push_back(static_cast<std::byte>(c));
    const std::size_t rodata_offset = append_bytes(bytes, rodata, 4);

    // strtab layout: \0 exp_fn\0 descriptor\0 appid_str\0
    //                  0  1      8          19
    const std::string strtab_data("\0exp_fn\0descriptor\0appid_str\0", 29);
    std::vector<std::byte> strtab;
    for(char c : strtab_data) strtab.push_back(static_cast<std::byte>(c));

    // symtab: null, exp_fn (undefined import), descriptor (.rodata+0),
    // appid_str (.rodata+12)
    std::vector<std::byte> symtab(4 * 16, std::byte{0});
    put_u32(symtab, 16 + 0, 1); // "exp_fn"
    symtab[16 + 12] = std::byte{0x12};
    put_u16(symtab, 16 + 14, 0); // undefined — the private import
    put_u32(symtab, 32 + 0, 8); // "descriptor"
    // st_value lives at +4 in the ELF32 symbol layout — the etext test's +8
    // writes st_size instead, which only goes unnoticed because nothing
    // relocates against those symbols. Here the relocation precision is the
    // entire point: descriptor at .rodata+0, string at .rodata+12.
    put_u32(symtab, 32 + 4, 0);
    symtab[32 + 12] = std::byte{0x12};
    put_u16(symtab, 32 + 14, 3); // section .rodata
    put_u32(symtab, 48 + 0, 19); // "appid_str"
    put_u32(symtab, 48 + 4, 12);
    symtab[48 + 12] = std::byte{0x12};
    put_u16(symtab, 48 + 14, 3);
    const std::size_t symtab_offset = append_bytes(bytes, symtab, 4);
    const std::size_t strtab_offset = append_bytes(bytes, strtab, 1);

    // .rel.text: literal word at .text+4 → descriptor (sym 2), R_ARM_ABS32.
    std::vector<std::byte> rel_text(8, std::byte{0});
    put_u32(rel_text, 0, 4);
    put_u32(rel_text, 4, (2u << 8u) | 2u);
    const std::size_t rel_text_offset = append_bytes(bytes, rel_text, 4);

    // .rel.rodata: descriptor field 0 → appid_str (sym 3), R_ARM_ABS32.
    std::vector<std::byte> rel_rodata(8, std::byte{0});
    put_u32(rel_rodata, 0, 0);
    put_u32(rel_rodata, 4, (3u << 8u) | 2u);
    const std::size_t rel_rodata_offset = append_bytes(bytes, rel_rodata, 4);

    const std::string shstrtab_data(
        "\0.text\0.fapmeta\0.rodata\0.symtab\0.strtab\0.rel.text\0.rel.rodata\0.shstrtab\0", 72);
    std::vector<std::byte> shstrtab;
    for(char c : shstrtab_data) shstrtab.push_back(static_cast<std::byte>(c));
    const std::size_t shstrtab_offset = append_bytes(bytes, shstrtab, 1);

    align_to(bytes, 4);
    const std::size_t section_table_offset = bytes.size();
    bytes.resize(bytes.size() + section_count * 40, std::byte{0});

    put_u16(bytes, 16, 1); // ET_REL
    put_u16(bytes, 18, 40); // EM_ARM
    put_u32(bytes, 20, 1);
    put_u32(bytes, 24, 0); // entry: .text+0
    put_u32(bytes, 32, static_cast<std::uint32_t>(section_table_offset));
    put_u32(bytes, 36, 0x05000000);
    put_u16(bytes, 40, 52);
    put_u16(bytes, 46, 40);
    put_u16(bytes, 48, section_count);
    put_u16(bytes, 50, 8);

    // name offsets inside shstrtab:
    // \0 .text\0 .fapmeta\0 .rodata\0 .symtab\0 .strtab\0 .rel.text\0 .rel.rodata\0 .shstrtab\0
    //  0 1      7         16        24        32        40          50            63
    write_section_header(bytes, section_table_offset, 1, 1, 1, 0x6, text_offset, text.size(), 0, 0, 4, 0);
    write_section_header(bytes, section_table_offset, 2, 7, 1, 0, manifest_offset, manifest.size(), 0, 0, 1, 0);
    write_section_header(bytes, section_table_offset, 3, 16, 1, 0x2, rodata_offset, rodata.size(), 0, 0, 4, 0);
    write_section_header(bytes, section_table_offset, 4, 24, 2, 0, symtab_offset, symtab.size(), 5, 1, 4, 16);
    write_section_header(bytes, section_table_offset, 5, 32, 3, 0, strtab_offset, strtab.size(), 0, 0, 1, 0);
    write_section_header(bytes, section_table_offset, 6, 40, 9, 0, rel_text_offset, rel_text.size(), 4, 1, 4, 8);
    write_section_header(bytes, section_table_offset, 7, 50, 9, 0, rel_rodata_offset, rel_rodata.size(), 4, 3, 4, 8);
    write_section_header(bytes, section_table_offset, 8, 63, 3, 0, shstrtab_offset, shstrtab.size(), 0, 0, 1, 0);

    return bytes;
}

// ---------------------------------------------------------------------------

struct Fixture {
    SegmentedGuestMemory memory;
    narval::HandleTable handles;
    ApiDispatcher dispatcher;
    narval::GuestWorkQueue work_queue;
    std::optional<narval::GuestHeap> heap;
    std::optional<narval::FuriService> furi;
    std::optional<PluginService> plugins;
    narval::ApiCatalog catalog{narval::ApiProfile{"test", 87, 1}};
    std::filesystem::path storage_root;

    Fixture() {
        (void)memory.map(
            GuestPtr{0x30000000}, 0x10000,
            MemoryPermission::Read | MemoryPermission::Write,
            "test-backing");
        auto created = narval::GuestHeap::create(memory, GuestPtr{0x20000000}, 0x1000000);
        if(created) heap.emplace(std::move(created.value()));
        furi.emplace(handles, *heap, work_queue);
        (void)furi->register_handlers(dispatcher);
        plugins.emplace(handles, memory, catalog, dispatcher);

        storage_root = std::filesystem::temp_directory_path() / "narval_pluginmgr_test";
        std::error_code ec;
        std::filesystem::remove_all(storage_root, ec);
        std::filesystem::create_directories(storage_root / "ext" / "plugins");
        vfs.emplace(storage_root);
        plugins->set_vfs(&vfs.value());
    }

    ~Fixture() {
        std::error_code ec;
        std::filesystem::remove_all(storage_root, ec);
    }

    std::optional<narval::VirtualFilesystem> vfs;

    bool register_plugins() {
        return plugins->register_handlers(dispatcher).has_value();
    }

    std::uint32_t call(const char* name, std::vector<std::uint32_t> args, CpuContext& cpu) {
        cpu.r = {0};
        for(std::size_t i = 0; i < args.size() && i < 4; ++i) cpu.r[i] = args[i];
        const narval::ApiImportPlacement placement;
        narval::ApiInvocation invocation(placement, cpu, memory);
        const narval::ApiHandler* handler = dispatcher.handler_for(name);
        EXPECT_NE(handler, nullptr);
        if(handler == nullptr) return 0;
        auto result = (*handler)(invocation);
        EXPECT_TRUE(result.has_value());
        return cpu.r[0];
    }

    void write_bytes(std::uint32_t address, const std::vector<std::uint8_t>& data) {
        std::vector<std::byte> bytes;
        for(auto b : data) bytes.push_back(static_cast<std::byte>(b));
        (void)memory.write(GuestPtr{address}, bytes);
    }

    void write_u32(std::uint32_t address, std::uint32_t value) {
        write_bytes(address, {
            static_cast<std::uint8_t>(value & 0xff),
            static_cast<std::uint8_t>((value >> 8) & 0xff),
            static_cast<std::uint8_t>((value >> 16) & 0xff),
            static_cast<std::uint8_t>((value >> 24) & 0xff)});
    }

    void write_cstring(std::uint32_t address, const std::string& value) {
        std::vector<std::uint8_t> bytes;
        for(char c : value) bytes.push_back(static_cast<std::uint8_t>(c));
        bytes.push_back(0);
        write_bytes(address, bytes);
    }

    // Writes a HashtableApiInterface exporting `hash` at guest `target` and
    // returns the interface struct pointer.
    std::uint32_t write_interface(std::uint32_t at, std::uint32_t hash, std::uint32_t target) {
        const std::uint32_t table = at + 0x100;
        write_u32(at + 4, 0x11111111); // resolver callback — never executed host-side
        write_u32(at + 8, table);
        write_u32(at + 12, table + 8);
        write_u32(table + 0, hash);
        write_u32(table + 4, target);
        return at;
    }

    void write_plugin_file() {
        const auto plugin = make_test_plugin();
        std::ofstream stream(storage_root / "ext" / "plugins" / "testplug.fal", std::ios::binary);
        stream.write(reinterpret_cast<const char*>(plugin.data()), static_cast<std::streamsize>(plugin.size()));
    }
};

TEST(PluginManagerTest, RegistersCleanlyAlongsideFuriService) {
    Fixture f;
    // The plugin_manager family lived in furi as generic stubs before; a
    // duplicate registration failure here means the two services overlap.
    EXPECT_TRUE(f.register_plugins());
}

TEST(PluginManagerTest, ResolverGetReturnsIdentity) {
    Fixture f;
    ASSERT_TRUE(f.register_plugins());
    CpuContext cpu;
    const std::uint32_t resolver = f.call("composite_api_resolver_alloc", {}, cpu);
    ASSERT_NE(resolver, 0u);
    EXPECT_EQ(f.call("composite_api_resolver_get", {resolver}, cpu), resolver);
    f.call("composite_api_resolver_free", {resolver}, cpu);
}

TEST(PluginManagerTest, MalformedTablesDoNotCrash) {
    Fixture f;
    ASSERT_TRUE(f.register_plugins());
    CpuContext cpu;
    const std::uint32_t resolver = f.call("composite_api_resolver_alloc", {}, cpu);
    ASSERT_NE(resolver, 0u);
    // Zero pointer, inverted range, unaligned garbage — every shape must be
    // rejected quietly; firmware chains would fault, narval must not.
    f.call("composite_api_resolver_add", {resolver, 0}, cpu);
    f.write_u32(0x30000008, 0x30000200);
    f.write_u32(0x3000000c, 0x30000100); // end < begin
    f.call("composite_api_resolver_add", {resolver, 0x30000000}, cpu);
    f.write_u32(0x30000008, 0x30000100);
    f.write_u32(0x3000000c, 0x30000103); // not a multiple of 8
    f.call("composite_api_resolver_add", {resolver, 0x30000000}, cpu);
}

// The causation pair: the same plugin loads when the chain exports its
// private import and fails strict resolution when nothing does. Strictness is
// real — map_impl keeps the Compatibility default where missing is fatal.
TEST(PluginManagerTest, ChainResolutionLoadsPluginStrictly) {
    Fixture f;
    ASSERT_TRUE(f.register_plugins());
    f.write_plugin_file();
    CpuContext cpu;

    const std::uint32_t exp_hash = narval::elf_symbol_hash("exp_fn");
    const std::uint32_t iface = f.write_interface(0x30000000, exp_hash, 0x11000001);

    const std::uint32_t resolver = f.call("composite_api_resolver_alloc", {}, cpu);
    ASSERT_NE(resolver, 0u);
    f.call("composite_api_resolver_add", {resolver, iface}, cpu);

    f.write_cstring(0x30000400, "testplug");
    const std::uint32_t manager = f.call("plugin_manager_alloc", {0x30000400, 7, resolver}, cpu);
    ASSERT_NE(manager, 0u);

    f.write_cstring(0x30000500, "/ext/plugins/testplug.fal");
    const std::uint32_t status = f.call("plugin_manager_load_single", {manager, 0x30000500}, cpu);
    EXPECT_EQ(status, 0u) << "load must succeed when the chain resolves the private import";

    EXPECT_EQ(f.call("plugin_manager_get_count", {manager}, cpu), 1u);
    const std::uint32_t descriptor = f.call("plugin_manager_get", {manager, 0}, cpu);
    EXPECT_NE(descriptor, 0u);
    f.call("plugin_manager_free", {manager}, cpu);
}

TEST(PluginManagerTest, MissingChainFailsStrictLoad) {
    Fixture f;
    ASSERT_TRUE(f.register_plugins());
    f.write_plugin_file();
    CpuContext cpu;

    const std::uint32_t resolver = f.call("composite_api_resolver_alloc", {}, cpu);
    ASSERT_NE(resolver, 0u);
    // No add: the chain is empty and the catalog cannot know exp_fn.
    f.write_cstring(0x30000400, "testplug");
    const std::uint32_t manager = f.call("plugin_manager_alloc", {0x30000400, 7, resolver}, cpu);
    ASSERT_NE(manager, 0u);

    f.write_cstring(0x30000500, "/ext/plugins/testplug.fal");
    const std::uint32_t status = f.call("plugin_manager_load_single", {manager, 0x30000500}, cpu);
    EXPECT_EQ(status, 1u) << "PluginManagerErrorLoaderError expected without chain resolution";
    EXPECT_EQ(f.call("plugin_manager_get_count", {manager}, cpu), 0u);
    f.call("plugin_manager_free", {manager}, cpu);
}

TEST(PluginManagerTest, AppidMismatchRejected) {
    Fixture f;
    ASSERT_TRUE(f.register_plugins());
    f.write_plugin_file();
    CpuContext cpu;

    const std::uint32_t exp_hash = narval::elf_symbol_hash("exp_fn");
    const std::uint32_t iface = f.write_interface(0x30000000, exp_hash, 0x11000001);
    const std::uint32_t resolver = f.call("composite_api_resolver_alloc", {}, cpu);
    f.call("composite_api_resolver_add", {resolver, iface}, cpu);

    f.write_cstring(0x30000400, "wrong_appid");
    const std::uint32_t manager = f.call("plugin_manager_alloc", {0x30000400, 7, resolver}, cpu);
    ASSERT_NE(manager, 0u);
    f.write_cstring(0x30000500, "/ext/plugins/testplug.fal");
    EXPECT_EQ(f.call("plugin_manager_load_single", {manager, 0x30000500}, cpu), 2u)
        << "PluginManagerErrorApplicationIdMismatch expected";
    f.call("plugin_manager_free", {manager}, cpu);
}

TEST(PluginManagerTest, ApiVersionMismatchRejected) {
    Fixture f;
    ASSERT_TRUE(f.register_plugins());
    f.write_plugin_file();
    CpuContext cpu;

    const std::uint32_t exp_hash = narval::elf_symbol_hash("exp_fn");
    const std::uint32_t iface = f.write_interface(0x30000000, exp_hash, 0x11000001);
    const std::uint32_t resolver = f.call("composite_api_resolver_alloc", {}, cpu);
    f.call("composite_api_resolver_add", {resolver, iface}, cpu);

    f.write_cstring(0x30000400, "testplug");
    const std::uint32_t manager = f.call("plugin_manager_alloc", {0x30000400, 99, resolver}, cpu);
    ASSERT_NE(manager, 0u);
    f.write_cstring(0x30000500, "/ext/plugins/testplug.fal");
    EXPECT_EQ(f.call("plugin_manager_load_single", {manager, 0x30000500}, cpu), 3u)
        << "PluginManagerErrorAPIVersionMismatch expected";
    f.call("plugin_manager_free", {manager}, cpu);
}

} // namespace
