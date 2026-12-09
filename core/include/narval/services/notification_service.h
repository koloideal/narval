#pragma once

#include <narval/api/api_dispatcher.h>
#include <narval/memory/handle_table.h>

#include <deque>
#include <vector>

namespace narval {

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

class NotificationService {
public:
    Result<void> register_handlers(ApiDispatcher& dispatcher);

    std::uint32_t messages_received() const;

    // Drains one queued effect, or nullopt when idle. Host adapters poll this
    // from their frame/tick loop.
    std::optional<NotificationEffect> poll_effect();

private:
    Result<void> notification_message(ApiInvocation& invocation);

    std::uint32_t messages_received_ = 0;
    std::deque<NotificationEffect> pending_effects_;
};

} // namespace narval
