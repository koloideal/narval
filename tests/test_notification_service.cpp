#include <gtest/gtest.h>

#include <narval/api/api_dispatcher.h>
#include <narval/memory/segmented_guest_memory.h>
#include <narval/services/system/notification_service.h>

namespace {

constexpr std::uint32_t kRed = 3;
constexpr std::uint32_t kGreen = 4;
constexpr std::uint32_t kBlue = 5;
constexpr std::uint32_t kBlinkStart = 6;
constexpr std::uint32_t kBlinkStop = 7;
constexpr std::uint32_t kDelay = 9;
constexpr std::uint32_t kDoNotReset = 13;

// Builds firmware-shaped NotificationMessage structs and NULL-terminated
// sequences in guest memory and calls the registered handlers on them.
struct Fixture {
    narval::SegmentedGuestMemory memory;
    narval::ApiDispatcher dispatcher;
    narval::ApiImportPlacement placement;
    narval::CpuContext cpu;
    narval::NotificationService service;
    std::uint32_t cursor = 0x20000000;

    Fixture() {
        (void)memory.map(
            narval::GuestPtr{0x20000000}, 64 * 1024,
            narval::MemoryPermission::Read | narval::MemoryPermission::Write, "data");
        (void)memory.map(
            narval::GuestPtr{0x30000000}, 4096,
            narval::MemoryPermission::Read | narval::MemoryPermission::Write, "stack");
        cpu.sp = 0x30001000;
        EXPECT_TRUE(service.register_handlers(dispatcher).has_value());
    }

    std::uint32_t message(std::uint32_t type, std::uint32_t data0 = 0, std::uint32_t data1 = 0) {
        const std::uint32_t at = cursor;
        (void)memory.write_u32(narval::GuestPtr{at}, type);
        (void)memory.write_u32(narval::GuestPtr{at + 4}, data0);
        (void)memory.write_u32(narval::GuestPtr{at + 8}, data1);
        cursor += 16;
        return at;
    }

    void send(const char* name, std::initializer_list<std::uint32_t> messages) {
        const std::uint32_t seq = cursor;
        for(std::uint32_t m : messages) {
            (void)memory.write_u32(narval::GuestPtr{cursor}, m);
            cursor += 4;
        }
        (void)memory.write_u32(narval::GuestPtr{cursor}, 0);
        cursor += 4;
        cpu.r = {0};
        cpu.r[0] = 0x1234;
        cpu.r[1] = seq;
        narval::ApiInvocation invocation(placement, cpu, memory);
        const narval::ApiHandler* handler = dispatcher.handler_for(name);
        ASSERT_TRUE(handler != nullptr);
        ASSERT_TRUE((*handler)(invocation).has_value());
    }
};

narval::LedColor rgb(std::uint8_t r, std::uint8_t g, std::uint8_t b) { return {r, g, b}; }

} // namespace

TEST(NotificationLedTest, DarkUntilAnAppDrivesIt) {
    Fixture f;
    EXPECT_EQ(f.service.led_color(), rgb(0, 0, 0));
}

TEST(NotificationLedTest, BlinkSequenceLightsForItsDelayThenResets) {
    Fixture f;
    f.service.set_time_ms(1000);
    // sequence_blink_green_10: green 255, delay 10.
    f.send("notification_message", {f.message(kGreen, 255), f.message(kDelay, 10)});
    EXPECT_EQ(f.service.led_color(), rgb(0, 255, 0));
    f.service.set_time_ms(1009);
    EXPECT_EQ(f.service.led_color(), rgb(0, 255, 0));
    f.service.set_time_ms(1010);
    EXPECT_EQ(f.service.led_color(), rgb(0, 0, 0));
}

TEST(NotificationLedTest, InstantSequenceWithoutDoNotResetLeavesNoTrace) {
    Fixture f;
    f.send("notification_message", {f.message(kRed, 255)});
    EXPECT_EQ(f.service.led_color(), rgb(0, 0, 0));
}

TEST(NotificationLedTest, DoNotResetPersistsUntilAResetSequence) {
    Fixture f;
    // sequence_set_blue_255 then sequence_reset_blue.
    f.send("notification_message", {f.message(kBlue, 255), f.message(kDoNotReset)});
    f.service.set_time_ms(5000);
    EXPECT_EQ(f.service.led_color(), rgb(0, 0, 255));
    f.send("notification_message", {f.message(kBlue, 0)});
    EXPECT_EQ(f.service.led_color(), rgb(0, 0, 0));
}

TEST(NotificationLedTest, StagedChannelsApplyTogetherAndUnsetOnesAreZero) {
    Fixture f;
    f.send("notification_message", {f.message(kGreen, 255), f.message(kDoNotReset)});
    // Firmware led_values start at zero: setting red alone turns green off.
    f.send("notification_message", {f.message(kRed, 128), f.message(kDoNotReset)});
    EXPECT_EQ(f.service.led_color(), rgb(128, 0, 0));
}

TEST(NotificationLedTest, SequencesQueueBehindEachOthersDelays) {
    Fixture f;
    f.send("notification_message", {f.message(kRed, 255), f.message(kDelay, 100)});
    f.send("notification_message", {f.message(kGreen, 255), f.message(kDelay, 100)});
    EXPECT_EQ(f.service.led_color(), rgb(255, 0, 0));
    f.service.set_time_ms(150);
    EXPECT_EQ(f.service.led_color(), rgb(0, 255, 0));
    f.service.set_time_ms(200);
    EXPECT_EQ(f.service.led_color(), rgb(0, 0, 0));
}

TEST(NotificationLedTest, InternalLayerShowsWhenNotificationLayerIsClear) {
    Fixture f;
    f.send("notification_internal_message", {f.message(kRed, 255)});
    EXPECT_EQ(f.service.led_color(), rgb(255, 0, 0));
    f.send("notification_message", {f.message(kGreen, 255), f.message(kDelay, 50)});
    EXPECT_EQ(f.service.led_color(), rgb(0, 255, 0));
    f.service.set_time_ms(50);
    EXPECT_EQ(f.service.led_color(), rgb(255, 0, 0));
}

TEST(NotificationLedTest, HardwareBlinkTogglesByOnTimeAndPeriod) {
    Fixture f;
    // blink_start: on_time 10, period 100, color cyan (green|blue).
    f.send("notification_message", {f.message(kBlinkStart, 10u | (100u << 16), 0x6), f.message(kDoNotReset)});
    EXPECT_EQ(f.service.led_color(), rgb(0, 255, 255));
    f.service.set_time_ms(50);
    EXPECT_EQ(f.service.led_color(), rgb(0, 0, 0));
    f.service.set_time_ms(105);
    EXPECT_EQ(f.service.led_color(), rgb(0, 255, 255));
    f.send("notification_message", {f.message(kBlinkStop)});
    EXPECT_EQ(f.service.led_color(), rgb(0, 0, 0));
}
