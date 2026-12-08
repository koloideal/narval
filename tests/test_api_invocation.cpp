#include <gtest/gtest.h>

#include <narval/api/api_invocation.h>
#include <narval/memory/segmented_guest_memory.h>

TEST(ApiInvocationTest, RegisterArgumentsComeFromR0ToR3Only) {
    narval::SegmentedGuestMemory memory;
    auto mapped = memory.map(
        narval::GuestPtr{0x30000000},
        4096,
        narval::MemoryPermission::Read | narval::MemoryPermission::Write,
        "stack");
    ASSERT_TRUE(mapped.has_value());

    narval::CpuContext cpu;
    cpu.r = {10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, 120, 130};
    cpu.sp = 0x30000000;

    narval::ApiImportPlacement placement;
    narval::ApiInvocation invocation(placement, cpu, memory);

    for(std::size_t i = 0; i < 4; ++i) {
        auto value = invocation.arg32(i);
        ASSERT_TRUE(value.has_value());
        EXPECT_EQ(value.value(), cpu.r[i]);
    }
}

TEST(ApiInvocationTest, FifthArgumentComesFromGuestStackNotR4) {
    narval::SegmentedGuestMemory memory;
    auto mapped = memory.map(
        narval::GuestPtr{0x30000000},
        4096,
        narval::MemoryPermission::Read | narval::MemoryPermission::Write,
        "stack");
    ASSERT_TRUE(mapped.has_value());
    ASSERT_TRUE(memory.write_u32(narval::GuestPtr{0x30000000}, 0xdeadbeef).has_value());
    ASSERT_TRUE(memory.write_u32(narval::GuestPtr{0x30000004}, 0xcafebabe).has_value());

    narval::CpuContext cpu;
    cpu.r = {1, 2, 3, 4, 5555, 6666};
    cpu.sp = 0x30000000;

    narval::ApiImportPlacement placement;
    narval::ApiInvocation invocation(placement, cpu, memory);

    auto fifth = invocation.arg32(4);
    ASSERT_TRUE(fifth.has_value());
    EXPECT_EQ(fifth.value(), 0xdeadbeefu);

    auto sixth = invocation.arg32(5);
    ASSERT_TRUE(sixth.has_value());
    EXPECT_EQ(sixth.value(), 0xcafebabeu);
}
