#include <narval/services/notification_service.h>

namespace narval {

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

Result<void> NotificationService::notification_message(ApiInvocation& invocation) {
    ++messages_received_;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
