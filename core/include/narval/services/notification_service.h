#pragma once

#include <narval/api/api_dispatcher.h>
#include <narval/memory/handle_table.h>

namespace narval {

// Notification service: LED/vibration/sound sequences are accepted and
// dropped — the hardware feedback is semantically optional for application
// logic. Messages are decoded far enough to count them for diagnostics.
class NotificationService {
public:
    Result<void> register_handlers(ApiDispatcher& dispatcher);

    std::uint32_t messages_received() const;

private:
    Result<void> notification_message(ApiInvocation& invocation);

    std::uint32_t messages_received_ = 0;
};

} // namespace narval
