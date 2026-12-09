#include <narval/services/notification_service.h>

#include <bit>
#include <cstring>

namespace narval {

namespace {

// notification_messages.h enum values.
constexpr std::uint32_t kTypeVibro = 0;
constexpr std::uint32_t kTypeSoundOn = 1;
constexpr std::uint32_t kTypeSoundOff = 2;
constexpr std::uint32_t kTypeDelay = 9;

// Sequences longer than this are malformed or adversarial; real firmware
// sequences are a handful of entries.
constexpr std::size_t kMaxSequenceEntries = 256;
constexpr std::uint32_t kMaxTimelineMs = 10000;
// Fallback length for a pulse/note the sequence leaves open at the end.
constexpr std::uint32_t kOpenEndedDurationMs = 150;

} // namespace

Result<void> NotificationService::register_handlers(ApiDispatcher& dispatcher) {
    for(const char* name : {
            "notification_message",
            "notification_message_block",
            "notification_internal_message"}) {
        auto registered = dispatcher.register_handler(name, [this](ApiInvocation& invocation) {
            return notification_message(invocation);
        });
        if(!registered) return registered;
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

        auto type = invocation.memory().read_u32(GuestPtr{message_ptr.value()});
        if(!type) break;

        switch(type.value()) {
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
        case kTypeDelay: {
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

} // namespace narval
