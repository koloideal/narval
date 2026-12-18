#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <vector>

#include <narval/api/api_dispatcher.h>
#include <narval/memory/guest_heap.h>
#include <narval/memory/guest_string.h>
#include <narval/memory/handle_table.h>
#include <narval/memory/segmented_guest_memory.h>
#include <narval/runtime/guest_work_queue.h>
#include <narval/services/kernel/furi_service.h>
#include <narval/services/system/storage_service.h>
#include <narval/storage/virtual_filesystem.h>

#ifdef __unix__
#include <unistd.h>
#endif

namespace {

struct ApiFixture {
    narval::SegmentedGuestMemory memory;
    narval::HandleTable handles;
    narval::GuestWorkQueue work_queue;
    narval::ApiDispatcher dispatcher;
    narval::ApiImportPlacement placement;
    narval::CpuContext cpu;

    ApiFixture() {
        auto mapped = memory.map(
            narval::GuestPtr{0x30000000}, 0x8000,
            narval::MemoryPermission::Read | narval::MemoryPermission::Write,
            "test-scratch");
        EXPECT_TRUE(mapped.has_value());
        cpu.sp = 0x30000000;
    }

    std::uint32_t invoke(const char* name, std::initializer_list<std::uint32_t> args) {
        cpu.r = {0};
        std::size_t i = 0;
        for(std::uint32_t value : args) cpu.r[i++] = value;
        narval::ApiInvocation invocation(placement, cpu, memory);
        const narval::ApiHandler* handler = dispatcher.handler_for(name);
        EXPECT_TRUE(handler != nullptr) << name;
        if(handler == nullptr) return 0;
        auto result = (*handler)(invocation);
        EXPECT_TRUE(result.has_value()) << name << ": " << result.error().message;
        return cpu.r[0];
    }

    void write_bytes(narval::GuestPtr address, const std::string& bytes) {
        std::vector<std::byte> raw(bytes.size());
        for(std::size_t i = 0; i < bytes.size(); ++i) raw[i] = static_cast<std::byte>(bytes[i]);
        auto written = memory.write(address, raw);
        ASSERT_TRUE(written.has_value());
    }

    void write_cstr(narval::GuestPtr address, const std::string& text, std::size_t capacity = 128) {
        auto written = narval::write_guest_cstring(memory, address, text, capacity);
        ASSERT_TRUE(written.has_value());
    }
};

struct StorageFixture : ApiFixture {
    static std::filesystem::path unique_root() {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
#ifdef __unix__
        return std::filesystem::temp_directory_path() /
            ("narval-fw-api-" + std::to_string(::getpid()) + "-" + std::to_string(stamp));
#else
        return std::filesystem::temp_directory_path() /
            ("narval-fw-api-" + std::to_string(stamp));
#endif
    }

    const std::filesystem::path root = unique_root();
    narval::VirtualFilesystem vfs{root};
    narval::StorageService storage{handles, vfs};

    StorageFixture() {
        EXPECT_TRUE(storage.register_handlers(dispatcher).has_value());
    }

    ~StorageFixture() {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
};

TEST(FirmwareApiBatchTest, StreamSeekToCharMatchesFirmwareForwardAndBackwardPositions) {
    StorageFixture f;
    const std::uint32_t stream = f.invoke("string_stream_alloc", {});
    ASSERT_NE(stream, 0u);
    f.write_bytes(narval::GuestPtr{0x30000100}, "abcdef");
    EXPECT_EQ(f.invoke("stream_write", {stream, 0x30000100, 6}), 6u);

    // StreamOffsetFromStart is 1 in firmware stream.h, not 0.
    EXPECT_EQ(f.invoke("stream_seek", {stream, 0, 1}), 1u);
    EXPECT_EQ(f.invoke("stream_tell", {stream}), 0u);

    // Forward search skips the current/first character: 'a' at index 0 is not
    // a valid hit when the search starts at position 0.
    EXPECT_EQ(f.invoke("stream_seek_to_char", {stream, 'a', 0}), 0u);
    EXPECT_EQ(f.invoke("stream_tell", {stream}), 0u);
    EXPECT_EQ(f.invoke("stream_seek_to_char", {stream, 'c', 0}), 1u);
    EXPECT_EQ(f.invoke("stream_tell", {stream}), 2u);

    // Backward search examines characters strictly before the input position.
    EXPECT_EQ(f.invoke("stream_seek", {stream, 2, 1}), 1u);
    EXPECT_EQ(f.invoke("stream_seek_to_char", {stream, 'c', 1}), 0u);
    EXPECT_EQ(f.invoke("stream_tell", {stream}), 2u);
    EXPECT_EQ(f.invoke("stream_seek", {stream, 0, 2}), 1u); // end
    EXPECT_EQ(f.invoke("stream_seek_to_char", {stream, 'd', 1}), 1u);
    EXPECT_EQ(f.invoke("stream_tell", {stream}), 3u);

    // Failed seeks restore the input position.
    EXPECT_EQ(f.invoke("stream_seek_to_char", {stream, 'x', 0}), 0u);
    EXPECT_EQ(f.invoke("stream_tell", {stream}), 3u);
}

TEST(FirmwareApiBatchTest, StreamSeekUsesFirmwareOffsetEnumAndClampsFailures) {
    StorageFixture f;
    const std::uint32_t stream = f.invoke("string_stream_alloc", {});
    f.write_bytes(narval::GuestPtr{0x30000100}, "abcdef");
    EXPECT_EQ(f.invoke("stream_write", {stream, 0x30000100, 6}), 6u);

    EXPECT_EQ(f.invoke("stream_seek", {stream, 2, 1}), 1u); // start + 2
    EXPECT_EQ(f.invoke("stream_tell", {stream}), 2u);
    EXPECT_EQ(f.invoke("stream_seek", {stream, 1, 0}), 1u); // current + 1
    EXPECT_EQ(f.invoke("stream_tell", {stream}), 3u);
    EXPECT_EQ(f.invoke("stream_seek", {stream, static_cast<std::uint32_t>(-1), 2}), 1u); // end - 1
    EXPECT_EQ(f.invoke("stream_tell", {stream}), 5u);

    // Firmware clamps out-of-range seeks and reports false rather than
    // allowing a position outside the stream.
    EXPECT_EQ(f.invoke("stream_seek", {stream, 99, 1}), 0u);
    EXPECT_EQ(f.invoke("stream_tell", {stream}), 6u);
    EXPECT_EQ(f.invoke("stream_seek", {stream, static_cast<std::uint32_t>(-99), 0}), 0u);
    EXPECT_EQ(f.invoke("stream_tell", {stream}), 0u);
}

TEST(FirmwareApiBatchTest, FlipperFormatCountsValuesAndUpdatesKeysInPlace) {
    StorageFixture f;
    auto resolved = f.vfs.resolve("/ext/config.txt");
    ASSERT_TRUE(resolved.has_value());
    {
        std::ofstream out(resolved.value(), std::ios::binary | std::ios::trunc);
        out << "Filetype: X\nVersion: 1\nTokens: one two three\nOther: keep\n";
    }

    f.write_cstr(narval::GuestPtr{0x30000200}, "/ext/config.txt");
    f.write_cstr(narval::GuestPtr{0x30000280}, "Tokens");
    f.write_cstr(narval::GuestPtr{0x30000300}, "four five");
    f.write_cstr(narval::GuestPtr{0x30000380}, "Other");

    const std::uint32_t format = f.invoke("flipper_format_file_alloc", {});
    ASSERT_NE(format, 0u);
    EXPECT_EQ(f.invoke("flipper_format_file_open_existing", {format, 0x30000200}), 1u);
    EXPECT_EQ(f.invoke("flipper_format_get_value_count", {format, 0x30000280, 0x30000400}), 1u);
    auto count = f.memory.read_u32(narval::GuestPtr{0x30000400});
    ASSERT_TRUE(count.has_value());
    EXPECT_EQ(count.value(), 3u);

    EXPECT_EQ(f.invoke("flipper_format_update_string_cstr", {format, 0x30000280, 0x30000300}), 1u);

    f.storage.set_string_reader([](std::uint32_t handle, narval::GuestMemory&) {
        return handle == 77 ? std::string{"six"} : std::string{};
    });
    EXPECT_EQ(f.invoke("flipper_format_update_string", {format, 0x30000380, 77}), 1u);
    EXPECT_EQ(f.invoke("flipper_format_file_close", {format}), 1u);

    std::ifstream in(resolved.value(), std::ios::binary);
    const std::string content{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    EXPECT_EQ(content, "Filetype: X\nVersion: 1\nTokens: four five\nOther: six\n");
}

struct FuriFixture : ApiFixture {
};

TEST(FirmwareApiBatchTest, LocaleFormatTimeUsesExactDateTimeLayoutAndFirmware12hRules) {
    FuriFixture f;
    auto heap_result = narval::GuestHeap::create(f.memory, narval::GuestPtr{0x20000000}, 64 * 1024);
    ASSERT_TRUE(heap_result.has_value());
    narval::FuriService service{f.handles, heap_result.value(), f.work_queue};
    ASSERT_TRUE(service.register_handlers(f.dispatcher).has_value());

    const std::uint32_t out = f.invoke("furi_string_alloc", {});
    ASSERT_NE(out, 0u);
    // DateTime: hour@0 minute@1 second@2 day@3 month@4 pad@5 year-le@6 weekday@8.
    const std::vector<std::byte> datetime = {
        std::byte{13}, std::byte{4}, std::byte{5}, std::byte{3}, std::byte{4},
        std::byte{0}, std::byte{0xe8}, std::byte{7}, std::byte{2}, std::byte{0}};
    ASSERT_TRUE(f.memory.write(narval::GuestPtr{0x30000100}, datetime).has_value());

    EXPECT_EQ(f.invoke("locale_format_time", {out, 0x30000100, 1, 1}), 0u);
    auto text = service.read_string_content(out, f.memory);
    ASSERT_TRUE(text.has_value());
    EXPECT_EQ(text.value(), "01:04:05 PM");

    // Midnight wraps to 12 AM; no seconds when show_seconds is false.
    ASSERT_TRUE(f.memory.write(narval::GuestPtr{0x30000100}, std::vector<std::byte>{
        std::byte{0}, std::byte{7}, std::byte{8}, std::byte{3}, std::byte{4},
        std::byte{0}, std::byte{0xe8}, std::byte{7}, std::byte{2}, std::byte{0}}).has_value());
    EXPECT_EQ(f.invoke("locale_format_time", {out, 0x30000100, 1, 0}), 0u);
    text = service.read_string_content(out, f.memory);
    ASSERT_TRUE(text.has_value());
    EXPECT_EQ(text.value(), "12:07 AM");

    f.write_cstr(narval::GuestPtr{0x30000200}, "/");
    EXPECT_EQ(f.invoke("locale_format_date", {out, 0x30000100, 2, 0x30000200}), 0u);
    text = service.read_string_content(out, f.memory);
    ASSERT_TRUE(text.has_value());
    EXPECT_EQ(text.value(), "2024/04/03");
}

TEST(FirmwareApiBatchTest, KernelLockStateAndThreadMetadataRoundTrip) {
    FuriFixture f;
    auto heap_result = narval::GuestHeap::create(f.memory, narval::GuestPtr{0x20000000}, 64 * 1024);
    ASSERT_TRUE(heap_result.has_value());
    narval::FuriService service{f.handles, heap_result.value(), f.work_queue};
    ASSERT_TRUE(service.register_handlers(f.dispatcher).has_value());

    EXPECT_EQ(f.invoke("furi_kernel_lock", {}), 0u);
    EXPECT_EQ(f.invoke("furi_kernel_lock", {}), 1u);
    EXPECT_EQ(f.invoke("furi_kernel_restore_lock", {0}), 0u);
    EXPECT_EQ(f.invoke("furi_kernel_lock", {}), 0u);
    EXPECT_EQ(f.invoke("furi_kernel_restore_lock", {7}), 0xffffffffu);
    EXPECT_EQ(f.invoke("furi_kernel_unlock", {}), 1u);

    const std::uint32_t thread = f.invoke("furi_thread_alloc", {});
    ASSERT_NE(thread, 0u);
    f.write_cstr(narval::GuestPtr{0x30000200}, "testapp");
    EXPECT_EQ(f.invoke("furi_thread_set_appid", {thread, 0x30000200}), 0u);
    auto object = f.handles.get<narval::FuriService::ThreadObject>(thread);
    ASSERT_TRUE(object != nullptr);
    EXPECT_EQ(object->appid, "testapp");

    service.set_executing_thread_handle(thread);
    EXPECT_EQ(f.invoke("furi_thread_set_stdout_callback", {0x10001001, 0xabcd}), 0u);
    service.set_executing_thread_handle(0);
    EXPECT_EQ(object->stdout_callback, 0x10001001u);
    EXPECT_EQ(object->stdout_context, 0xabcdu);
}

} // namespace
