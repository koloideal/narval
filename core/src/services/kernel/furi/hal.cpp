#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <narval/services/kernel/furi_service.h>

#include <narval/memory/guest_string.h>
#include <narval/services/kernel/guest_printf.h>
#include <utility>
#include <vector>

/** Hal module: gpio, power, serial, speaker, usb, vibro, random, rtc, datetime, version — the furi_hal.c seam. */
#include "furi_internal.h"

namespace narval {
Result<void> FuriService::rtc_get_datetime(ApiInvocation& invocation) {
    auto ptr = arg(invocation, 0);
    if(!ptr) return Result<void>::failure(ptr.error());
    const std::time_t now = std::time(nullptr);
    std::tm tm_value{};
    localtime_r(&now, &tm_value);
    // DateTime (lib/datetime/datetime.h): u8 hour, u8 minute, u8 second,
    // u8 day, u8 month, u16 year, u8 weekday — C layout pads year to offset 6
    // and puts weekday at offset 8: 10 bytes total. Callers may overlay the
    // buffer on saved registers; writing past it corrupts the caller's stack.
    std::array<std::byte, 10> bytes{};
    bytes[0] = static_cast<std::byte>(tm_value.tm_hour);
    bytes[1] = static_cast<std::byte>(tm_value.tm_min);
    bytes[2] = static_cast<std::byte>(tm_value.tm_sec);
    bytes[3] = static_cast<std::byte>(tm_value.tm_mday);
    bytes[4] = static_cast<std::byte>(tm_value.tm_mon + 1);
    const std::uint16_t year = static_cast<std::uint16_t>(tm_value.tm_year + 1900);
    bytes[6] = static_cast<std::byte>(year & 0xff);
    bytes[7] = static_cast<std::byte>((year >> 8) & 0xff);
    bytes[8] = static_cast<std::byte>(tm_value.tm_wday == 0 ? 7 : tm_value.tm_wday);
    auto written = invocation.memory().write(GuestPtr{ptr.value()}, std::span<const std::byte>(bytes.data(), bytes.size()));
    if(!written) return Result<void>::failure(written.error());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::hal_gpio_init(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::hal_gpio_init_simple(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::hal_gpio_write(ApiInvocation& invocation) {
    auto pin = arg(invocation, 0);
    auto level = arg(invocation, 1);
    if(!pin || !level) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "gpio write args"));
    }
    if(peripherals_) {
        peripherals_->gpio_write(invocation.memory(), pin.value(), level.value() != 0);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::hal_gpio_read(ApiInvocation& invocation) {
    auto pin = arg(invocation, 0);
    if(!pin) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "gpio read args"));
    }
    const std::uint32_t level =
        peripherals_ ? peripherals_->gpio_read(invocation.memory(), pin.value()) : 0;
    invocation.set_result_u32(level);
    return Result<void>::success();
}

Result<void> FuriService::hal_serial_control_acquire(ApiInvocation& invocation) {
    // Firmware returns FuriHalSerialHandle* — struct {FuriHalSerialId id;
    // bool in_use} — and UART drivers dereference it directly.
    auto serial_id = arg(invocation, 0);
    if(serial_handle_ptr_ == 0) {
        auto allocation = heap_->allocate(8, 4);
        if(!allocation) {
            invocation.set_result_u32(0);
            return Result<void>::success();
        }
        serial_handle_ptr_ = allocation.value().value;
    }
    // Firmware furi_hal_serial_types_i.h: struct { FuriHalSerialId id; bool
    // in_use; } — the enum is a 1-byte object under -fshort-enums, bool sits
    // at offset 1. A u32 id write spills over in_use, and an in_use write at
    // offset 4 lands outside the object entirely: the guest always read
    // in_use == false and re-acquired a UART it already owned.
    const std::uint32_t id = serial_id ? serial_id.value() : 0;
    const std::vector<std::byte> body{
        static_cast<std::byte>(id & 0xffu),
        std::byte{1},
    };
    (void)invocation.memory().write(GuestPtr{serial_handle_ptr_}, body);
    invocation.set_result_u32(serial_handle_ptr_);
    return Result<void>::success();
}

Result<void> FuriService::hal_serial_control_release(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::hal_serial_init(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::hal_serial_deinit(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::hal_serial_tx(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::hal_speaker_acquire(ApiInvocation& invocation) {
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> FuriService::hal_speaker_release(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::hal_power_enable_otg(ApiInvocation& invocation) {
    // Firmware returns whether the 5v line actually came up. Android cannot
    // control otg power explicitly, but a usb host cable genuinely powers
    // attached boards — the capability exists outside app control. The
    // coherent contract is therefore stateful: enable succeeds and the
    // state reads back as enabled, because the alternative (accept enable,
    // report disabled forever) is an incoherent state machine that wedges
    // apps polling for power-up — blackhat looped on exactly this.
    otg_enabled_ = true;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> FuriService::hal_power_disable_otg(ApiInvocation& invocation) {
    otg_enabled_ = false;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::hal_power_get_battery_percent(ApiInvocation& invocation) {
    invocation.set_result_u32(100);
    return Result<void>::success();
}

Result<void> FuriService::hal_vibro_on(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::hal_light_set(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::hal_random_get(ApiInvocation& invocation) {
    invocation.set_result_u32(static_cast<std::uint32_t>(std::rand()));
    return Result<void>::success();
}

Result<void> FuriService::hal_serial_async_rx_start(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::hal_serial_async_rx(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::hal_serial_async_rx_stop(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::hal_power_is_otg_enabled(ApiInvocation& invocation) {
    invocation.set_result_u32(otg_enabled_ ? 1 : 0);
    return Result<void>::success();
}

Result<void> FuriService::hal_speaker_stop(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::expansion_control(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::hal_usb_set_config(ApiInvocation& invocation) {
    // Firmware signature: furi_hal_usb_set_config(FuriHalUsbInterface* new_if,
    // void* ctx) — arg1 is the app context, NOT an out-pointer (writing it
    // corrupts caller state). usb_process_mode_start() invokes
    // interface->init(&udev, interface, ctx): struct FuriHalUsbInterface has
    // the init function pointer at +0x00. With an empty backend the config
    // swap always "succeeds"; remember the interface for get_config and run
    // the guest init callback so apps store their interface instance.
    auto new_mode = arg(invocation, 0);
    auto ctx = arg(invocation, 1);
    usb_current_config_ = new_mode ? new_mode.value() : 0;
    if(new_mode && new_mode.value() != 0) {
        auto init_ptr = invocation.memory().read_u32(GuestPtr{new_mode.value()});
        // Only call init when it is a plausible guest code pointer in the
        // loaded image — some apps pass imported-variable stubs or unrelated
        // structs whose first word is not a function pointer.
        const bool plausible = init_ptr && init_ptr.value() >= 0x10000000u &&
                               init_ptr.value() < 0x20000000u;
        if(plausible) {
            std::uint32_t udev_ptr = 0;
            // usbd_device[0] is a usbd_driver* whose slots are function
            // pointers the init callback tail-calls (e.g. ldr r3,[dev];
            // ldr r3,[r3,#8]; bx r3). Materialize a small driver table filled
            // with the no-op thunk so every slot is guest-callable.
            auto udev = heap_->allocate(0x80, 4);
            auto drv = heap_->allocate(0x40, 4);
            if(udev && drv) {
                udev_ptr = udev.value().value;
                std::vector<std::byte> udev_body(0x80, std::byte{0});
                std::vector<std::byte> drv_body(0x40, std::byte{0});
                const auto w32 = [](std::vector<std::byte>& b, std::size_t off, std::uint32_t v) {
                    for(int i = 0; i < 4; ++i) b[off + i] = static_cast<std::byte>((v >> (8u * i)) & 0xffu);
                };
                w32(udev_body, 0, drv.value().value);
                for(std::size_t off = 0; off < 0x40; off += 4) w32(drv_body, off, usb_noop_thunk_);
                (void)invocation.memory().write(udev.value(), udev_body);
                (void)invocation.memory().write(drv.value(), drv_body);
            }
            // Firmware blocks the caller on an api_lock until the usb thread
            // has run init — apps rely on their interface object being live
            // right after set_config returns (ccid_test stores callbacks into
            // it immediately). Reproduce the ordering: suspend the calling
            // context on an internal event flag raised by the item's finish
            // hook.
            auto flag = std::make_shared<EventFlagObject>();
            flag->wait_mask = 1;
            const auto flag_handle = handles_->insert(flag);
            GuestWorkItem item;
            item.function = GuestPtr{init_ptr.value()};
            item.args = {udev_ptr, new_mode.value(), ctx ? ctx.value() : 0, 0};
            item.arg_count = 3;
            item.debug_name = "usb-if-init";
            item.finish = [flag](GuestMemory&) { flag->flags |= 1u; };
            work_queue_->push(std::move(item));
            WaitDescriptor wait;
            wait.reason = WaitReason::EventFlag;
            wait.object_handle = flag_handle;
            invocation.request_block(wait, 1);
            return Result<void>::success();
        }
    }
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> FuriService::hal_usb_get_config(ApiInvocation& invocation) {
    invocation.set_result_u32(usb_current_config_);
    return Result<void>::success();
}

Result<void> FuriService::rtc_get_timestamp(ApiInvocation& invocation) {
    invocation.set_result_u32(static_cast<std::uint32_t>(std::time(nullptr)));
    return Result<void>::success();
}

Result<void> FuriService::hal_speaker_is_mine(ApiInvocation& invocation) {
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> FuriService::hal_version_get_name_ptr(ApiInvocation& invocation) {
    // Firmware returns const char* (user-set device name or NULL). Apps
    // strlcpy the result unconditionally, so NULL crashes them.
    if(version_name_ptr_ == 0) {
        auto allocation = heap_->allocate(16, 4);
        if(allocation) {
            version_name_ptr_ = allocation.value().value;
            (void)write_guest_cstring(
                invocation.memory(), GuestPtr{version_name_ptr_}, "Narval", 16);
        }
    }
    invocation.set_result_u32(version_name_ptr_);
    return Result<void>::success();
}

Result<void> FuriService::hal_random_fill_buf(ApiInvocation& invocation) {
    auto ptr = arg(invocation, 0);
    auto size = arg(invocation, 1);
    if(!ptr || !size) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "random fill args"));
    std::vector<std::byte> bytes(size.value(), std::byte{0});
    for(auto& byte : bytes) byte = static_cast<std::byte>(std::rand() & 0xff);
    auto written = invocation.memory().write(GuestPtr{ptr.value()}, std::span<const std::byte>(bytes.data(), bytes.size()));
    if(!written) return Result<void>::failure(written.error());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::datetime_validate_datetime(ApiInvocation& invocation) {
    // lib/datetime/datetime.c truth: bounds-check every field, the struct
    // layout matches datetime_to_timestamp (10 bytes, u16 year at +6).
    auto ptr = arg(invocation, 0);
    if(!ptr) return Result<void>::failure(ptr.error());
    auto raw = invocation.memory().read(GuestPtr{ptr.value()}, 10);
    if(!raw) return Result<void>::failure(raw.error());
    const auto* b = raw.value().data();
    const unsigned hour = static_cast<unsigned>(b[0]);
    const unsigned minute = static_cast<unsigned>(b[1]);
    const unsigned second = static_cast<unsigned>(b[2]);
    const unsigned day = static_cast<unsigned>(b[3]);
    const unsigned month = static_cast<unsigned>(b[4]);
    const unsigned year = static_cast<unsigned>(b[6]) + static_cast<unsigned>(b[7]) * 256u;
    const unsigned weekday = static_cast<unsigned>(b[8]);
    bool invalid = false;
    invalid |= second > 59;
    invalid |= minute > 59;
    invalid |= hour > 23;
    invalid |= year < 2000 || year > 2099;
    invalid |= month == 0 || month > 12;
    invalid |= day == 0 || day > 31;
    invalid |= weekday == 0 || weekday > 7;
    invocation.set_result_u32(invalid ? 0u : 1u);
    return Result<void>::success();
}

Result<void> FuriService::datetime_to_timestamp(ApiInvocation& invocation) {
    // DateTime (lib/datetime/datetime.h): u8 hour, u8 minute, u8 second,
    // u8 day, u8 month, u16 year at offset 6 (aligned), u8 weekday at 8 —
    // 10 bytes.
    auto ptr = arg(invocation, 0);
    if(!ptr) return Result<void>::failure(ptr.error());
    auto raw = invocation.memory().read(GuestPtr{ptr.value()}, 10);
    if(!raw) return Result<void>::failure(raw.error());
    const auto* b = raw.value().data();
    std::tm tm{};
    tm.tm_hour = static_cast<int>(b[0]);
    tm.tm_min = static_cast<int>(b[1]);
    tm.tm_sec = static_cast<int>(b[2]);
    tm.tm_mday = static_cast<int>(b[3]);
    tm.tm_mon = static_cast<int>(b[4]) - 1;
    tm.tm_year = static_cast<int>(b[6]) + static_cast<int>(b[7]) * 256 - 1900;
    invocation.set_result_u32(static_cast<std::uint32_t>(std::mktime(&tm)));
    return Result<void>::success();
}

Result<void> FuriService::datetime_is_leap_year(ApiInvocation& invocation) {
    // lib/datetime/datetime.c: bool datetime_is_leap_year(uint16_t year) —
    // the year is the one and only argument.
    auto year = arg(invocation, 0);
    if(!year) return Result<void>::failure(year.error());
    const std::uint32_t y = year.value();
    const bool leap = ((y % 4 == 0) && (y % 100 != 0)) || (y % 400 == 0);
    invocation.set_result_u32(leap ? 1u : 0u);
    return Result<void>::success();
}

Result<void> FuriService::datetime_get_days_per_month(ApiInvocation& invocation) {
    // lib/datetime/datetime.h truth: uint8_t datetime_get_days_per_month(
    // bool leap_year, uint8_t month) — the leap flag is the FIRST argument,
    // month (1-based) second. The firmware indexes its table unchecked;
    // out-of-range months would read adjacent memory on hardware, so 0 is
    // the safe neutral answer here.
    static constexpr std::uint8_t days_per_month[2][12] = {
        {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31},
        {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31}};
    auto leap_year = arg(invocation, 0);
    auto month = arg(invocation, 1);
    if(!leap_year) return Result<void>::failure(leap_year.error());
    if(!month) return Result<void>::failure(month.error());
    std::uint32_t days = 0;
    if(month.value() >= 1 && month.value() <= 12) {
        days = days_per_month[leap_year.value() != 0 ? 1 : 0][month.value() - 1];
    }
    invocation.set_result_u32(days);
    return Result<void>::success();
}

Result<void> FuriService::datetime_timestamp_to_datetime(ApiInvocation& invocation) {
    auto ts = arg(invocation, 0);
    auto ptr = arg(invocation, 1);
    if(!ts) return Result<void>::failure(ts.error());
    if(!ptr) return Result<void>::failure(ptr.error());
    const std::time_t t = static_cast<std::time_t>(ts.value());
    std::tm tm_value{};
    gmtime_r(&t, &tm_value);
    std::array<std::byte, 10> bytes{};
    bytes[0] = static_cast<std::byte>(tm_value.tm_hour);
    bytes[1] = static_cast<std::byte>(tm_value.tm_min);
    bytes[2] = static_cast<std::byte>(tm_value.tm_sec);
    bytes[3] = static_cast<std::byte>(tm_value.tm_mday);
    bytes[4] = static_cast<std::byte>(tm_value.tm_mon + 1);
    const std::uint16_t year = static_cast<std::uint16_t>(tm_value.tm_year + 1900);
    bytes[6] = static_cast<std::byte>(year & 0xff);
    bytes[7] = static_cast<std::byte>((year >> 8) & 0xff);
    bytes[8] = static_cast<std::byte>(tm_value.tm_wday == 0 ? 7 : tm_value.tm_wday);
    auto written = invocation.memory().write(GuestPtr{ptr.value()}, std::span<const std::byte>(bytes.data(), bytes.size()));
    if(!written) return Result<void>::failure(written.error());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
