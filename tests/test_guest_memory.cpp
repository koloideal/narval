#include <gtest/gtest.h>

#include <array>

#include <narval/memory/segmented_guest_memory.h>

namespace {

using narval::GuestPtr;
using narval::MemoryPermission;
using narval::SegmentedGuestMemory;

TEST(SegmentedGuestMemoryTest, WritesAndReadsBytes) {
    SegmentedGuestMemory memory;
    ASSERT_TRUE(memory.map(GuestPtr{0x1000}, 16, MemoryPermission::Read | MemoryPermission::Write, "test"));

    const std::array<std::byte, 4> input{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
    ASSERT_TRUE(memory.write(GuestPtr{0x1002}, input));

    auto output = memory.read(GuestPtr{0x1000}, 6);
    ASSERT_TRUE(output) << output.error().message;
    ASSERT_EQ(output.value().size(), 6u);
    EXPECT_EQ(output.value()[0], std::byte{0});
    EXPECT_EQ(output.value()[1], std::byte{0});
    EXPECT_EQ(output.value()[2], std::byte{1});
    EXPECT_EQ(output.value()[5], std::byte{4});
}

TEST(SegmentedGuestMemoryTest, RejectsOverlappingMaps) {
    SegmentedGuestMemory memory;
    ASSERT_TRUE(memory.map(GuestPtr{0x1000}, 16, MemoryPermission::Read, "a"));
    auto result = memory.map(GuestPtr{0x1008}, 16, MemoryPermission::Read, "b");
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, narval::ErrorCode::MemoryConflict);
}

TEST(SegmentedGuestMemoryTest, EnforcesWritePermission) {
    SegmentedGuestMemory memory;
    ASSERT_TRUE(memory.map(GuestPtr{0x1000}, 4, MemoryPermission::Read, "ro"));
    const std::array<std::byte, 1> input{std::byte{1}};
    auto result = memory.write(GuestPtr{0x1000}, input);
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, narval::ErrorCode::PermissionDenied);
}

TEST(SegmentedGuestMemoryTest, CanSpanAdjacentSegments) {
    SegmentedGuestMemory memory;
    ASSERT_TRUE(memory.map(GuestPtr{0x1000}, 4, MemoryPermission::Read | MemoryPermission::Write, "a"));
    ASSERT_TRUE(memory.map(GuestPtr{0x1004}, 4, MemoryPermission::Read | MemoryPermission::Write, "b"));

    const std::array<std::byte, 6> input{
        std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}, std::byte{5}, std::byte{6}};
    ASSERT_TRUE(memory.write(GuestPtr{0x1002}, input));
    auto output = memory.read(GuestPtr{0x1002}, 6);
    ASSERT_TRUE(output);
    EXPECT_EQ(output.value()[0], std::byte{1});
    EXPECT_EQ(output.value()[5], std::byte{6});
}

TEST(SegmentedGuestMemoryTest, U32UsesLittleEndianGuestLayout) {
    SegmentedGuestMemory memory;
    ASSERT_TRUE(memory.map(GuestPtr{0x2000}, 4, MemoryPermission::Read | MemoryPermission::Write, "word"));
    ASSERT_TRUE(memory.write_u32(GuestPtr{0x2000}, 0x12345678));

    auto bytes = memory.read(GuestPtr{0x2000}, 4);
    ASSERT_TRUE(bytes);
    EXPECT_EQ(bytes.value()[0], std::byte{0x78});
    EXPECT_EQ(bytes.value()[1], std::byte{0x56});
    EXPECT_EQ(bytes.value()[2], std::byte{0x34});
    EXPECT_EQ(bytes.value()[3], std::byte{0x12});

    auto value = memory.read_u32(GuestPtr{0x2000});
    ASSERT_TRUE(value);
    EXPECT_EQ(value.value(), 0x12345678u);
}

} // namespace

namespace {

TEST(SegmentedGuestMemoryTest, ProtectChangesRegionPermissions) {
    SegmentedGuestMemory memory;
    ASSERT_TRUE(memory.map(
        GuestPtr{0x3000},
        4,
        MemoryPermission::Read | MemoryPermission::Write | MemoryPermission::Execute,
        "text"));

    const std::array<std::byte, 1> input{std::byte{1}};
    ASSERT_TRUE(memory.write(GuestPtr{0x3000}, input));
    ASSERT_TRUE(memory.protect(GuestPtr{0x3000}, 4, MemoryPermission::Read | MemoryPermission::Execute));
    EXPECT_FALSE(memory.write(GuestPtr{0x3000}, input));

    auto output = memory.read(GuestPtr{0x3000}, 1);
    ASSERT_TRUE(output);
    EXPECT_EQ(output.value()[0], std::byte{1});
}

} // namespace
