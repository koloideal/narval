#include <gtest/gtest.h>

#include <bit>
#include <cstring>
#include <narval/memory/segmented_guest_memory.h>
#include <narval/services/kernel/guest_printf.h>

namespace {

constexpr std::uint32_t kData = 0x20000000;
constexpr std::uint32_t kStackTop = 0x30001000;

// Lays out a variadic call the way a Cortex-M4 caller would: the format
// pointer in r0, varargs in r1-r3 then on the stack, 64-bit values on an
// even slot (AAPCS), doubles in core registers.
struct Call {
    narval::SegmentedGuestMemory memory;
    narval::ApiImportPlacement placement;
    narval::CpuContext cpu;
    std::vector<std::uint32_t> slots;

    Call() {
        (void)memory.map(narval::GuestPtr{kData}, 4096,
            narval::MemoryPermission::Read | narval::MemoryPermission::Write, "data");
        (void)memory.map(narval::GuestPtr{kStackTop - 4096}, 4096,
            narval::MemoryPermission::Read | narval::MemoryPermission::Write, "stack");
    }

    Call& i32(std::uint32_t v) { slots.push_back(v); return *this; }
    Call& i64(std::uint64_t v) {
        if(slots.size() % 2 == 0) slots.push_back(0xdeadbeef);  // slot 0 is the format
        slots.push_back(static_cast<std::uint32_t>(v));
        slots.push_back(static_cast<std::uint32_t>(v >> 32));
        return *this;
    }
    Call& f64(double v) { return i64(std::bit_cast<std::uint64_t>(v)); }
    Call& str(const char* s) {
        const std::uint32_t at = kData + 0x400 + static_cast<std::uint32_t>(strings_used);
        write_cstring(at, s);
        strings_used += std::strlen(s) + 1;
        return i32(at);
    }

    std::string run(const char* format) {
        write_cstring(kData, format);
        std::vector<std::uint32_t> all{kData};
        all.insert(all.end(), slots.begin(), slots.end());
        cpu.r = {0};
        cpu.sp = kStackTop - 256;
        for(std::size_t i = 0; i < all.size(); ++i) {
            if(i < 4) cpu.r[i] = all[i];
            else (void)memory.write_u32(narval::GuestPtr{cpu.sp + static_cast<std::uint32_t>((i - 4) * 4)}, all[i]);
        }
        narval::ApiInvocation invocation(placement, cpu, memory);
        auto result = narval::format_guest_printf(invocation, narval::GuestPtr{kData}, 1);
        EXPECT_TRUE(result.has_value());
        return result ? result.value() : std::string("<error>");
    }

    // Same arguments, delivered through a va_list pointing at memory.
    std::string run_va(const char* format) {
        write_cstring(kData, format);
        const std::uint32_t area = kData + 0x800;
        // va_list memory starts 8-aligned, so slot parity carries over.
        for(std::size_t i = 0; i < slots.size(); ++i) {
            (void)memory.write_u32(narval::GuestPtr{area + 4 + static_cast<std::uint32_t>(i * 4)}, slots[i]);
        }
        cpu.r = {0};
        narval::ApiInvocation invocation(placement, cpu, memory);
        auto result = narval::format_guest_vprintf(invocation, narval::GuestPtr{kData}, narval::GuestPtr{area + 4});
        EXPECT_TRUE(result.has_value());
        return result ? result.value() : std::string("<error>");
    }

private:
    std::size_t strings_used = 0;
    void write_cstring(std::uint32_t at, const char* s) {
        std::vector<std::byte> bytes(std::strlen(s) + 1);
        std::memcpy(bytes.data(), s, bytes.size());
        (void)memory.write(narval::GuestPtr{at}, bytes);
    }
};

} // namespace

TEST(GuestPrintfTest, PlainConversionsAreNotSwallowedByFlagParsing) {
    // Regression: the flag loop used to rewind onto '%', printing "%%u".
    EXPECT_EQ(Call().i32(42).run("Score: %u"), "Score: 42");
    EXPECT_EQ(Call().i32(static_cast<std::uint32_t>(-7)).run("Highscore: %d"), "Highscore: -7");
    EXPECT_EQ(Call().run("100%%"), "100%");
}

TEST(GuestPrintfTest, IntegerPrecisionWidthAndFlagsMatchFirmware) {
    EXPECT_EQ(Call().i32(5).run("%.2ld"), "05");
    EXPECT_EQ(Call().i32(3).i32(7).run("%02d:%02d"), "03:07");
    EXPECT_EQ(Call().i32(42).run("%-5d|"), "42   |");
    EXPECT_EQ(Call().i32(42).i32(7).run("%+d % d"), "+42  7");
    EXPECT_EQ(Call().i32(255).run("%#x"), "0xff");
    EXPECT_EQ(Call().i32(255).i32(255).i32(5).run("%X %o %b"), "FF 377 101");
    EXPECT_EQ(Call().i32(0xbeef).run("%p"), "0000BEEF");
    EXPECT_EQ(Call().i32(0).run("%.0d|"), "|");
    EXPECT_EQ(Call().i32(0x1ff).run("%hhu"), "255");
}

TEST(GuestPrintfTest, StarWidthAndPrecisionConsumeArguments) {
    EXPECT_EQ(Call().i32(6).i32(42).run("%*d"), "    42");
    EXPECT_EQ(Call().i32(static_cast<std::uint32_t>(-4)).i32(1).run("%*d|"), "1   |");
    EXPECT_EQ(Call().i32(3).str("abcdef").run("%.*s"), "abc");
}

TEST(GuestPrintfTest, SixtyFourBitValuesTakeAnEvenSlot) {
    // r1 holds the int, r2:r3 the long long.
    EXPECT_EQ(Call().i32(1).i64(1234567890123ull).run("%d %llu"), "1 1234567890123");
    // Format in r0, long long skips r1 into r2:r3, the next int goes to the stack.
    EXPECT_EQ(Call().i64(static_cast<std::uint64_t>(-5)).i32(9).run("%lld %d"), "-5 9");
}

TEST(GuestPrintfTest, DoublesTravelInCoreRegistersAndRoundLikeFirmware) {
    EXPECT_EQ(Call().f64(3.14159).run("%.2f"), "3.14");
    EXPECT_EQ(Call().f64(-0.5).run("%f"), "-0.500000");
    EXPECT_EQ(Call().f64(2.5).run("%.0f"), "2");
    EXPECT_EQ(Call().f64(12.0).i32(3).run("%5.1f %d"), " 12.0 3");
    EXPECT_EQ(Call().f64(12345.678).run("%e"), "1.234568e+04");
    // printf_tiny %g keeps trailing zeros: precision counts significant digits.
    EXPECT_EQ(Call().f64(0.0001234).run("%g"), "0.000123400");
}

TEST(GuestPrintfTest, StringsAndCharsPadAndTruncate) {
    EXPECT_EQ(Call().str("hi").str("ab").run("[%5s][%-4s]"), "[   hi][ab  ]");
    EXPECT_EQ(Call().i32('x').run("%3c|"), "  x|");
    EXPECT_EQ(Call().i32(0).run("%s"), "(null)");
}

TEST(GuestPrintfTest, UnknownConversionPrintsItsCharacter) {
    EXPECT_EQ(Call().run("%y"), "y");
}

TEST(GuestPrintfTest, VaListReadsArgumentsFromGuestMemory) {
    EXPECT_EQ(Call().i32(7).i32(9).run_va("%d-%d"), "7-9");
    EXPECT_EQ(Call().i32(1).f64(1.5).run_va("%d %.1f"), "1 1.5");
}
