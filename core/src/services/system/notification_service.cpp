#include <narval/services/system/notification_service.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <map>
#include <narval/application/fap_image_loader.h>
#include <narval/memory/guest_heap.h>
#include <narval/services/system/firmware_assets.h>

namespace narval {

namespace {

// notification_messages.h enum values.
constexpr std::uint32_t kTypeVibro = 0;
constexpr std::uint32_t kTypeSoundOn = 1;
constexpr std::uint32_t kTypeSoundOff = 2;
constexpr std::uint32_t kTypeLedRed = 3;
constexpr std::uint32_t kTypeLedGreen = 4;
constexpr std::uint32_t kTypeLedBlue = 5;
constexpr std::uint32_t kTypeLedBlinkStart = 6;
constexpr std::uint32_t kTypeLedBlinkStop = 7;
constexpr std::uint32_t kTypeLedBlinkColor = 8;
constexpr std::uint32_t kTypeDelay = 9;
constexpr std::uint32_t kTypeDoNotReset = 13;

// furi_hal_light.h Light bits.
constexpr std::uint8_t kLightRed = 1 << 0;
constexpr std::uint8_t kLightGreen = 1 << 1;
constexpr std::uint8_t kLightBlue = 1 << 2;

// Sequences longer than this are malformed or adversarial; real firmware
// sequences are a handful of entries.
constexpr std::size_t kMaxSequenceEntries = 256;
constexpr std::uint32_t kMaxTimelineMs = 10000;
// Fallback length for a pulse/note the sequence leaves open at the end.
constexpr std::uint32_t kOpenEndedDurationMs = 150;

} // namespace

Result<void> NotificationService::register_handlers(ApiDispatcher& dispatcher) {
    for(const char* name : {"notification_message", "notification_message_block"}) {
        auto registered = dispatcher.register_handler(name, [this](ApiInvocation& invocation) {
            return notification_message(invocation);
        });
        if(!registered) return registered;
    }
    return dispatcher.register_handler("notification_internal_message", [this](ApiInvocation& invocation) {
        return notification_internal_message(invocation);
    });
}

void NotificationService::set_time_ms(std::uint32_t now_ms) {
    now_ms_ = now_ms;
    apply_due_led_steps();
}

void NotificationService::apply_due_led_steps() {
    while(!led_steps_.empty() && led_steps_.front().at_ms <= now_ms_) {
        const LedStep step = led_steps_.front();
        led_steps_.pop_front();
        switch(step.kind) {
        case LedStep::Kind::Apply:
            for(std::size_t i = 0; i < 3; ++i) led_notification_[i] = step.values[i];
            break;
        case LedStep::Kind::Reset:
            led_notification_ = {};
            blink_active_ = false;
            break;
        case LedStep::Kind::BlinkStart:
            blink_active_ = true;
            blink_mask_ = step.color_mask;
            blink_on_ms_ = step.on_ms;
            blink_period_ms_ = step.period_ms;
            blink_start_ms_ = step.at_ms;
            break;
        case LedStep::Kind::BlinkStop:
            blink_active_ = false;
            break;
        case LedStep::Kind::BlinkColor:
            blink_mask_ = step.color_mask;
            break;
        }
    }
}

LedColor NotificationService::led_color() const {
    if(blink_active_) {
        const bool lit = blink_period_ms_ == 0 ||
            (now_ms_ - blink_start_ms_) % blink_period_ms_ < blink_on_ms_;
        if(!lit) return {};
        return {
            static_cast<std::uint8_t>(blink_mask_ & kLightRed ? 255 : 0),
            static_cast<std::uint8_t>(blink_mask_ & kLightGreen ? 255 : 0),
            static_cast<std::uint8_t>(blink_mask_ & kLightBlue ? 255 : 0)};
    }
    auto channel = [&](std::size_t i) { return led_notification_[i].value_or(led_internal_[i]); };
    return {channel(0), channel(1), channel(2)};
}

Result<void> NotificationService::notification_internal_message(ApiInvocation& invocation) {
    ++messages_received_;
    invocation.set_result_u32(0);
    auto sequence_ptr = invocation.arg32(1);
    if(!sequence_ptr || sequence_ptr.value() == 0) return Result<void>::success();
    // The internal layer is persistent: no timeline, no reset at the end.
    for(std::size_t index = 0; index < kMaxSequenceEntries; ++index) {
        auto message_ptr = invocation.memory().read_u32(
            GuestPtr{sequence_ptr.value() + static_cast<std::uint32_t>(index * 4)});
        if(!message_ptr || message_ptr.value() == 0) break;
        // NotificationMessage.type is a 1-byte short enum at offset 0; the
        // data union sits 4-aligned at +4. A u32 read drags padding bytes
        // into the value — zero-initialized .rodata sequences survive, but
        // stack-built messages misroute (4.2.13).
        auto type_byte = invocation.memory().read(GuestPtr{message_ptr.value()}, 1);
        if(!type_byte) break;
        const std::uint32_t type = static_cast<std::uint32_t>(type_byte.value()[0]);
        if(type < kTypeLedRed || type > kTypeLedBlue) continue;
        auto raw = invocation.memory().read(GuestPtr{message_ptr.value() + 4}, 1);
        if(!raw) break;
        led_internal_[type - kTypeLedRed] = static_cast<std::uint8_t>(raw.value()[0]);
    }
    return Result<void>::success();
}

std::uint32_t NotificationService::messages_received() const {
    return messages_received_;
}

std::optional<NotificationEffect> NotificationService::poll_effect() {
    if(pending_effects_.empty()) return std::nullopt;
    auto effect = std::move(pending_effects_.front());
    pending_effects_.pop_front();
    return effect;
}

Result<void> NotificationService::notification_message(ApiInvocation& invocation) {
    ++messages_received_;
    invocation.set_result_u32(0);

    auto sequence_ptr = invocation.arg32(1);
    if(!sequence_ptr || sequence_ptr.value() == 0) return Result<void>::success();

    NotificationEffect effect;
    std::uint32_t cursor = 0;
    bool vibro_active = false;
    std::uint32_t vibro_start = 0;
    bool sound_active = false;
    float sound_frequency = 0.0f;
    float sound_volume = 0.0f;
    std::uint32_t sound_start = 0;

    // Led bookkeeping mirrors notification_process_notification_message:
    // led_values start at zero, channel messages only stage values, a delay
    // or the sequence end applies all three at once.
    std::vector<LedStep> led_timeline;
    std::array<std::uint8_t, 3> led_values{};
    bool led_active = false;
    bool led_touched = false;
    bool reset_at_end = true;
    auto flush_led = [&] {
        if(!led_active) return;
        LedStep step;
        step.at_ms = cursor;
        step.kind = LedStep::Kind::Apply;
        step.values = led_values;
        led_timeline.push_back(step);
        led_active = false;
    };

    auto close_vibro = [&](std::uint32_t end) {
        if(!vibro_active) return;
        if(end > vibro_start) {
            effect.vibro_pulses.push_back({vibro_start, end - vibro_start});
        }
        vibro_active = false;
    };
    auto close_sound = [&](std::uint32_t end) {
        if(!sound_active) return;
        if(end > sound_start) {
            effect.notes.push_back({sound_frequency, sound_volume, sound_start, end - sound_start});
        }
        sound_active = false;
    };

    for(std::size_t index = 0; index < kMaxSequenceEntries; ++index) {
        auto message_ptr = invocation.memory().read_u32(
            GuestPtr{sequence_ptr.value() + static_cast<std::uint32_t>(index * 4)});
        if(!message_ptr || message_ptr.value() == 0) break;

        auto type_byte = invocation.memory().read(GuestPtr{message_ptr.value()}, 1);
        if(!type_byte) break;
        const std::uint32_t type = static_cast<std::uint32_t>(type_byte.value()[0]);

        switch(type) {
        case kTypeVibro: {
            auto raw = invocation.memory().read(GuestPtr{message_ptr.value() + 4}, 1);
            if(!raw) break;
            const bool on = static_cast<std::uint8_t>(raw.value()[0]) != 0;
            if(on && !vibro_active) {
                vibro_active = true;
                vibro_start = cursor;
            } else if(!on) {
                close_vibro(cursor);
            }
            break;
        }
        case kTypeSoundOn: {
            auto freq_bits = invocation.memory().read_u32(GuestPtr{message_ptr.value() + 4});
            auto volume_bits = invocation.memory().read_u32(GuestPtr{message_ptr.value() + 8});
            if(!freq_bits || !volume_bits) break;
            close_sound(cursor);
            sound_active = true;
            sound_frequency = std::bit_cast<float>(freq_bits.value());
            sound_volume = std::bit_cast<float>(volume_bits.value());
            sound_start = cursor;
            break;
        }
        case kTypeSoundOff:
            close_sound(cursor);
            break;
        case kTypeLedRed:
        case kTypeLedGreen:
        case kTypeLedBlue: {
            auto raw = invocation.memory().read(GuestPtr{message_ptr.value() + 4}, 1);
            if(!raw) break;
            led_values[type - kTypeLedRed] = static_cast<std::uint8_t>(raw.value()[0]);
            led_active = true;
            led_touched = true;
            break;
        }
        case kTypeLedBlinkStart:
        case kTypeLedBlinkColor: {
            // NotificationMessageDataLedBlink: u16 on_time, u16 period, Light color.
            auto timing = invocation.memory().read_u32(GuestPtr{message_ptr.value() + 4});
            auto color = invocation.memory().read(GuestPtr{message_ptr.value() + 8}, 1);
            if(!timing || !color) break;
            LedStep step;
            step.at_ms = cursor;
            step.kind = type == kTypeLedBlinkStart ? LedStep::Kind::BlinkStart : LedStep::Kind::BlinkColor;
            step.on_ms = static_cast<std::uint16_t>(timing.value() & 0xFFFF);
            step.period_ms = static_cast<std::uint16_t>(timing.value() >> 16);
            step.color_mask = static_cast<std::uint8_t>(color.value()[0]);
            led_timeline.push_back(step);
            led_touched = true;
            break;
        }
        case kTypeLedBlinkStop: {
            LedStep step;
            step.at_ms = cursor;
            step.kind = LedStep::Kind::BlinkStop;
            led_timeline.push_back(step);
            led_touched = true;
            break;
        }
        case kTypeDoNotReset:
            reset_at_end = false;
            break;
        case kTypeDelay: {
            flush_led();
            auto length = invocation.memory().read_u32(GuestPtr{message_ptr.value() + 4});
            if(!length) break;
            cursor += length.value();
            if(cursor > kMaxTimelineMs) cursor = kMaxTimelineMs;
            break;
        }
        default:
            // LED, display backlight, force-settings and reset messages carry
            // no vibro/sound payload for the host to execute.
            break;
        }
    }

    flush_led();
    if(led_touched) {
        if(reset_at_end) {
            LedStep step;
            step.at_ms = cursor;
            step.kind = LedStep::Kind::Reset;
            led_timeline.push_back(step);
        }
        const std::uint32_t anchor = std::max(now_ms_, led_busy_until_ms_);
        for(auto step : led_timeline) {
            step.at_ms += anchor;
            led_steps_.push_back(step);
        }
        led_busy_until_ms_ = anchor + cursor;
        // Bound the queue against notification-happy loops.
        while(led_steps_.size() > 512) led_steps_.pop_front();
        apply_due_led_steps();
    }

    // Sequences that leave a channel open-ended get the fallback duration —
    // the firmware hardware likewise keeps the effect going past the sequence
    // end until something else resets it.
    if(vibro_active) {
        close_vibro(cursor > vibro_start ? cursor : vibro_start + kOpenEndedDurationMs);
    }
    if(sound_active) {
        close_sound(cursor > sound_start ? cursor : sound_start + kOpenEndedDurationMs);
    }

    if(!effect.empty()) {
        pending_effects_.push_back(std::move(effect));
        // Do not let a notification-happy app flood the host queue.
        if(pending_effects_.size() > 8) pending_effects_.pop_front();
    }
    return Result<void>::success();
}

Result<void> NotificationService::populate_variables(
    const LoadedFapImage& image,
    GuestMemory& memory,
    GuestHeap& heap) {
    const auto write_bytes = [&memory](GuestPtr at, const std::uint8_t* data, std::size_t size) {
        std::vector<std::byte> bytes(size);
        for(std::size_t i = 0; i < size; ++i) bytes[i] = static_cast<std::byte>(data[i]);
        return memory.write(at, bytes);
    };
    const auto write_u32 = [&memory](GuestPtr at, std::uint32_t value) {
        std::vector<std::byte> bytes(4);
        for(int i = 0; i < 4; ++i) bytes[i] = static_cast<std::byte>((value >> (8u * i)) & 0xffu);
        return memory.write(at, bytes);
    };

    const std::uint8_t* blob = firmware_message_blob();
    // Sequence message records go into the heap once per blob offset — the
    // same shared message (delays, sound_off) is referenced by many sequences.
    std::map<std::uint32_t, std::uint32_t> message_guest_addrs;
    const auto message_guest_addr = [&](std::uint32_t blob_offset) -> std::uint32_t {
        const auto cached = message_guest_addrs.find(blob_offset);
        if(cached != message_guest_addrs.end()) return cached->second;
        auto allocation = heap.allocate(16, 4);
        if(!allocation) return 0;
        const std::uint32_t at = allocation.value().value;
        (void)write_bytes(GuestPtr{at}, blob + blob_offset, 16);
        message_guest_addrs[blob_offset] = at;
        return at;
    };

    for(const auto& placement : image.api_import_plan.placements) {
        if(placement.kind != ApiSymbolKind::Variable) continue;
        const GuestPtr at = placement.resolved_address;
        if(at.value == 0) continue;

        if(const FirmwareMessageData* message = firmware_message_find(placement.name.c_str())) {
            (void)write_bytes(at, blob + message->blob_offset, 16);
            continue;
        }
        if(const FirmwareSequenceData* sequence = firmware_sequence_find(placement.name.c_str())) {
            if(placement.backing_size < (sequence->count + 1) * 4) continue;
            for(std::uint32_t i = 0; i < sequence->count; ++i) {
                const std::uint32_t guest_message = message_guest_addr(sequence->message_offsets[i]);
                if(guest_message == 0) break;
                (void)write_u32(GuestPtr{at.value + i * 4u}, guest_message);
            }
        }
    }
    return Result<void>::success();
}

} // namespace narval
