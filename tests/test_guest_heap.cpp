#include <gtest/gtest.h>

#include <array>
#include <memory>
#include <narval/memory/guest_heap.h>
#include <narval/memory/handle_table.h>
#include <narval/memory/segmented_guest_memory.h>

namespace {

using narval::GuestHeap;
using narval::GuestPtr;
using narval::HandleTable;
using narval::SegmentedGuestMemory;

TEST(GuestHeapTest, AllocatesAlignedBlocksAndCoalescesFreeSpace) {
    SegmentedGuestMemory memory;
    auto heap_result = GuestHeap::create(memory, GuestPtr{0x20000000}, 4096);
    ASSERT_TRUE(heap_result) << heap_result.error().message;
    auto heap = std::move(heap_result.value());

    auto first = heap.allocate(100, 8);
    auto second = heap.allocate(32, 16);
    ASSERT_TRUE(first) << first.error().message;
    ASSERT_TRUE(second) << second.error().message;
    EXPECT_EQ(first.value().value % 8u, 0u);
    EXPECT_EQ(second.value().value % 16u, 0u);
    EXPECT_NE(first.value(), second.value());

    ASSERT_TRUE(heap.free(first.value()));
    ASSERT_TRUE(heap.free(second.value()));
    auto large = heap.allocate(4000, 8);
    ASSERT_TRUE(large) << large.error().message;
}

TEST(GuestHeapTest, ReallocPreservesBytesAndToleratesInteriorFree) {
    SegmentedGuestMemory memory;
    auto heap_result = GuestHeap::create(memory, GuestPtr{0x20000000}, 4096);
    ASSERT_TRUE(heap_result) << heap_result.error().message;
    auto heap = std::move(heap_result.value());

    auto allocation = heap.allocate(8, 8);
    ASSERT_TRUE(allocation) << allocation.error().message;
    const std::array<std::byte, 8> original{
        std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4},
        std::byte{5}, std::byte{6}, std::byte{7}, std::byte{8},
    };
    ASSERT_TRUE(memory.write(allocation.value(), original));

    auto grown = heap.reallocate(allocation.value(), 64);
    ASSERT_TRUE(grown) << grown.error().message;
    auto copied = memory.read(grown.value(), original.size());
    ASSERT_TRUE(copied) << copied.error().message;
    EXPECT_EQ(copied.value(), std::vector<std::byte>(original.begin(), original.end()));

    // Interior frees are tolerated as no-ops (sloppy guest frees must not
    // crash the app); only truly unknown pointers are rejected.
    EXPECT_TRUE(heap.free(grown.value() + 1));
    ASSERT_TRUE(heap.free(grown.value()));
}

TEST(GuestHeapTest, CallocZeroesGuestMemory) {
    SegmentedGuestMemory memory;
    auto heap_result = GuestHeap::create(memory, GuestPtr{0x20000000}, 4096);
    ASSERT_TRUE(heap_result) << heap_result.error().message;
    auto heap = std::move(heap_result.value());

    auto allocation = heap.allocate_zeroed(4, 8);
    ASSERT_TRUE(allocation) << allocation.error().message;
    auto bytes = memory.read(allocation.value(), 32);
    ASSERT_TRUE(bytes) << bytes.error().message;
    for(const auto byte : bytes.value()) {
        EXPECT_EQ(byte, std::byte{0});
    }
}

TEST(HandleTableTest, ReturnsOnlyObjectsOfMatchingType) {
    HandleTable table;
    auto text = std::make_shared<std::string>("viewport");
    const auto handle = table.insert(text);

    EXPECT_EQ(table.get<std::string>(handle), text);
    EXPECT_EQ(table.get<int>(handle), nullptr);
    EXPECT_TRUE(table.remove(handle));
    EXPECT_EQ(table.get<std::string>(handle), nullptr);
}

} // namespace
