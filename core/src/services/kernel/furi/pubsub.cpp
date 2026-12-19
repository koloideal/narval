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

/** Pubsub module: publish/subscribe buses and the power state machine messages — the furi_pubsub.c seam. */
#include "furi_internal.h"

namespace narval {
void FuriService::process_power_api_message(
    const std::vector<std::byte>& message,
    ApiInvocation& invocation) {
    // PowerMessage { u8 type; union { PowerBootMode; PowerInfo*; bool* } @4;
    // FuriApiLock lock @8 } — 12 bytes under -fshort-enums and regular enums
    // alike. Firmware answers api messages in the power thread; Narval answers
    // synchronously at put time so the blocked api_lock_wait always sees the
    // flag already raised.
    if(message.size() < 12) return;
    const auto u32 = [&message](std::size_t off) {
        return static_cast<std::uint32_t>(message[off]) |
            (static_cast<std::uint32_t>(message[off + 1]) << 8u) |
            (static_cast<std::uint32_t>(message[off + 2]) << 16u) |
            (static_cast<std::uint32_t>(message[off + 3]) << 24u);
    };
    const std::uint32_t type = static_cast<std::uint32_t>(message[0]);
    const std::uint32_t param = u32(4);
    const std::uint32_t lock = u32(8);
    if(type == 2 && param != 0) {
        // PowerMessageTypeGetInfo — write a plausible PowerInfo (48 bytes).
        std::vector<std::byte> info(48, std::byte{0});
        const auto w32 = [&info](std::size_t off, std::uint32_t v) {
            for(int i = 0; i < 4; ++i) info[off + i] = static_cast<std::byte>((v >> (8u * i)) & 0xffu);
        };
        const auto wf = [&w32](std::size_t off, float f) {
            std::uint32_t raw = 0;
            std::memcpy(&raw, &f, 4);
            w32(off, raw);
        };
        info[0] = std::byte{1};                       // gauge_is_ok
        info[1] = std::byte{1};                       // is_charging
        wf(12, 4.2f);                                 // voltage_battery_charge_limit
        wf(16, 5.0f);                                 // voltage_charger
        wf(20, 4.05f);                                // voltage_gauge
        wf(24, 5.0f);                                 // voltage_vbus
        w32(28, 1900);                                // capacity_remaining
        w32(32, 2100);                                // capacity_full
        wf(36, 27.0f);                                // temperature_charger
        wf(40, 29.0f);                                // temperature_gauge
        info[44] = std::byte{87};                     // charge %
        info[45] = std::byte{95};                     // health %
        (void)invocation.memory().write(GuestPtr{param}, info);
    } else if((type == 3 || type == 5) && param != 0) {
        // IsBatteryHealthy / SwitchOTG — bool out-params answered "ok".
        const std::vector<std::byte> yes{std::byte{1}};
        (void)invocation.memory().write(GuestPtr{param}, yes);
    }
    if(lock != 0) {
        if(auto flag = handles_->get<EventFlagObject>(lock)) {
            flag->flags |= 0xffffffffu;
        }
    }
}

void FuriService::process_bt_api_message(
    const std::vector<std::byte>& message,
    ApiInvocation& invocation) {
    // BtMessage { FuriApiLock lock @0; BtMessageType type @4 (1 byte under
    // -fshort-enums, padded); BtMessageData data @8; bool* result @12;
    // profile_instance @16 } — bt_i.h. Firmware answers these in the bt
    // service thread; Narval answers synchronously at put time, the same
    // contract the power api messages already use. The one invariant that
    // must never break: the lock is always raised — an unanswered bt api
    // message is a permanent deadlock for the settings-app class, because
    // the client side is compiled into the fap and blocks inside
    // api_lock_wait_unlock_and_free.
    if(message.size() < 12) return;
    const auto u32 = [&message](std::size_t off) {
        return static_cast<std::uint32_t>(message[off]) |
            (static_cast<std::uint32_t>(message[off + 1]) << 8u) |
            (static_cast<std::uint32_t>(message[off + 2]) << 16u) |
            (static_cast<std::uint32_t>(message[off + 3]) << 24u);
    };
    const std::uint32_t lock = u32(0);
    const std::uint32_t type = static_cast<std::uint32_t>(message[4]);
    const std::uint32_t data_ptr = u32(8);
    constexpr std::uint32_t bt_msg_get_settings = 8;
    constexpr std::uint32_t bt_msg_set_settings = 9;
    if(type == bt_msg_get_settings && data_ptr != 0) {
        // BtSettings { bool enabled } — one byte. The honest state of the
        // host subsystem: narval's bt service is operational whenever the
        // runtime runs, so the default is enabled, and SetSettings toggles
        // are honored sessionally exactly like the firmware service honors
        // them within its lifetime.
        const std::vector<std::byte> enabled{bt_enabled_ ? std::byte{1} : std::byte{0}};
        (void)invocation.memory().write(GuestPtr{data_ptr}, enabled);
    } else if(type == bt_msg_set_settings && data_ptr != 0) {
        auto bytes = invocation.memory().read(GuestPtr{data_ptr}, 1);
        if(bytes) {
            bt_enabled_ = static_cast<std::uint8_t>(bytes.value()[0]) != 0;
        }
    }
    if(lock != 0) {
        if(auto flag = handles_->get<EventFlagObject>(lock)) {
            flag->flags |= 0xffffffffu;
        }
    }
}

Result<void> FuriService::pubsub_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<PubSubObject>()));
    return Result<void>::success();
}

Result<void> FuriService::pubsub_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::pubsub_subscribe(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    auto context = arg(invocation, 2);
    if(!handle || !callback || !context) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "pubsub subscribe args"));
    }
    auto pubsub = handles_->get<PubSubObject>(handle.value());
    if(!pubsub) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    PubSubObject::Subscription subscription;
    subscription.callback = callback.value();
    subscription.context = context.value();
    pubsub->subscriptions.push_back(subscription);
    auto subscription_object = std::make_shared<PubSubSubscriptionObject>();
    subscription_object->pubsub_handle = handle.value();
    subscription_object->index = pubsub->subscriptions.size() - 1;
    invocation.set_result_u32(handles_->insert(subscription_object));
    return Result<void>::success();
}

Result<void> FuriService::pubsub_unsubscribe(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto subscription_handle = arg(invocation, 1);
    if(!handle || !subscription_handle) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "pubsub unsubscribe args"));
    }
    auto subscription = handles_->get<PubSubSubscriptionObject>(subscription_handle.value());
    auto pubsub = handles_->get<PubSubObject>(handle.value());
    if(subscription && pubsub && subscription->pubsub_handle == handle.value() &&
        subscription->index < pubsub->subscriptions.size()) {
        pubsub->subscriptions[subscription->index].active = false;
    }
    handles_->remove(subscription_handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void FuriService::publish_to_pubsub(const std::shared_ptr<PubSubObject>& pubsub, std::uint32_t message_ptr) {
    for(const auto& subscription : pubsub->subscriptions) {
        if(!subscription.active || subscription.callback == 0) continue;
        GuestWorkItem item;
        item.function = GuestPtr{subscription.callback};
        item.args = {message_ptr, subscription.context, 0, 0};
        item.arg_count = 2;
        item.debug_name = "pubsub-callback";
        work_queue_->push(std::move(item));
    }
}

Result<void> FuriService::pubsub_publish(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto message_ptr = arg(invocation, 1);
    if(!handle || !message_ptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "pubsub publish args"));
    }
    auto pubsub = handles_->get<PubSubObject>(handle.value());
    if(pubsub && message_ptr.value() != 0) {
        publish_to_pubsub(pubsub, message_ptr.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::power_get_pubsub(ApiInvocation& invocation) {
    if(power_pubsub_handle_ == 0) {
        power_pubsub_handle_ = handles_->insert(std::make_shared<PubSubObject>());
    }
    invocation.set_result_u32(power_pubsub_handle_);
    return Result<void>::success();
}

} // namespace narval
