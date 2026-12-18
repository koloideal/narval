#pragma once

#include <narval/api/api_dispatcher.h>
#include <narval/memory/handle_table.h>

#include <array>
#include <deque>
#include <optional>
#include <vector>

namespace narval {

class GuestMemory;
class GuestHeap;

// A decoded notification sequence reduced to a vibro/sound effect timeline.
// Firmware sequences are arrays of message pointers (vibro on/off, sound
// frequency+volume, delays); the service walks them in guest memory and
// collapses the timing into pulses the host can execute on real hardware —
// Android vibrator and tone output in practice.
struct NotificationEffect {
    struct Pulse {
        std::uint32_t start_ms = 0;
        std::uint32_t duration_ms = 0;
    };
    struct Note {
        float frequency = 0.0f;
        float volume = 0.0f;
        std::uint32_t start_ms = 0;
        std::uint32_t duration_ms = 0;
    };
    std::vector<Pulse> vibro_pulses;
    std::vector<Note> notes;

    bool empty() const { return vibro_pulses.empty() && notes.empty(); }
};

// Status led color as the hardware shows it right now.
struct LedColor {
    std::uint8_t red = 0;
    std::uint8_t green = 0;
    std::uint8_t blue = 0;

    bool operator==(const LedColor&) const = default;
};

class NotificationService {
public:
    Result<void> register_handlers(ApiDispatcher& dispatcher);

    // Writes firmware-extracted notification content into imported variable
    // backings: message_* get their verbatim 16-byte records, sequence_* get
    // NULL-terminated pointer arrays whose message records live in the heap.
    Result<void> populate_variables(
        const struct LoadedFapImage& image,
        GuestMemory& memory,
        GuestHeap& heap);

    // Virtual clock feed; led timelines are scheduled against it.
    void set_time_ms(std::uint32_t now_ms);

    // The rgb led per firmware notification_app semantics: a persistent
    // internal layer, a notification layer that sequences set and (unless
    // they carry do_not_reset) clear again when they end, and hardware blink
    // overriding both while active.
    LedColor led_color() const;

    std::uint32_t messages_received() const;

    // Drains one queued effect, or nullopt when idle. Host adapters poll this
    // from their frame/tick loop.
    std::optional<NotificationEffect> poll_effect();

private:
    struct LedStep {
        enum class Kind { Apply, Reset, BlinkStart, BlinkStop, BlinkColor };
        std::uint32_t at_ms = 0;
        Kind kind = Kind::Apply;
        std::array<std::uint8_t, 3> values{};
        std::uint8_t color_mask = 0;
        std::uint16_t on_ms = 0;
        std::uint16_t period_ms = 0;
    };

    Result<void> notification_message(ApiInvocation& invocation);
    Result<void> notification_internal_message(ApiInvocation& invocation);
    void apply_due_led_steps();

    std::uint32_t messages_received_ = 0;
    std::deque<NotificationEffect> pending_effects_;

    std::uint32_t now_ms_ = 0;
    // The firmware notification thread runs messages one after another;
    // a new sequence starts when the previous one's delays have elapsed.
    std::uint32_t led_busy_until_ms_ = 0;
    std::deque<LedStep> led_steps_;
    std::array<std::uint8_t, 3> led_internal_{};
    std::array<std::optional<std::uint8_t>, 3> led_notification_{};
    bool blink_active_ = false;
    std::uint8_t blink_mask_ = 0;
    std::uint16_t blink_on_ms_ = 0;
    std::uint16_t blink_period_ms_ = 0;
    std::uint32_t blink_start_ms_ = 0;
};

} // namespace narval
