#include <gtest/gtest.h>

#include <optional>

#include <narval/api/api_dispatcher.h>
#include <narval/memory/guest_heap.h>
#include <narval/memory/handle_table.h>
#include <narval/memory/segmented_guest_memory.h>
#include <narval/services/hardware/lfrfid_service.h>

namespace {

struct Fixture {
    narval::SegmentedGuestMemory memory;
    narval::HandleTable handles;
    narval::ApiDispatcher dispatcher;
    narval::ApiImportPlacement placement;
    narval::CpuContext cpu;
    std::optional<narval::GuestHeap> heap;

    Fixture() {
        (void)memory.map(
            narval::GuestPtr{0x30000000}, 4096,
            narval::MemoryPermission::Read | narval::MemoryPermission::Write,
            "stack");
        cpu.sp = 0x30000000;
        auto created = narval::GuestHeap::create(memory, narval::GuestPtr{0x20000000}, 0x1000000);
        if(created) heap.emplace(std::move(created.value()));
    }

    std::uint32_t call(const char* name, std::initializer_list<std::uint32_t> args) {
        cpu.r = {0};
        std::size_t i = 0;
        for(std::uint32_t a : args) cpu.r[i++] = a;
        narval::ApiInvocation invocation(placement, cpu, memory);
        const narval::ApiHandler* handler = dispatcher.handler_for(name);
        EXPECT_TRUE(handler != nullptr);
        if(handler == nullptr) return 0;
        auto result = (*handler)(invocation);
        EXPECT_TRUE(result.has_value());
        return cpu.r[0];
    }

    void write_u32(std::uint32_t address, std::uint32_t value) {
        std::vector<std::byte> bytes(4);
        for(int i = 0; i < 4; ++i) bytes[i] = static_cast<std::byte>((value >> (8u * i)) & 0xffu);
        (void)memory.write(narval::GuestPtr{address}, bytes);
    }
    std::uint32_t read_u32(std::uint32_t address) {
        auto bytes = memory.read(narval::GuestPtr{address}, 4);
        if(!bytes) return 0;
        std::uint32_t v = 0;
        for(int i = 0; i < 4; ++i) v |= static_cast<std::uint32_t>(bytes.value()[i]) << (8u * i);
        return v;
    }
    void write_cstr(std::uint32_t address, const char* text) {
        std::vector<std::byte> bytes(std::char_traits<char>::length(text) + 1, std::byte{0});
        for(std::size_t i = 0; i < bytes.size() - 1; ++i) bytes[i] = static_cast<std::byte>(text[i]);
        (void)memory.write(narval::GuestPtr{address}, bytes);
    }
};

constexpr std::uint32_t kStruct = 0x20001000;
constexpr std::uint32_t kArray = 0x20002000;
constexpr std::uint32_t kName = 0x20003000;

// Builds a minimal firmware-shaped ProtocolBase array in guest memory:
// two protocols with distinct sizes and names.
void materialize_test_protocols(Fixture& f) {
    // struct 0: data_size 5, name "EM4100"; struct 1: data_size 8, name "Electra"
    f.write_u32(kStruct + 0, 5);
    f.write_u32(kStruct + 4, kName);
    f.write_cstr(kName, "EM4100");
    f.write_u32(kStruct + 64 + 0, 8);
    f.write_u32(kStruct + 64 + 4, kName + 16);
    f.write_cstr(kName + 16, "Electra");
    f.write_u32(kArray + 0, kStruct);
    f.write_u32(kArray + 4, kStruct + 64);
}

} // namespace

TEST(ProtocolDictTest, AllocReadsProtocolShapesFromGuestMemory) {
    Fixture f;
    narval::LfrRfidService service{f.handles, *f.heap};
    ASSERT_TRUE(service.register_handlers(f.dispatcher).has_value());
    materialize_test_protocols(f);

    const std::uint32_t dict = f.call("protocol_dict_alloc", {kArray, 2});
    ASSERT_NE(dict, 0u);
    EXPECT_EQ(f.call("protocol_dict_get_data_size", {dict, 0}), 5u);
    EXPECT_EQ(f.call("protocol_dict_get_data_size", {dict, 1}), 8u);
    EXPECT_EQ(f.call("protocol_dict_get_max_data_size", {dict}), 8u);
}

TEST(ProtocolDictTest, SetGetDataRoundTripsPerProtocolBlobs) {
    Fixture f;
    narval::LfrRfidService service{f.handles, *f.heap};
    ASSERT_TRUE(service.register_handlers(f.dispatcher).has_value());
    materialize_test_protocols(f);
    const std::uint32_t dict = f.call("protocol_dict_alloc", {kArray, 2});
    ASSERT_NE(dict, 0u);

    const std::uint32_t buffer = 0x20004000;
    std::vector<std::byte> input{std::byte{0xde}, std::byte{0xad}, std::byte{0xbe}, std::byte{0xef}, std::byte{0x42}};
    ASSERT_TRUE(f.memory.write(narval::GuestPtr{buffer}, input).has_value());
    f.call("protocol_dict_set_data", {dict, 0, buffer, 8});

    std::vector<std::byte> zeros(8, std::byte{0});
    ASSERT_TRUE(f.memory.write(narval::GuestPtr{buffer}, zeros).has_value());
    f.call("protocol_dict_get_data", {dict, 0, buffer, 8});
    auto back = f.memory.read(narval::GuestPtr{buffer}, 5);
    ASSERT_TRUE(back.has_value());
    for(std::size_t i = 0; i < 5; ++i) {
        EXPECT_EQ(back.value()[i], input[i]) << "byte " << i;
    }
    // Protocol 1 blob untouched by protocol 0 writes.
    f.call("protocol_dict_get_data", {dict, 1, buffer, 8});
    back = f.memory.read(narval::GuestPtr{buffer}, 3);
    ASSERT_TRUE(back.has_value());
    for(int i = 0; i < 3; ++i) EXPECT_EQ(back.value()[i], std::byte{0});
}

TEST(ProtocolDictTest, GetNameReturnsGuestStringAndLookupFindsIndex) {
    Fixture f;
    narval::LfrRfidService service{f.handles, *f.heap};
    ASSERT_TRUE(service.register_handlers(f.dispatcher).has_value());
    materialize_test_protocols(f);
    const std::uint32_t dict = f.call("protocol_dict_alloc", {kArray, 2});
    ASSERT_NE(dict, 0u);

    EXPECT_EQ(f.call("protocol_dict_get_name", {dict, 0}), kName);
    EXPECT_EQ(f.call("protocol_dict_get_name", {dict, 1}), kName + 16);
    // lookup by name string
    f.write_cstr(0x20005000, "Electra");
    EXPECT_EQ(f.call("protocol_dict_get_protocol_by_name", {dict, 0x20005000}), 1u);
    f.write_cstr(0x20005000, "Nonsense");
    EXPECT_EQ(f.call("protocol_dict_get_protocol_by_name", {dict, 0x20005000}), 0xffffffffu);
}

TEST(LfrRfidWorkerTest, LifecycleAcceptsRealHandles) {
    Fixture f;
    narval::LfrRfidService service{f.handles, *f.heap};
    ASSERT_TRUE(service.register_handlers(f.dispatcher).has_value());
    materialize_test_protocols(f);
    const std::uint32_t dict = f.call("protocol_dict_alloc", {kArray, 2});
    ASSERT_NE(dict, 0u);

    const std::uint32_t worker = f.call("lfrfid_worker_alloc", {dict});
    ASSERT_NE(worker, 0u);
    f.call("lfrfid_worker_start_thread", {worker});
    f.call("lfrfid_worker_read_start", {worker, 0, 0x10001000, 0x44});
    f.call("lfrfid_worker_emulate_start", {worker, 0});
    f.call("lfrfid_worker_stop", {worker});
    f.call("lfrfid_worker_stop_thread", {worker});
    f.call("lfrfid_worker_free", {worker});
    f.call("protocol_dict_free", {dict});
    // reaching here without structured errors is the lifecycle contract
}

TEST(ProtocolDictTest, FreeIsTolerantAndInvalidIndexIsSafe) {
    Fixture f;
    narval::LfrRfidService service{f.handles, *f.heap};
    ASSERT_TRUE(service.register_handlers(f.dispatcher).has_value());
    materialize_test_protocols(f);
    const std::uint32_t dict = f.call("protocol_dict_alloc", {kArray, 2});
    ASSERT_NE(dict, 0u);
    EXPECT_EQ(f.call("protocol_dict_get_data_size", {dict, 99}), 0u);
    EXPECT_EQ(f.call("protocol_dict_get_name", {dict, 99}), 0u);
}
