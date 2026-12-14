#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <narval/services/furi_service.h>

#include <narval/memory/guest_string.h>
#include <narval/services/guest_printf.h>
#include <utility>
#include <vector>

namespace narval {
namespace {

Result<std::uint32_t> arg(ApiInvocation& invocation, std::size_t index) {
    return invocation.arg32(index);
}

Result<void> invalid_timer() {
    return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid timer handle"));
}

} // namespace

FuriService::FuriService(HandleTable& handles, GuestHeap& heap, GuestWorkQueue& work_queue)
    : handles_(&handles), heap_(&heap), work_queue_(&work_queue) {}

Result<void> FuriService::register_handlers(ApiDispatcher& dispatcher) {
    const std::pair<const char*, Result<void> (FuriService::*)(ApiInvocation&)> handlers[] = {
        {"furi_thread_set_priority", &FuriService::accept_noop},
        {"furi_thread_get_priority", &FuriService::return_zero},
        {"furi_hal_rtc_is_flag_set", &FuriService::return_zero},
        {"furi_mutex_alloc", &FuriService::mutex_alloc},
        {"furi_mutex_free", &FuriService::mutex_free},
        {"furi_mutex_acquire", &FuriService::mutex_acquire},
        {"furi_mutex_release", &FuriService::mutex_release},
        {"furi_semaphore_alloc", &FuriService::semaphore_alloc},
        {"furi_semaphore_free", &FuriService::semaphore_free},
        {"furi_semaphore_acquire", &FuriService::semaphore_acquire},
        {"furi_semaphore_release", &FuriService::semaphore_release},
        {"furi_semaphore_get_count", &FuriService::semaphore_get_count},
        {"furi_message_queue_alloc", &FuriService::queue_alloc},
        {"furi_message_queue_free", &FuriService::queue_free},
        {"furi_message_queue_put", &FuriService::queue_put},
        {"furi_message_queue_get", &FuriService::queue_get},
        {"furi_timer_alloc", &FuriService::timer_alloc},
        {"furi_timer_free", &FuriService::timer_free},
        {"furi_timer_start", &FuriService::timer_start},
        {"furi_timer_restart", &FuriService::timer_restart},
        {"furi_timer_stop", &FuriService::timer_stop},
        {"furi_timer_is_running", &FuriService::timer_is_running},
        {"furi_timer_set_thread_priority", &FuriService::timer_set_thread_priority},
        {"furi_string_alloc", &FuriService::string_alloc},
        {"furi_string_free", &FuriService::string_free},
        {"furi_string_alloc_set", &FuriService::string_alloc_set},
        {"furi_string_alloc_set_str", &FuriService::string_alloc_set_str},
        {"furi_string_alloc_printf", &FuriService::string_alloc_printf},
        {"furi_string_alloc_vprintf", &FuriService::string_alloc_vprintf},
        {"furi_string_set", &FuriService::string_set},
        {"furi_string_set_str", &FuriService::string_set_str},
        {"furi_string_set_strn", &FuriService::string_set_strn},
        {"furi_string_set_n", &FuriService::string_set_n},
        {"float_is_equal", &FuriService::float_is_equal},
        {"value_index_uint32", &FuriService::value_index_uint32},
        {"furi_string_push_back", &FuriService::string_push_back},
        {"path_extract_filename", &FuriService::path_extract_filename},
        {"path_extract_dirname", &FuriService::path_extract_dirname},
        {"path_extract_basename", &FuriService::path_extract_basename},
        {"path_extract_extension", &FuriService::path_extract_extension},
        {"furi_string_cat", &FuriService::string_cat},
        {"furi_string_cat_str", &FuriService::string_cat_str},
        {"furi_string_cat_char", &FuriService::string_cat_char},
        {"furi_string_cat_printf", &FuriService::string_cat_printf},
        {"furi_string_cat_vprintf", &FuriService::string_cat_vprintf},
        {"furi_string_printf", &FuriService::string_printf},
        {"furi_string_vprintf", &FuriService::string_vprintf},
        {"furi_string_get_cstr", &FuriService::string_get_cstr},
        {"furi_string_size", &FuriService::string_size},
        {"furi_string_empty", &FuriService::string_empty},
        {"furi_string_clear", &FuriService::string_clear},
        {"furi_string_reset", &FuriService::string_clear},
        {"furi_string_cmp", &FuriService::string_cmp},
        {"furi_string_cmp_str", &FuriService::string_cmp_str},
        {"furi_string_cmpi", &FuriService::string_cmp},
        {"furi_string_cmpi_str", &FuriService::string_cmp_str},
        {"furi_string_equal", &FuriService::string_equal},
        {"furi_string_equal_str", &FuriService::string_equal_str},
        {"furi_string_get_char", &FuriService::string_get_char},
        {"furi_string_start_with_str", &FuriService::string_start_with_str},
        {"furi_string_end_with_str", &FuriService::string_end_with_str},
        {"furi_string_end_withi_str", &FuriService::string_end_with_str},
        {"furi_string_left", &FuriService::string_left},
        {"furi_string_mid", &FuriService::string_mid},
        {"furi_string_right", &FuriService::string_right},
        {"furi_string_trim", &FuriService::string_trim},
        {"furi_thread_alloc", &FuriService::thread_alloc},
        {"furi_thread_alloc_ex", &FuriService::thread_alloc_ex},
        {"furi_thread_free", &FuriService::thread_free},
        {"furi_thread_start", &FuriService::thread_start},
        {"furi_thread_join", &FuriService::thread_join},
        {"furi_thread_get_id", &FuriService::thread_get_id},
        {"furi_thread_set_name", &FuriService::thread_set_name},
        {"furi_thread_get_state", &FuriService::thread_get_state},
        {"furi_thread_flags_set", &FuriService::thread_flags_set},
        {"furi_thread_flags_get", &FuriService::thread_flags_get},
        {"furi_thread_yield", &FuriService::thread_yield},
        {"furi_ms_to_ticks", &FuriService::ms_to_ticks},
        {"furi_hal_rtc_get_datetime", &FuriService::rtc_get_datetime},
        {"furi_hal_gpio_init", &FuriService::hal_gpio_init},
        {"furi_hal_gpio_init_simple", &FuriService::hal_gpio_init_simple},
        {"furi_hal_gpio_write", &FuriService::hal_gpio_write},
        {"furi_hal_gpio_read", &FuriService::hal_gpio_read},
        {"furi_hal_serial_control_acquire", &FuriService::hal_serial_control_acquire},
        {"furi_hal_serial_control_release", &FuriService::hal_serial_control_release},
        {"furi_hal_serial_init", &FuriService::hal_serial_init},
        {"furi_hal_serial_deinit", &FuriService::hal_serial_deinit},
        {"furi_hal_serial_tx", &FuriService::hal_serial_tx},
        {"furi_hal_speaker_acquire", &FuriService::hal_speaker_acquire},
        {"furi_hal_speaker_release", &FuriService::hal_speaker_release},
        {"furi_hal_power_enable_otg", &FuriService::hal_power_enable_otg},
        {"furi_hal_power_disable_otg", &FuriService::hal_power_disable_otg},
        {"furi_hal_power_get_battery_percent", &FuriService::hal_power_get_battery_percent},
        {"furi_hal_vibro_on", &FuriService::hal_vibro_on},
        {"furi_hal_light_set", &FuriService::hal_light_set},
        {"furi_hal_random_get", &FuriService::hal_random_get},
        {"furi_hal_serial_async_rx_start", &FuriService::hal_serial_async_rx_start},
        {"furi_hal_serial_async_rx", &FuriService::hal_serial_async_rx},
        {"furi_hal_serial_async_rx_stop", &FuriService::hal_serial_async_rx_stop},
        {"furi_hal_power_is_otg_enabled", &FuriService::hal_power_is_otg_enabled},
        {"furi_hal_speaker_stop", &FuriService::hal_speaker_stop},
        {"furi_hal_speaker_start", &FuriService::hal_speaker_stop},
        {"expansion_enable", &FuriService::expansion_control},
        {"furi_hal_usb_set_config", &FuriService::hal_usb_set_config},
        {"furi_delay_us", &FuriService::delay_us},
        {"furi_hal_rtc_get_timestamp", &FuriService::rtc_get_timestamp},
        {"furi_hal_speaker_is_mine", &FuriService::hal_speaker_is_mine},
        {"furi_hal_usb_unlock", &FuriService::accept_noop},
        {"furi_hal_usb_lock", &FuriService::accept_noop},
        {"furi_hal_serial_tx_wait_complete", &FuriService::accept_noop},
        {"furi_hal_version_get_name_ptr", &FuriService::hal_version_get_name_ptr},
        {"memmgr_get_free_heap", &FuriService::memmgr_get_free_heap},
        {"memmgr_get_total_heap", &FuriService::memmgr_get_free_heap},
        {"memmgr_get_minimum_free_heap", &FuriService::memmgr_get_free_heap},
        {"furi_hal_spi_acquire", &FuriService::accept_noop},
        {"furi_hal_spi_release", &FuriService::accept_noop},
        {"bt_profile_restore_default", &FuriService::return_one},
        {"bt_profile_start", &FuriService::bt_profile_start},
        {"bt_disconnect", &FuriService::accept_noop},
        {"furi_hal_power_suppress_charge_enter", &FuriService::accept_noop},
        {"furi_hal_power_suppress_charge_exit", &FuriService::accept_noop},
        {"furi_hal_random_fill_buf", &FuriService::hal_random_fill_buf},
        {"furi_hal_usb_get_config", &FuriService::hal_usb_get_config},
        {"furi_hal_usb_enable", &FuriService::return_one},
        {"furi_hal_usb_disable", &FuriService::accept_noop},
        {"expansion_disable", &FuriService::expansion_control},
        {"furi_kernel_get_tick_frequency", &FuriService::kernel_tick_frequency},
        {"furi_thread_set_callback", &FuriService::thread_set_callback},
        {"furi_thread_set_context", &FuriService::thread_set_context},
        {"furi_thread_set_stack_size", &FuriService::thread_set_stack_size},
        {"furi_thread_flags_wait", &FuriService::thread_flags_wait},
        {"furi_stream_buffer_alloc", &FuriService::stream_buffer_alloc},
        {"furi_stream_buffer_free", &FuriService::stream_buffer_free},
        {"furi_stream_buffer_send", &FuriService::stream_buffer_send},
        {"furi_stream_buffer_receive", &FuriService::stream_buffer_receive},
        {"furi_stream_buffer_reset", &FuriService::stream_buffer_reset},
        {"furi_stream_buffer_bytes_available", &FuriService::stream_buffer_bytes_available},
        {"furi_stream_buffer_spaces_available", &FuriService::stream_buffer_spaces_available},
        {"furi_stream_buffer_is_full", &FuriService::stream_buffer_is_full},
        {"furi_stream_buffer_is_empty", &FuriService::stream_buffer_is_empty},
        {"furi_stream_buffer_set_trigger_level", &FuriService::stream_buffer_set_trigger_level},
        {"furi_event_flag_alloc", &FuriService::event_flag_alloc},
        {"furi_event_flag_free", &FuriService::event_flag_free},
        {"furi_event_flag_set", &FuriService::event_flag_set},
        {"furi_event_flag_get", &FuriService::event_flag_get},
        {"furi_event_flag_clear", &FuriService::event_flag_clear},
        {"furi_event_flag_wait", &FuriService::event_flag_wait},
        {"furi_event_loop_timer_alloc", &FuriService::event_loop_timer_alloc},
        {"furi_event_loop_timer_free", &FuriService::timer_free},
        {"furi_event_loop_timer_start", &FuriService::event_loop_timer_start},
        {"furi_event_loop_timer_stop", &FuriService::timer_stop},
        {"furi_event_loop_timer_restart", &FuriService::event_loop_timer_start},
        {"furi_event_loop_timer_is_running", &FuriService::timer_is_running},
        {"furi_message_queue_get_count", &FuriService::queue_get_count},
        {"furi_message_queue_get_space", &FuriService::queue_get_count},
        {"furi_string_reserve", &FuriService::string_reserve},
        {"furi_string_replace_all_str", &FuriService::string_replace_all_str},
        {"furi_record_exists", &FuriService::record_exists},
        {"furi_record_create", &FuriService::record_create},
        {"furi_record_destroy", &FuriService::record_destroy},
        {"furi_thread_set_current_priority", &FuriService::accept_noop},
        {"furi_thread_enumerate", &FuriService::return_zero},
        {"furi_thread_list_alloc", &FuriService::generic_alloc},
        {"furi_thread_list_free", &FuriService::generic_free},
        {"furi_thread_list_size", &FuriService::generic_value},
        {"furi_thread_list_item", &FuriService::return_zero},
        {"furi_event_loop_alloc", &FuriService::generic_alloc},
        {"furi_event_loop_free", &FuriService::generic_free},
        {"furi_event_loop_subscribe_message_queue", &FuriService::accept_noop},
        {"furi_event_loop_unsubscribe", &FuriService::accept_noop},
        {"furi_event_loop_tick", &FuriService::return_zero},
        {"furi_event_loop_pend", &FuriService::return_zero},
        {"furi_event_loop_run", &FuriService::accept_noop},
        {"furi_event_loop_stop", &FuriService::accept_noop},
        {"power_get_pubsub", &FuriService::power_get_pubsub},
        {"furi_delay_until_tick", &FuriService::accept_noop},
        {"furi_string_set_char", &FuriService::string_set_char},
        {"cli_vcp_enable", &FuriService::accept_noop},
        {"cli_vcp_disable", &FuriService::accept_noop},
        {"cli_vcp_is_connected", &FuriService::return_zero},
        {"flipper_application_alloc", &FuriService::generic_alloc},
        {"flipper_application_free", &FuriService::generic_free},
        {"flipper_application_is_plugin", &FuriService::return_zero},
        {"flipper_application_preload", &FuriService::return_zero},
        {"flipper_application_load", &FuriService::return_zero},
        {"plugin_manager_alloc", &FuriService::generic_alloc},
        {"plugin_manager_free", &FuriService::generic_free},
        {"plugin_manager_start", &FuriService::return_zero},
        {"plugin_manager_get_type", &FuriService::return_zero},
        {"ibutton_protocols_alloc", &FuriService::generic_alloc},
        {"ibutton_protocols_free", &FuriService::generic_free},
        {"nfc_device_set_loading_callback", &FuriService::accept_noop},
        {"saved_struct_get_metadata", &FuriService::accept_noop},
        {"path_append", &FuriService::path_append},
        {"path_concat", &FuriService::path_concat},
        {"bit_buffer_alloc", &FuriService::bit_buffer_alloc},
        {"bit_buffer_free", &FuriService::bit_buffer_free},
        {"bit_buffer_reset", &FuriService::bit_buffer_reset},
        {"bit_buffer_clear", &FuriService::bit_buffer_reset},
        {"bit_buffer_get_size_bytes", &FuriService::bit_buffer_get_size},
        {"bit_buffer_get_size", &FuriService::bit_buffer_get_size},
        {"bit_buffer_write_bytes", &FuriService::bit_buffer_write_bytes},
        {"bit_buffer_get_byte", &FuriService::bit_buffer_get_byte},
        {"bit_buffer_set_byte", &FuriService::bit_buffer_append_byte},
        {"bit_buffer_append_byte", &FuriService::bit_buffer_append_byte},
        {"furi_log_set_level", &FuriService::log_set_level},
        {"furi_log_get_level", &FuriService::log_set_level},
        {"__furi_critical_enter", &FuriService::return_zero},
        {"__furi_critical_exit", &FuriService::accept_noop},
        {"furi_thread_get_current_id", &FuriService::pseudo_thread_id},
        {"furi_thread_get_current", &FuriService::pseudo_thread_id},
        {"furi_thread_get_appid", &FuriService::pseudo_thread_id},
        {"furi_thread_set_signal_callback", &FuriService::accept_noop},
        {"datetime_datetime_to_timestamp", &FuriService::datetime_to_timestamp},
        {"datetime_timestamp_to_datetime", &FuriService::datetime_timestamp_to_datetime},
        {"locale_format_date", &FuriService::locale_format_date},
        {"locale_get_time_format", &FuriService::locale_enum},
        {"locale_get_date_format", &FuriService::locale_enum},
        {"locale_get_measurement_unit", &FuriService::locale_enum},
        {"memmgr_heap_get_max_free_block", &FuriService::memmgr_get_free_heap},
        {"memmgr_pool_get_free", &FuriService::memmgr_get_free_heap},
        {"furi_delay_ms", &FuriService::delay_ms},
        {"furi_delay_tick", &FuriService::delay_tick},
        {"furi_kernel_get_tick", &FuriService::kernel_get_tick},
        {"furi_get_tick", &FuriService::kernel_get_tick},
        {"furi_pubsub_alloc", &FuriService::pubsub_alloc},
        {"furi_pubsub_free", &FuriService::pubsub_free},
        {"furi_pubsub_subscribe", &FuriService::pubsub_subscribe},
        {"furi_pubsub_unsubscribe", &FuriService::pubsub_unsubscribe},
        {"furi_pubsub_publish", &FuriService::pubsub_publish},
        {"furi_record_open", &FuriService::record_open},
        {"furi_record_close", &FuriService::record_close},
        {"furi_log_print_format", &FuriService::log_print_format},
        {"dolphin_deed", &FuriService::dolphin_deed},
        {"__furi_crash_implementation", &FuriService::crash_implementation},
    };
    for(const auto& [name, method] : handlers) {
        auto registered = dispatcher.register_handler(name, [this, method](ApiInvocation& invocation) {
            return (this->*method)(invocation);
        });
        if(!registered) return registered;
    }
    // Synthetic thunk for materialized usbd_device driver tables:
    // interface->init() callbacks tail-call dev->driver->fn (field reads from
    // firmware-internal structs), so the slot must be a guest-executable
    // address that routes back to a harmless host handler.
    usb_noop_thunk_ = dispatcher.register_synthetic_thunk(
        "usb_driver_noop", [this](ApiInvocation& i) { return accept_noop(i); }).value;
    return Result<void>::success();
}

void FuriService::advance_ticks(std::uint32_t ticks) {
    current_tick_ += ticks;
}

std::uint32_t FuriService::current_tick() const {
    return current_tick_;
}

std::vector<FuriTimerExpiry> FuriService::collect_expired_timers() {
    std::vector<FuriTimerExpiry> expired;
    handles_->for_each<TimerObject>([&](std::uint32_t handle, std::shared_ptr<TimerObject> timer) {
        if(!timer->running) return;
        if(static_cast<std::int32_t>(current_tick_ - timer->expire_tick) < 0) return;

        expired.push_back(FuriTimerExpiry{timer->callback, timer->context, handle});
        if(timer->type == 1 && timer->ticks != 0) {
            timer->expire_tick += timer->ticks;
            if(static_cast<std::int32_t>(current_tick_ - timer->expire_tick) >= 0) {
                timer->expire_tick = current_tick_ + timer->ticks;
            }
        } else {
            timer->running = false;
        }
    });
    return expired;
}

Result<void> FuriService::accept_noop(ApiInvocation& invocation) {
    // Advisory operations the runtime accepts without modeling: thread
    // priorities are scheduling hints in a single-app cooperative runtime.
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::return_zero(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::return_one(ApiInvocation& invocation) {
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> FuriService::mutex_alloc(ApiInvocation& invocation) {
    auto type = arg(invocation, 0);
    if(!type) return Result<void>::failure(type.error());
    auto object = std::make_shared<MutexObject>();
    object->type = type.value();
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> FuriService::mutex_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::mutex_acquire(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto mutex = handles_->get<MutexObject>(handle.value());
    const std::uint32_t caller_key = invocation.cpu().sp & ~0xfffu;
    if(mutex == nullptr) {
        invocation.set_result_u32(status_parameter);
    } else if(mutex->locked && mutex->type == 1 && mutex->owner_key == caller_key) {
        mutex->recursion += 1;
        invocation.set_result_u32(status_ok);
    } else if(mutex->locked) {
        auto timeout = arg(invocation, 1);
        if(timeout && timeout.value() == 0) {
            invocation.set_result_u32(status_timeout);
        } else {
            WaitDescriptor wait;
            wait.reason = WaitReason::MutexLocked;
            wait.object_handle = handle.value();
            if(timeout && timeout.value() != wait_forever) {
                wait.wake_tick = current_tick_ + timeout.value();
            }
            mutex->waiters += 1;
            invocation.request_block(wait, status_timeout);
        }
    } else {
        mutex->locked = true;
        mutex->owner_key = caller_key;
        mutex->recursion = 0;
        invocation.set_result_u32(status_ok);
    }
    return Result<void>::success();
}

Result<void> FuriService::mutex_release(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto mutex = handles_->get<MutexObject>(handle.value());
    if(mutex == nullptr) {
        invocation.set_result_u32(status_parameter);
    } else if(mutex->locked && mutex->recursion > 0) {
        mutex->recursion -= 1;
        invocation.set_result_u32(status_ok);
    } else {
        if(mutex->waiters > 0) {
            mutex->handoff = true;
        } else {
            mutex->locked = false;
            mutex->owner_key = 0;
        }
        invocation.set_result_u32(status_ok);
    }
    return Result<void>::success();
}

Result<void> FuriService::semaphore_alloc(ApiInvocation& invocation) {
    // Firmware: furi_semaphore_alloc(max_count, initial_count).
    auto max_count = arg(invocation, 0);
    auto initial = arg(invocation, 1);
    if(!max_count || !initial) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "semaphore alloc args"));
    auto object = std::make_shared<SemaphoreObject>();
    object->max_count = max_count.value();
    object->count = std::min(initial.value(), max_count.value());
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> FuriService::semaphore_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::semaphore_acquire(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto semaphore = handles_->get<SemaphoreObject>(handle.value());
    if(semaphore == nullptr) {
        invocation.set_result_u32(status_parameter);
    } else if(semaphore->count > 0) {
        semaphore->count -= 1;
        invocation.set_result_u32(status_ok);
    } else {
        auto timeout = arg(invocation, 1);
        if(timeout && timeout.value() == 0) {
            invocation.set_result_u32(status_timeout);
        } else {
            WaitDescriptor wait;
            wait.reason = WaitReason::SemaphoreUnavailable;
            wait.object_handle = handle.value();
            if(timeout && timeout.value() != wait_forever) {
                wait.wake_tick = current_tick_ + timeout.value();
            }
            invocation.request_block(wait, status_timeout);
        }
    }
    return Result<void>::success();
}

Result<void> FuriService::semaphore_release(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto semaphore = handles_->get<SemaphoreObject>(handle.value());
    if(semaphore == nullptr) {
        invocation.set_result_u32(status_parameter);
    } else {
        // Firmware semantics: release beyond max_count is an error in the
        // debug build and a silent saturation in release — saturating keeps
        // misbehaving guests alive without corrupting the count.
        if(semaphore->count < semaphore->max_count) {
            semaphore->count += 1;
        }
        invocation.set_result_u32(status_ok);
    }
    return Result<void>::success();
}

Result<void> FuriService::semaphore_get_count(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto semaphore = handles_->get<SemaphoreObject>(handle.value());
    invocation.set_result_u32(semaphore == nullptr ? 0 : semaphore->count);
    return Result<void>::success();
}

Result<void> FuriService::queue_alloc(ApiInvocation& invocation) {
    auto count = arg(invocation, 0);
    if(!count) return Result<void>::failure(count.error());
    auto size = arg(invocation, 1);
    if(!size) return Result<void>::failure(size.error());
    if(count.value() == 0 || size.value() == 0 || size.value() > 4096) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto object = std::make_shared<MessageQueueObject>();
    object->capacity = count.value();
    object->message_size = size.value();
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> FuriService::queue_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::queue_put(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto message_ptr = arg(invocation, 1);
    if(!message_ptr) return Result<void>::failure(message_ptr.error());
    auto queue = handles_->get<MessageQueueObject>(handle.value());
    if(queue == nullptr) {
        invocation.set_result_u32(status_parameter);
        return Result<void>::success();
    }
    if(queue->messages.size() >= queue->capacity) {
        auto timeout = arg(invocation, 2);
        if(!timeout || timeout.value() == 0) {
            invocation.set_result_u32(status_timeout);
            return Result<void>::success();
        }
        WaitDescriptor wait;
        wait.reason = WaitReason::MessageQueueFull;
        wait.object_handle = handle.value();
        if(timeout.value() != wait_forever) {
            wait.wake_tick = current_tick_ + timeout.value();
        }
        invocation.request_block(wait, status_timeout);
        return Result<void>::success();
    }
    auto bytes = invocation.memory().read(GuestPtr{message_ptr.value()}, queue->message_size);
    if(!bytes) return Result<void>::failure(bytes.error());
    queue->messages.push_back(std::move(bytes.value()));
    while(queue->power_api && !queue->messages.empty()) {
        auto message = std::move(queue->messages.front());
        queue->messages.pop_front();
        process_power_api_message(message, invocation);
    }
    invocation.set_result_u32(status_ok);
    return Result<void>::success();
}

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

Result<void> FuriService::queue_get(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto message_ptr = arg(invocation, 1);
    if(!message_ptr) return Result<void>::failure(message_ptr.error());
    auto queue = handles_->get<MessageQueueObject>(handle.value());
    if(queue == nullptr) {
        invocation.set_result_u32(status_parameter);
        return Result<void>::success();
    }
    if(queue->messages.empty()) {
        auto timeout = arg(invocation, 2);
        if(!timeout || timeout.value() == 0) {
            invocation.set_result_u32(status_timeout);
            return Result<void>::success();
        }
        WaitDescriptor wait;
        wait.reason = WaitReason::MessageQueueEmpty;
        wait.object_handle = handle.value();
        if(timeout.value() != wait_forever) {
            wait.wake_tick = current_tick_ + timeout.value();
        }
        invocation.request_block(wait, status_timeout);
        return Result<void>::success();
    }
    auto written = invocation.memory().write(GuestPtr{message_ptr.value()}, queue->messages.front());
    if(!written) return written;
    queue->messages.pop_front();
    invocation.set_result_u32(status_ok);
    return Result<void>::success();
}

Result<void> FuriService::delay_ms(ApiInvocation& invocation) {
    auto milliseconds = arg(invocation, 0);
    if(!milliseconds) return Result<void>::failure(milliseconds.error());
    if(milliseconds.value() == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    WaitDescriptor wait;
    wait.reason = WaitReason::Delay;
    wait.wake_tick = current_tick_ + milliseconds.value();
    invocation.request_block(wait, 0);
    return Result<void>::success();
}

Result<void> FuriService::delay_tick(ApiInvocation& invocation) {
    auto ticks = arg(invocation, 0);
    if(!ticks) return Result<void>::failure(ticks.error());
    if(ticks.value() == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    WaitDescriptor wait;
    wait.reason = WaitReason::Delay;
    wait.wake_tick = current_tick_ + ticks.value();
    invocation.request_block(wait, 0);
    return Result<void>::success();
}

Result<void> FuriService::kernel_get_tick(ApiInvocation& invocation) {
    invocation.set_result_u64(current_tick_);
    return Result<void>::success();
}

std::optional<std::uint32_t> FuriService::try_satisfy_wait(
    const WaitDescriptor& wait,
    const CpuContext& captured_context,
    GuestMemory& memory) {
    const bool timed_out = wait.wake_tick.has_value() &&
        static_cast<std::int32_t>(current_tick_ - *wait.wake_tick) >= 0;

    switch(wait.reason) {
    case WaitReason::Delay:
        if(timed_out) return status_ok;
        return std::nullopt;

    case WaitReason::MessageQueueEmpty: {
        auto queue = handles_->get<MessageQueueObject>(wait.object_handle);
        if(queue == nullptr) return status_timeout;
        if(!queue->messages.empty()) {
            const GuestPtr out_ptr{captured_context.r[1]};
            auto written = memory.write(out_ptr, queue->messages.front());
            if(!written) return status_timeout;
            queue->messages.pop_front();
            return status_ok;
        }
        if(timed_out) return status_timeout;
        return std::nullopt;
    }

    case WaitReason::MessageQueueFull: {
        auto queue = handles_->get<MessageQueueObject>(wait.object_handle);
        if(queue == nullptr) return status_timeout;
        if(queue->messages.size() < queue->capacity) {
            const GuestPtr in_ptr{captured_context.r[1]};
            auto bytes = memory.read(in_ptr, queue->message_size);
            if(!bytes) return status_timeout;
            queue->messages.push_back(std::move(bytes.value()));
            return status_ok;
        }
        if(timed_out) return status_timeout;
        return std::nullopt;
    }

    case WaitReason::MutexLocked: {
        auto mutex = handles_->get<MutexObject>(wait.object_handle);
        if(mutex == nullptr) return status_timeout;
        if(mutex->handoff || !mutex->locked) {
            mutex->handoff = false;
            mutex->locked = true;
            mutex->owner_key = captured_context.sp & ~0xfffu;
            mutex->recursion = 0;
            mutex->waiters = mutex->waiters > 0 ? mutex->waiters - 1 : 0;
            return status_ok;
        }
        if(timed_out) {
            mutex->waiters = mutex->waiters > 0 ? mutex->waiters - 1 : 0;
            return status_timeout;
        }
        return std::nullopt;
    }

    case WaitReason::SemaphoreUnavailable: {
        auto semaphore = handles_->get<SemaphoreObject>(wait.object_handle);
        if(semaphore == nullptr) return status_timeout;
        if(semaphore->count > 0) {
            semaphore->count -= 1;
            return status_ok;
        }
        if(timed_out) return status_timeout;
        return std::nullopt;
    }

    case WaitReason::ThreadJoin: {
        auto thread = handles_->get<ThreadObject>(wait.object_handle);
        if(thread == nullptr || thread->finished) return status_ok;
        return std::nullopt;
    }

    case WaitReason::StreamReceive: {
        auto stream = handles_->get<StreamBufferObject>(wait.object_handle);
        if(stream == nullptr) return static_cast<std::uint32_t>(0);
        if(stream->length < stream->trigger_level) {
            // furi_stream_buffer_receive returns a byte count, not an error:
            // timeout means 0 bytes were delivered (c5_lab treated -2 as a
            // huge unsigned length and scanned past its stack buffer).
            if(timed_out) return static_cast<std::uint32_t>(0);
            return std::nullopt;
        }
        // Re-run the receive inline using the captured argument registers:
        // r1 holds the destination pointer, r2 the requested length.
        const std::uint32_t data_ptr = captured_context.r[1];
        const std::uint32_t length = captured_context.r[2];
        const std::size_t capacity = stream->buffer.size();
        const std::size_t to_copy = std::min<std::size_t>(stream->length, length);
        std::vector<std::byte> out(to_copy, std::byte{0});
        for(std::size_t i = 0; i < to_copy; ++i) {
            out[i] = static_cast<std::byte>(stream->buffer[stream->read_pos]);
            stream->read_pos = (stream->read_pos + 1) % capacity;
        }
        stream->length -= to_copy;
        if(to_copy > 0) {
            if(memory.write(GuestPtr{data_ptr}, std::span<const std::byte>(out.data(), out.size())).has_value() == false) {
                return static_cast<std::uint32_t>(0);
            }
        }
        return static_cast<std::uint32_t>(to_copy);
    }

    case WaitReason::ViewDispatcherRun:
        if(timed_out) return status_timeout;
        return std::nullopt;

    case WaitReason::EventFlag: {
        auto object = handles_->get<EventFlagObject>(wait.object_handle);
        if(object == nullptr) return status_timeout;
        const bool wait_all = (object->wait_options & 0x2u) != 0;
        const bool matched = wait_all
            ? (object->flags & object->wait_mask) == object->wait_mask
            : (object->flags & object->wait_mask) != 0;
        if(matched) {
            const std::uint32_t result = object->flags & object->wait_mask;
            if((object->wait_options & 0x4u) == 0) object->flags &= ~object->wait_mask;
            return result;
        }
        if(timed_out) return status_timeout;
        return std::nullopt;
    }
    }
    return std::nullopt;
}

Result<void> FuriService::timer_alloc(ApiInvocation& invocation) {
    auto callback = arg(invocation, 0);
    if(!callback) return Result<void>::failure(callback.error());
    auto type = arg(invocation, 1);
    if(!type) return Result<void>::failure(type.error());
    auto context = arg(invocation, 2);
    if(!context) return Result<void>::failure(context.error());
    auto object = std::make_shared<TimerObject>();
    object->callback = callback.value();
    object->type = type.value();
    object->context = context.value();
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> FuriService::timer_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::timer_start(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto ticks = arg(invocation, 1);
    if(!ticks) return Result<void>::failure(ticks.error());
    auto timer = handles_->get<TimerObject>(handle.value());
    if(timer == nullptr) return invalid_timer();
    timer->ticks = ticks.value();
    timer->expire_tick = current_tick_ + ticks.value();
    timer->running = true;
    invocation.set_result_u32(status_ok);
    return Result<void>::success();
}

Result<void> FuriService::timer_restart(ApiInvocation& invocation) {
    return timer_start(invocation);
}

Result<void> FuriService::timer_stop(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto timer = handles_->get<TimerObject>(handle.value());
    if(timer == nullptr) return invalid_timer();
    timer->running = false;
    invocation.set_result_u32(status_ok);
    return Result<void>::success();
}

Result<void> FuriService::timer_is_running(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto timer = handles_->get<TimerObject>(handle.value());
    invocation.set_result_u32(timer != nullptr && timer->running ? 1u : 0u);
    return Result<void>::success();
}

Result<void> FuriService::timer_set_thread_priority(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::record_open(ApiInvocation& invocation) {
    auto name_ptr = arg(invocation, 0);
    if(!name_ptr) return Result<void>::failure(name_ptr.error());
    auto name = read_guest_cstring(invocation.memory(), GuestPtr{name_ptr.value()});
    if(!name) return Result<void>::failure(name.error());
    if(std::getenv("NARVAL_TRACE_API") != nullptr) {
        std::fprintf(stderr, "[api] furi_record_open name=\"%s\"\n", name.value().c_str());
    }
    // input_events is the firmware input service broadcast channel: every
    // open yields the same shared pubsub so host key injection reaches all
    // subscribers regardless of when they opened the record.
    if(name.value() == "input_events") {
        if(input_pubsub_handle_ == 0) {
            input_pubsub_handle_ = handles_->insert(std::make_shared<PubSubObject>());
        }
        invocation.set_result_u32(input_pubsub_handle_);
        return Result<void>::success();
    }
    if(name.value() == "power") {
        // Firmware-internal apps (settings suite) dereference the Power record:
        // struct Power { ViewHolder*; FuriPubSub* event_pubsub; FuriEventLoop*;
        // FuriMessageQueue* message_queue; ... }. message_queue at +0xc carries
        // PowerMessage requests the host power service must answer.
        if(power_record_ptr_ == 0) {
            if(power_pubsub_handle_ == 0) {
                power_pubsub_handle_ = handles_->insert(std::make_shared<PubSubObject>());
            }
            auto queue = std::make_shared<MessageQueueObject>();
            queue->capacity = 8;
            queue->message_size = 12;
            queue->power_api = true;
            const std::uint32_t queue_handle = handles_->insert(queue);
            const std::uint32_t event_loop_handle = handles_->insert(std::make_shared<GenericObject>());
            auto allocation = heap_->allocate(64, 4);
            if(allocation) {
                power_record_ptr_ = allocation.value().value;
                std::vector<std::byte> body(16, std::byte{0});
                for(int i = 0; i < 4; ++i) {
                    body[4 + i] = static_cast<std::byte>((power_pubsub_handle_ >> (8u * i)) & 0xffu);
                    body[8 + i] = static_cast<std::byte>((event_loop_handle >> (8u * i)) & 0xffu);
                    body[12 + i] = static_cast<std::byte>((queue_handle >> (8u * i)) & 0xffu);
                }
                (void)invocation.memory().write(GuestPtr{power_record_ptr_}, body);
            }
        }
        invocation.set_result_u32(power_record_ptr_);
        return Result<void>::success();
    }
    if(name.value() == "notification") {
        // Firmware-internal apps dereference the record: struct NotificationApp
        // {queue, event_record, display_timer, display layer, led[3],
        // display_led_lock, NotificationSettings settings}. Settings carry
        // brightness/volume floats apps read to save-and-restore levels
        // (doom reads speaker_volume via vldr). Materialize with sane
        // firmware defaults; queue/pubsub/timer slots point at zeroed blocks
        // so any incidental dereference stays mapped.
        if(notification_record_ptr_ == 0) {
            auto record = heap_->allocate(0x58, 4);
            auto filler = heap_->allocate(0x40, 4);
            if(!record || !filler) {
                invocation.set_result_u32(0);
                return Result<void>::success();
            }
            notification_record_ptr_ = record.value().value;
            const auto put = [&](std::uint32_t off, std::uint32_t v) {
                const std::vector<std::byte> word{
                    static_cast<std::byte>(v & 0xffu),
                    static_cast<std::byte>((v >> 8u) & 0xffu),
                    static_cast<std::byte>((v >> 16u) & 0xffu),
                    static_cast<std::byte>((v >> 24u) & 0xffu)};
                (void)invocation.memory().write(
                    GuestPtr{notification_record_ptr_ + off}, word);
            };
            const std::uint32_t filler_ptr = filler.value().value;
            if(notification_pubsub_handle_ == 0) {
                notification_pubsub_handle_ = handles_->insert(std::make_shared<PubSubObject>());
            }
            put(0x00, filler_ptr); // queue
            put(0x04, notification_pubsub_handle_); // event_record pubsub
            put(0x08, filler_ptr); // display_timer
            const std::uint32_t one_f = 0x3f800000u; // 1.0f
            // NotificationSettings {version u8, display_brightness f,
            // led_brightness f, speaker_volume f, display_off_delay_ms u32,
            // contrast i8, vibro_on bool} at +0x40 in current firmware.
            put(0x40, 0x02);
            put(0x44, one_f);
            put(0x48, one_f);
            put(0x4c, one_f);
            put(0x50, 30000);
            put(0x54, 0x100); // contrast i8 = 0, vibro_on = true
            // Older firmware revisions put speaker_volume lower in the
            // struct; +0x34 is the observed read site (doom). Keep it a
            // plausible float instead of a zero.
            put(0x34, one_f);
        }
        invocation.set_result_u32(notification_record_ptr_);
        return Result<void>::success();
    }
    if(name.value() == "desktop") {
        // Firmware-internal settings apps dereference the record as
        // struct Desktop. Materialize a generously sized block whose every
        // u32 slot points at a shared zeroed filler region, so any pointer
        // field read lands in mapped memory instead of faulting on null.
        if(desktop_record_ptr_ == 0) {
            auto record = heap_->allocate(0x400, 4);
            auto filler = heap_->allocate(0x200, 4);
            if(record && filler) {
                desktop_record_ptr_ = record.value().value;
                const std::uint32_t filler_ptr = filler.value().value;
                std::vector<std::byte> body(0x400, std::byte{0});
                for(std::uint32_t off = 0; off < 0x400; off += 4) {
                    for(int i = 0; i < 4; ++i) {
                        body[off + i] = static_cast<std::byte>((filler_ptr >> (8u * i)) & 0xffu);
                    }
                }
                (void)invocation.memory().write(GuestPtr{desktop_record_ptr_}, body);
            }
        }
        invocation.set_result_u32(desktop_record_ptr_);
        return Result<void>::success();
    }
    if(name.value() == "bt") {
        // struct Bt (bt_i.h): firmware-internal settings apps read
        // bt->message_queue at +0x18 and do request/response puts+gets on it.
        // Materialize with a real MessageQueueObject: puts succeed, the
        // response wait blocks idle — matching a firmware without the bt
        // stack running.
        if(bt_record_ptr_ == 0) {
            auto queue = std::make_shared<MessageQueueObject>();
            queue->capacity = 8;
            queue->message_size = 24;
            const std::uint32_t queue_handle = handles_->insert(queue);
            auto record = heap_->allocate(0x60, 4);
            if(record) {
                bt_record_ptr_ = record.value().value;
                std::vector<std::byte> body(0x60, std::byte{0});
                for(int i = 0; i < 4; ++i) {
                    body[0x18 + i] = static_cast<std::byte>((queue_handle >> (8u * i)) & 0xffu);
                }
                (void)invocation.memory().write(GuestPtr{bt_record_ptr_}, body);
            }
        }
        invocation.set_result_u32(bt_record_ptr_);
        return Result<void>::success();
    }
    auto guest_record = guest_records_.find(name.value());
    if(guest_record != guest_records_.end()) {
        // Firmware returns the data pointer registered by furi_record_create;
        // apps that publish a record dereference it as their own struct.
        invocation.set_result_u32(guest_record->second);
        return Result<void>::success();
    }
    auto object = std::make_shared<RecordObject>();
    object->name = name.value();
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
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

void FuriService::publish_input_event(InputKey key, InputType type) {
    if(input_pubsub_handle_ == 0) return;
    auto pubsub = handles_->get<PubSubObject>(input_pubsub_handle_);
    if(!pubsub) return;
    // InputEvent layout with -fshort-enums: u32 sequence @0, u8 key @4, u8
    // type @5, padded to 8 — identical to the gui viewport event payload.
    std::vector<std::byte> payload(8, std::byte{0});
    const std::uint32_t sequence = input_sequence_++;
    for(std::size_t i = 0; i < 4; ++i) {
        payload[i] = static_cast<std::byte>((sequence >> (i * 8u)) & 0xffu);
    }
    payload[4] = static_cast<std::byte>(static_cast<std::uint32_t>(key) & 0xffu);
    payload[5] = static_cast<std::byte>(static_cast<std::uint32_t>(type) & 0xffu);
    for(const auto& subscription : pubsub->subscriptions) {
        if(!subscription.active || subscription.callback == 0) continue;
        GuestWorkItem item;
        item.function = GuestPtr{subscription.callback};
        item.args = {GuestWorkItem::payload_arg_marker, subscription.context, 0, 0};
        item.arg_count = 2;
        item.stack_payload = payload;
        item.debug_name = "input-pubsub";
        work_queue_->push(std::move(item));
    }
}

Result<void> FuriService::record_close(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::log_print_format(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::dolphin_deed(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}


Result<void> FuriService::crash_implementation(ApiInvocation& invocation) {
    auto message_ptr = arg(invocation, 0);
    std::string detail;
    if(message_ptr && message_ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{message_ptr.value()});
        if(text) detail = ": " + text.value();
    }
    return Result<void>::failure(Error::make(
        ErrorCode::IoFailure,
        "guest triggered furi crash" + detail));
}


Result<std::shared_ptr<FuriService::StringObject>> FuriService::string_from(ApiInvocation& invocation, std::size_t index) {
    auto handle = arg(invocation, index);
    if(!handle) return Result<std::shared_ptr<StringObject>>::failure(handle.error());
    auto object = handles_->get<StringObject>(handle.value());
    if(object == nullptr) {
        return Result<std::shared_ptr<StringObject>>::failure(Error::make(
            ErrorCode::InvalidArgument, "invalid furi string handle"));
    }
    return Result<std::shared_ptr<StringObject>>::success(object);
}

Result<std::string> FuriService::read_string_object(std::uint32_t handle, GuestMemory& memory) {
    auto object = handles_->get<StringObject>(handle);
    if(object == nullptr) {
        return Result<std::string>::failure(Error::make(ErrorCode::InvalidArgument, "invalid furi string handle"));
    }
    if(object->size == 0) return Result<std::string>::success(std::string{});
    auto bytes = memory.read(GuestPtr{object->data}, object->size);
    if(!bytes) return Result<std::string>::failure(bytes.error());
    return Result<std::string>::success(std::string(
        reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()));
}

Result<void> FuriService::write_string_object(std::uint32_t handle, const std::string& value, GuestMemory& memory) {
    auto object = handles_->get<StringObject>(handle);
    if(object == nullptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid furi string handle"));
    }
    const std::uint32_t needed = static_cast<std::uint32_t>(value.size()) + 1;
    if(object->capacity < needed) {
        if(object->data != 0) (void)heap_->free(GuestPtr{object->data});
        std::uint32_t capacity = 16;
        while(capacity < needed) capacity *= 2;
        auto allocation = heap_->allocate(capacity, 4);
        if(!allocation) return Result<void>::failure(allocation.error());
        object->data = allocation.value().value;
        object->capacity = capacity;
    }
    std::vector<std::byte> bytes(value.size() + 1);
    for(std::size_t i = 0; i < value.size(); ++i) bytes[i] = static_cast<std::byte>(value[i]);
    bytes[value.size()] = std::byte{0};
    auto written = memory.write(GuestPtr{object->data}, bytes);
    if(!written) return written;
    object->size = static_cast<std::uint32_t>(value.size());
    return Result<void>::success();
}

Result<void> FuriService::string_alloc(ApiInvocation& invocation) {
    auto object = std::make_shared<StringObject>();
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> FuriService::string_free(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    if(object.value()->data != 0) (void)heap_->free(GuestPtr{object.value()->data});
    auto handle = arg(invocation, 0);
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::string_alloc_set(ApiInvocation& invocation) {
    auto source = string_from(invocation);
    if(!source) return Result<void>::failure(source.error());
    auto text = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    auto object = std::make_shared<StringObject>();
    const std::uint32_t handle = handles_->insert(object);
    auto written = write_string_object(handle, text.value(), invocation.memory());
    if(!written) return written;
    invocation.set_result_u32(handle);
    return Result<void>::success();
}

Result<void> FuriService::string_alloc_set_str(ApiInvocation& invocation) {
    auto ptr = arg(invocation, 0);
    if(!ptr) return Result<void>::failure(ptr.error());
    std::string text;
    if(ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!read) return Result<void>::failure(read.error());
        text = std::move(read.value());
    }
    auto object = std::make_shared<StringObject>();
    const std::uint32_t handle = handles_->insert(object);
    auto written = write_string_object(handle, text, invocation.memory());
    if(!written) return written;
    invocation.set_result_u32(handle);
    return Result<void>::success();
}

namespace {

// printf and vprintf forms differ only in where the arguments live: after
// the format in registers/stack, or behind a va_list pointer.
Result<std::string> format_from(ApiInvocation& invocation, std::size_t format_index, bool va_list_form) {
    auto format_ptr = invocation.arg32(format_index);
    if(!format_ptr) return Result<std::string>::failure(format_ptr.error());
    if(!va_list_form) return format_guest_printf(invocation, GuestPtr{format_ptr.value()}, format_index + 1);
    auto va_list = invocation.arg32(format_index + 1);
    if(!va_list) return Result<std::string>::failure(va_list.error());
    return format_guest_vprintf(invocation, GuestPtr{format_ptr.value()}, GuestPtr{va_list.value()});
}

} // namespace

Result<void> FuriService::string_alloc_printf(ApiInvocation& invocation) {
    return string_alloc_printf_common(invocation, false);
}

Result<void> FuriService::string_alloc_vprintf(ApiInvocation& invocation) {
    return string_alloc_printf_common(invocation, true);
}

Result<void> FuriService::string_alloc_printf_common(ApiInvocation& invocation, bool va_list_form) {
    auto formatted = format_from(invocation, 0, va_list_form);
    if(!formatted) return Result<void>::failure(formatted.error());
    auto object = std::make_shared<StringObject>();
    const std::uint32_t handle = handles_->insert(object);
    auto written = write_string_object(handle, formatted.value(), invocation.memory());
    if(!written) return written;
    invocation.set_result_u32(handle);
    return Result<void>::success();
}

Result<void> FuriService::string_set(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    auto source_handle = arg(invocation, 1);
    if(!source_handle) return Result<void>::failure(source_handle.error());
    auto text = read_string_object(source_handle.value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    return write_string_object(arg(invocation, 0).value(), text.value(), invocation.memory());
}

Result<void> FuriService::string_set_str(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    auto ptr = arg(invocation, 1);
    if(!ptr) return Result<void>::failure(ptr.error());
    std::string text;
    if(ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!read) return Result<void>::failure(read.error());
        text = std::move(read.value());
    }
    return write_string_object(arg(invocation, 0).value(), text, invocation.memory());
}

Result<void> FuriService::string_replace_all_str(ApiInvocation& invocation) {
    // void furi_string_replace_all_str(FuriString*, const char* needle, const char* replacement)
    auto handle = arg(invocation, 0);
    auto needle_ptr = arg(invocation, 1);
    auto repl_ptr = arg(invocation, 2);
    if(!handle || !needle_ptr || !repl_ptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "replace_all args"));
    }
    auto text = read_string_object(handle.value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    std::string needle, replacement;
    if(needle_ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{needle_ptr.value()});
        if(!read) return Result<void>::failure(read.error());
        needle = std::move(read.value());
    }
    if(repl_ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{repl_ptr.value()});
        if(!read) return Result<void>::failure(read.error());
        replacement = std::move(read.value());
    }
    if(!needle.empty()) {
        std::size_t pos = 0;
        while((pos = text.value().find(needle, pos)) != std::string::npos) {
            text.value().replace(pos, needle.size(), replacement);
            pos += replacement.size();
        }
    }
    return write_string_object(handle.value(), text.value(), invocation.memory());
}

Result<void> FuriService::string_cat(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    const std::uint32_t handle = arg(invocation, 0).value();
    auto base = read_string_object(handle, invocation.memory());
    if(!base) return Result<void>::failure(base.error());
    auto suffix_handle = arg(invocation, 1);
    if(!suffix_handle) return Result<void>::failure(suffix_handle.error());
    auto suffix = read_string_object(suffix_handle.value(), invocation.memory());
    if(!suffix) return Result<void>::failure(suffix.error());
    return write_string_object(handle, base.value() + suffix.value(), invocation.memory());
}

Result<void> FuriService::string_cat_str(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    const std::uint32_t handle = arg(invocation, 0).value();
    auto base = read_string_object(handle, invocation.memory());
    if(!base) return Result<void>::failure(base.error());
    auto ptr = arg(invocation, 1);
    if(!ptr) return Result<void>::failure(ptr.error());
    if(ptr.value() != 0) {
        auto suffix = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!suffix) return Result<void>::failure(suffix.error());
        base.value() += suffix.value();
    }
    return write_string_object(handle, base.value(), invocation.memory());
}

Result<void> FuriService::string_cat_char(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    const std::uint32_t handle = arg(invocation, 0).value();
    auto base = read_string_object(handle, invocation.memory());
    if(!base) return Result<void>::failure(base.error());
    auto chr = arg(invocation, 1);
    if(!chr) return Result<void>::failure(chr.error());
    base.value().push_back(static_cast<char>(chr.value() & 0xffu));
    return write_string_object(handle, base.value(), invocation.memory());
}

Result<void> FuriService::string_cat_printf(ApiInvocation& invocation) {
    return string_cat_printf_common(invocation, false);
}

Result<void> FuriService::string_cat_vprintf(ApiInvocation& invocation) {
    return string_cat_printf_common(invocation, true);
}

Result<void> FuriService::string_cat_printf_common(ApiInvocation& invocation, bool va_list_form) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    const std::uint32_t handle = arg(invocation, 0).value();
    auto base = read_string_object(handle, invocation.memory());
    if(!base) return Result<void>::failure(base.error());
    auto formatted = format_from(invocation, 1, va_list_form);
    if(!formatted) return Result<void>::failure(formatted.error());
    return write_string_object(handle, base.value() + formatted.value(), invocation.memory());
}

Result<void> FuriService::string_printf(ApiInvocation& invocation) {
    return string_printf_common(invocation, false);
}

Result<void> FuriService::string_vprintf(ApiInvocation& invocation) {
    return string_printf_common(invocation, true);
}

Result<void> FuriService::string_printf_common(ApiInvocation& invocation, bool va_list_form) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    auto formatted = format_from(invocation, 1, va_list_form);
    if(!formatted) return Result<void>::failure(formatted.error());
    return write_string_object(arg(invocation, 0).value(), formatted.value(), invocation.memory());
}

Result<void> FuriService::string_get_cstr(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    if(object.value()->data == 0) {
        auto written = write_string_object(arg(invocation, 0).value(), "", invocation.memory());
        if(!written) return written;
    }
    invocation.set_result_u32(object.value()->data);
    return Result<void>::success();
}

Result<void> FuriService::string_size(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    invocation.set_result_u32(object.value()->size);
    return Result<void>::success();
}

Result<void> FuriService::string_empty(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    invocation.set_result_u32(object.value()->size == 0 ? 1 : 0);
    return Result<void>::success();
}

Result<void> FuriService::string_clear(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    return write_string_object(arg(invocation, 0).value(), "", invocation.memory());
}

Result<void> FuriService::string_cmp(ApiInvocation& invocation) {
    auto lhs = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!lhs) return Result<void>::failure(lhs.error());
    auto rhs = read_string_object(arg(invocation, 1).value(), invocation.memory());
    if(!rhs) return Result<void>::failure(rhs.error());
    const int cmp = lhs.value().compare(rhs.value());
    invocation.set_result_u32(static_cast<std::uint32_t>(cmp < 0 ? -1 : cmp > 0 ? 1 : 0));
    return Result<void>::success();
}

Result<void> FuriService::string_cmp_str(ApiInvocation& invocation) {
    auto lhs = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!lhs) return Result<void>::failure(lhs.error());
    auto ptr = arg(invocation, 1);
    if(!ptr) return Result<void>::failure(ptr.error());
    std::string rhs;
    if(ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!read) return Result<void>::failure(read.error());
        rhs = std::move(read.value());
    }
    const int cmp = lhs.value().compare(rhs);
    invocation.set_result_u32(static_cast<std::uint32_t>(cmp < 0 ? -1 : cmp > 0 ? 1 : 0));
    return Result<void>::success();
}

Result<void> FuriService::string_equal(ApiInvocation& invocation) {
    auto lhs = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!lhs) return Result<void>::failure(lhs.error());
    auto rhs = read_string_object(arg(invocation, 1).value(), invocation.memory());
    if(!rhs) return Result<void>::failure(rhs.error());
    invocation.set_result_u32(lhs.value() == rhs.value() ? 1 : 0);
    return Result<void>::success();
}

Result<void> FuriService::string_equal_str(ApiInvocation& invocation) {
    auto lhs = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!lhs) return Result<void>::failure(lhs.error());
    auto ptr = arg(invocation, 1);
    if(!ptr) return Result<void>::failure(ptr.error());
    std::string rhs;
    if(ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!read) return Result<void>::failure(read.error());
        rhs = std::move(read.value());
    }
    invocation.set_result_u32(lhs.value() == rhs ? 1 : 0);
    return Result<void>::success();
}

Result<void> FuriService::string_get_char(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    auto index = arg(invocation, 1);
    if(!index) return Result<void>::failure(index.error());
    auto text = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    invocation.set_result_u32(index.value() < text.value().size()
        ? static_cast<std::uint8_t>(text.value()[index.value()]) : 0);
    return Result<void>::success();
}

Result<void> FuriService::string_start_with_str(ApiInvocation& invocation) {
    auto text = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    auto ptr = arg(invocation, 1);
    if(!ptr) return Result<void>::failure(ptr.error());
    std::string prefix;
    if(ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!read) return Result<void>::failure(read.error());
        prefix = std::move(read.value());
    }
    invocation.set_result_u32(text.value().rfind(prefix, 0) == 0 ? 1 : 0);
    return Result<void>::success();
}

Result<void> FuriService::string_end_with_str(ApiInvocation& invocation) {
    auto text = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    auto ptr = arg(invocation, 1);
    if(!ptr) return Result<void>::failure(ptr.error());
    std::string suffix;
    if(ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!read) return Result<void>::failure(read.error());
        suffix = std::move(read.value());
    }
    const bool ends = suffix.size() <= text.value().size() &&
        text.value().compare(text.value().size() - suffix.size(), suffix.size(), suffix) == 0;
    invocation.set_result_u32(ends ? 1 : 0);
    return Result<void>::success();
}

Result<void> FuriService::string_left(ApiInvocation& invocation) {
    auto text = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    auto count = arg(invocation, 1);
    if(!count) return Result<void>::failure(count.error());
    return write_string_object(
        arg(invocation, 0).value(),
        text.value().substr(0, count.value()),
        invocation.memory());
}

Result<void> FuriService::string_mid(ApiInvocation& invocation) {
    auto text = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    auto start = arg(invocation, 1);
    auto count = arg(invocation, 2);
    if(!start || !count) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "string_mid args"));
    return write_string_object(
        arg(invocation, 0).value(),
        text.value().substr(start.value(), count.value()),
        invocation.memory());
}

Result<void> FuriService::string_right(ApiInvocation& invocation) {
    auto text = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    auto count = arg(invocation, 1);
    if(!count) return Result<void>::failure(count.error());
    const std::size_t keep = std::min<std::size_t>(count.value(), text.value().size());
    return write_string_object(
        arg(invocation, 0).value(),
        text.value().substr(text.value().size() - keep),
        invocation.memory());
}

Result<void> FuriService::string_trim(ApiInvocation& invocation) {
    auto text = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    const auto first = text.value().find_first_not_of(" \t\r\n");
    const auto last = text.value().find_last_not_of(" \t\r\n");
    const std::string trimmed = first == std::string::npos
        ? std::string{}
        : text.value().substr(first, last - first + 1);
    return write_string_object(arg(invocation, 0).value(), trimmed, invocation.memory());
}


std::vector<std::pair<std::uint32_t, std::shared_ptr<FuriService::ThreadObject>>> FuriService::live_threads() {
    std::vector<std::pair<std::uint32_t, std::shared_ptr<ThreadObject>>> live;
    handles_->for_each<ThreadObject>([&](std::uint32_t handle, std::shared_ptr<ThreadObject> thread) {
        if(thread->started && !thread->finished) {
            live.emplace_back(handle, thread);
        }
    });
    return live;
}

void FuriService::mark_thread_blocked(std::shared_ptr<ThreadObject> thread, WaitDescriptor wait) {
    thread->blocked = true;
    thread->wait = wait;
}

void FuriService::wake_thread(std::shared_ptr<ThreadObject> thread, std::uint32_t result) {
    thread->context.r[0] = result;
    thread->context.pc = thread->context.lr;
    thread->blocked = false;
    thread->wait = std::nullopt;
}

Result<void> FuriService::thread_alloc(ApiInvocation& invocation) {
    auto object = std::make_shared<ThreadObject>();
    object->stack_size = 2048;
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> FuriService::thread_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto thread = handles_->get<ThreadObject>(handle.value());
    if(thread && thread->stack_ptr != 0) (void)heap_->free(GuestPtr{thread->stack_ptr});
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::thread_start(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto thread = handles_->get<ThreadObject>(handle.value());
    if(!thread) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    // Entry/context are configured through furi_thread_alloc_ex style fields
    // captured at alloc time in firmware; simple furi_thread_alloc apps use
    // furi_thread_set_*. For alloc_ex the entry arrives as ctor arguments and
    // is stored by the dedicated handlers below.
    thread->started = true;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> FuriService::thread_join(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto thread = handles_->get<ThreadObject>(handle.value());
    if(!thread || thread->finished) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    WaitDescriptor wait;
    wait.reason = WaitReason::ThreadJoin;
    wait.object_handle = handle.value();
    invocation.request_block(wait, 0);
    return Result<void>::success();
}

Result<void> FuriService::thread_get_id(ApiInvocation& invocation) {
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> FuriService::thread_set_name(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto thread = handles_->get<ThreadObject>(handle.value());
    if(thread) {
        auto ptr = arg(invocation, 1);
        if(ptr && ptr.value() != 0) {
            auto name = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
            if(name) thread->name = std::move(name.value());
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::thread_get_state(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::thread_flags_set(ApiInvocation& invocation) {
    // furi_thread_flags_set(FuriThreadId, flags): furi_thread_get_current_id
    // yields the stable pseudo id 0x10000001 and the cooperative scheduler
    // has a single flag word per context, so all ids share one object.
    auto flags = arg(invocation, 1);
    if(shared_thread_flags_handle_ == 0) {
        shared_thread_flags_handle_ = handles_->insert(std::make_shared<EventFlagObject>());
    }
    auto object = handles_->get<EventFlagObject>(shared_thread_flags_handle_);
    if(object && flags) object->flags |= flags.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::thread_flags_get(ApiInvocation& invocation) {
    auto object = shared_thread_flags_handle_ != 0
        ? handles_->get<EventFlagObject>(shared_thread_flags_handle_) : nullptr;
    invocation.set_result_u32(object ? object->flags : 0);
    return Result<void>::success();
}

Result<void> FuriService::thread_yield(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}


Result<void> FuriService::thread_alloc_ex(ApiInvocation& invocation) {
    // furi_thread_alloc_ex(FuriThreadBody body, uint32 stack_size, void* context, const char* name)
    auto entry = arg(invocation, 0);
    auto stack_size = arg(invocation, 1);
    auto context = arg(invocation, 2);
    if(!entry || !stack_size || !context) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "thread alloc_ex args"));
    }
    auto object = std::make_shared<ThreadObject>();
    object->entry = entry.value();
    object->stack_size = stack_size.value();
    object->context_arg = context.value();
    auto name_ptr = arg(invocation, 3);
    if(name_ptr && name_ptr.value() != 0) {
        auto name = read_guest_cstring(invocation.memory(), GuestPtr{name_ptr.value()});
        if(name) object->name = std::move(name.value());
    }
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}


Result<void> FuriService::ms_to_ticks(ApiInvocation& invocation) {
    auto ms = arg(invocation, 0);
    invocation.set_result_u32(ms ? ms.value() : 0);
    return Result<void>::success();
}

Result<void> FuriService::kernel_tick_frequency(ApiInvocation& invocation) {
    invocation.set_result_u32(1000);
    return Result<void>::success();
}

Result<void> FuriService::thread_set_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto entry = arg(invocation, 1);
    if(!handle || !entry) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "set callback args"));
    auto thread = handles_->get<ThreadObject>(handle.value());
    if(thread) thread->entry = entry.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::thread_set_context(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto ctx = arg(invocation, 1);
    if(!handle || !ctx) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "set context args"));
    auto thread = handles_->get<ThreadObject>(handle.value());
    if(thread) thread->context_arg = ctx.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::thread_set_stack_size(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto size = arg(invocation, 1);
    if(!handle || !size) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "set stack args"));
    auto thread = handles_->get<ThreadObject>(handle.value());
    if(thread) thread->stack_size = size.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::thread_flags_wait(ApiInvocation& invocation) {
    // furi_thread_flags_wait(flags, options, timeout): same semantics as
    // event_flag_wait on the calling thread's flag word. Timer callbacks
    // (dab_timer's 1 Hz ticker) set flags via furi_thread_flags_set.
    auto flags = arg(invocation, 0);
    auto options = arg(invocation, 1);
    auto timeout = arg(invocation, 2);
    if(!flags || !options || !timeout) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "thread flags wait args"));
    }
    if(shared_thread_flags_handle_ == 0) {
        shared_thread_flags_handle_ = handles_->insert(std::make_shared<EventFlagObject>());
    }
    auto object = handles_->get<EventFlagObject>(shared_thread_flags_handle_);
    const bool wait_all = (options.value() & 0x2u) != 0;
    const bool matched = wait_all
        ? (object->flags & flags.value()) == flags.value()
        : (object->flags & flags.value()) != 0;
    if(matched) {
        const std::uint32_t result = object->flags & flags.value();
        if((options.value() & 0x4u) == 0) object->flags &= ~flags.value();
        invocation.set_result_u32(result);
        return Result<void>::success();
    }
    if(timeout.value() == 0) {
        invocation.set_result_u32(status_timeout);
        return Result<void>::success();
    }
    object->wait_mask = flags.value();
    object->wait_options = options.value();
    WaitDescriptor wait;
    wait.reason = WaitReason::EventFlag;
    wait.object_handle = shared_thread_flags_handle_;
    if(timeout.value() != 0xffffffffu) wait.wake_tick = current_tick_ + timeout.value();
    invocation.request_block(wait, status_timeout);
    return Result<void>::success();
}


Result<void> FuriService::stream_buffer_alloc(ApiInvocation& invocation) {
    auto size = arg(invocation, 0);
    auto trigger = arg(invocation, 1);
    if(!size || !trigger) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "stream alloc args"));
    auto object = std::make_shared<StreamBufferObject>();
    object->buffer.resize(size.value() == 0 ? 1 : size.value());
    object->trigger_level = trigger.value() == 0 ? 1 : trigger.value();
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> FuriService::stream_buffer_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::stream_buffer_send(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto data_ptr = arg(invocation, 1);
    auto length = arg(invocation, 2);
    if(!handle || !data_ptr || !length) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "stream send args"));
    auto stream = handles_->get<StreamBufferObject>(handle.value());
    if(!stream) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid stream"));
    const std::size_t capacity = stream->buffer.size();
    const std::size_t space = capacity - stream->length;
    const std::size_t to_copy = std::min<std::size_t>(space, length.value());
    if(to_copy == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto bytes = invocation.memory().read(GuestPtr{data_ptr.value()}, static_cast<std::uint32_t>(to_copy));
    if(!bytes) return Result<void>::failure(bytes.error());
    for(std::size_t i = 0; i < to_copy; ++i) {
        stream->buffer[stream->write_pos] = static_cast<std::uint8_t>(bytes.value()[i]);
        stream->write_pos = (stream->write_pos + 1) % capacity;
    }
    stream->length += to_copy;
    invocation.set_result_u32(static_cast<std::uint32_t>(to_copy));
    return Result<void>::success();
}

Result<void> FuriService::stream_buffer_receive(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto data_ptr = arg(invocation, 1);
    auto length = arg(invocation, 2);
    if(!handle || !data_ptr || !length) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "stream receive args"));
    auto stream = handles_->get<StreamBufferObject>(handle.value());
    if(!stream) {
        // Serial-less backend: apps poll a stream that was never wired up
        // (uart rx is an empty backend). Report no data instead of killing
        // the whole app on a field it never initialized.
        invocation.set_result_u32(0);
        return Result<void>::success();
    }

    if(stream->length < stream->trigger_level) {
        WaitDescriptor wait;
        wait.reason = WaitReason::StreamReceive;
        wait.object_handle = handle.value();
        auto timeout = arg(invocation, 3);
        if(timeout && timeout.value() != 0xffffffffu) wait.wake_tick = current_tick_ + timeout.value();
        invocation.request_block(wait, 0);
        return Result<void>::success();
    }

    const std::size_t capacity = stream->buffer.size();
    const std::size_t to_copy = std::min<std::size_t>(stream->length, length.value());
    std::vector<std::byte> out(to_copy, std::byte{0});
    for(std::size_t i = 0; i < to_copy; ++i) {
        out[i] = static_cast<std::byte>(stream->buffer[stream->read_pos]);
        stream->read_pos = (stream->read_pos + 1) % capacity;
    }
    stream->length -= to_copy;
    if(to_copy > 0) {
        auto written = invocation.memory().write(GuestPtr{data_ptr.value()}, std::span<const std::byte>(out.data(), out.size()));
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(static_cast<std::uint32_t>(to_copy));
    return Result<void>::success();
}

Result<void> FuriService::stream_buffer_reset(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto stream = handles_->get<StreamBufferObject>(handle.value());
    if(stream) {
        stream->read_pos = 0;
        stream->write_pos = 0;
        stream->length = 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::stream_buffer_bytes_available(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto stream = handles_->get<StreamBufferObject>(handle.value());
    invocation.set_result_u32(stream ? static_cast<std::uint32_t>(stream->length) : 0);
    return Result<void>::success();
}

Result<void> FuriService::stream_buffer_spaces_available(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto stream = handles_->get<StreamBufferObject>(handle.value());
    invocation.set_result_u32(stream ? static_cast<std::uint32_t>(stream->buffer.size() - stream->length) : 0);
    return Result<void>::success();
}

Result<void> FuriService::stream_buffer_is_full(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto stream = handles_->get<StreamBufferObject>(handle.value());
    invocation.set_result_u32(stream && stream->length >= stream->buffer.size() ? 1 : 0);
    return Result<void>::success();
}

Result<void> FuriService::stream_buffer_is_empty(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto stream = handles_->get<StreamBufferObject>(handle.value());
    invocation.set_result_u32(!stream || stream->length == 0 ? 1 : 0);
    return Result<void>::success();
}

Result<void> FuriService::stream_buffer_set_trigger_level(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto level = arg(invocation, 1);
    if(!handle || !level) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "trigger args"));
    auto stream = handles_->get<StreamBufferObject>(handle.value());
    if(stream) stream->trigger_level = level.value() == 0 ? 1 : level.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}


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


Result<void> FuriService::set_string_content(std::uint32_t handle, const std::string& text, GuestMemory& memory) {
    return write_string_object(handle, text, memory);
}


// NullHardware semantics per AGENTS.md 4.6: peripherals physically exist but
// nothing is connected. Acquisition succeeds, reads return neutral values,
// writes are accepted and dropped.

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
    const std::uint32_t id = serial_id ? serial_id.value() : 0;
    std::vector<std::byte> body(8, std::byte{0});
    for(int i = 0; i < 4; ++i) {
        body[i] = static_cast<std::byte>((id >> (8u * i)) & 0xffu);
    }
    body[4] = std::byte{1};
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
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> FuriService::hal_power_disable_otg(ApiInvocation& invocation) {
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
    invocation.set_result_u32(0);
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

Result<void> FuriService::nfc_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<NfcObject>()));
    return Result<void>::success();
}

Result<void> FuriService::nfc_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}


Result<void> FuriService::delay_us(ApiInvocation& invocation) {
    auto us = arg(invocation, 0);
    const std::uint64_t ticks = us ? (us.value() + 999) / 1000 : 0;
    if(ticks == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    WaitDescriptor wait;
    wait.reason = WaitReason::Delay;
    wait.wake_tick = current_tick_ + ticks;
    invocation.request_block(wait, 0);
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

Result<void> FuriService::memmgr_get_free_heap(ApiInvocation& invocation) {
    invocation.set_result_u32(48 * 1024);
    return Result<void>::success();
}


Result<void> FuriService::string_push_back(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    auto character = arg(invocation, 1);
    if(!character) return Result<void>::failure(character.error());
    const std::uint32_t handle = arg(invocation, 0).value();
    auto base = read_string_object(handle, invocation.memory());
    if(!base) return Result<void>::failure(base.error());
    base.value().push_back(static_cast<char>(character.value() & 0xff));
    return write_string_object(handle, base.value(), invocation.memory());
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


Result<void> FuriService::path_extract_filename(ApiInvocation& invocation) {
    auto path_handle = arg(invocation, 0);
    if(!path_handle) return Result<void>::failure(path_handle.error());
    auto path = read_string_object(path_handle.value(), invocation.memory());
    if(!path) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const auto slash = path.value().rfind('/');
    const std::string filename = slash == std::string::npos ? path.value() : path.value().substr(slash + 1);
    auto out_handle = arg(invocation, 1);
    if(out_handle && out_handle.value() != 0) {
        return write_string_object(out_handle.value(), filename, invocation.memory());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::path_extract_dirname(ApiInvocation& invocation) {
    auto path_ptr = arg(invocation, 0);
    auto out_handle = arg(invocation, 1);
    if(!path_ptr || !out_handle) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "dirname args"));
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const auto slash = path.value().rfind('/');
    const std::string dirname = slash == std::string::npos ? "" : path.value().substr(0, slash);
    return write_string_object(out_handle.value(), dirname, invocation.memory());
}

Result<void> FuriService::path_extract_basename(ApiInvocation& invocation) {
    return path_extract_filename(invocation);
}

Result<void> FuriService::path_extract_extension(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::event_flag_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<EventFlagObject>()));
    return Result<void>::success();
}

Result<void> FuriService::event_flag_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::event_flag_set(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto flags = arg(invocation, 1);
    if(!handle || !flags) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "event flag set args"));
    auto object = handles_->get<EventFlagObject>(handle.value());
    if(object == nullptr) {
        invocation.set_result_u32(static_cast<std::uint32_t>(-4));
        return Result<void>::success();
    }
    object->flags |= flags.value();
    invocation.set_result_u32(object->flags);
    return Result<void>::success();
}

Result<void> FuriService::event_flag_get(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto object = handles_->get<EventFlagObject>(handle.value());
    invocation.set_result_u32(object != nullptr ? object->flags : static_cast<std::uint32_t>(-4));
    return Result<void>::success();
}

Result<void> FuriService::event_flag_clear(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto flags = arg(invocation, 1);
    if(!handle || !flags) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "event flag clear args"));
    auto object = handles_->get<EventFlagObject>(handle.value());
    if(object == nullptr) {
        invocation.set_result_u32(static_cast<std::uint32_t>(-4));
        return Result<void>::success();
    }
    object->flags &= ~flags.value();
    invocation.set_result_u32(object->flags);
    return Result<void>::success();
}

Result<void> FuriService::event_flag_wait(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto flags = arg(invocation, 1);
    auto options = arg(invocation, 2);
    auto timeout = arg(invocation, 3);
    if(!handle || !flags || !options || !timeout) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "event flag wait args"));
    }
    auto object = handles_->get<EventFlagObject>(handle.value());
    if(object == nullptr) {
        invocation.set_result_u32(static_cast<std::uint32_t>(-4));
        return Result<void>::success();
    }
    const bool wait_all = (options.value() & 0x2u) != 0;
    const bool matched = wait_all
        ? (object->flags & flags.value()) == flags.value()
        : (object->flags & flags.value()) != 0;
    if(matched) {
        const std::uint32_t result = object->flags & flags.value();
        if((options.value() & 0x4u) == 0) object->flags &= ~flags.value(); // FuriFlagNoClear
        invocation.set_result_u32(result);
        return Result<void>::success();
    }
    if(timeout.value() == 0) {
        invocation.set_result_u32(status_timeout);
        return Result<void>::success();
    }
    object->wait_mask = flags.value();
    object->wait_options = options.value();
    WaitDescriptor wait;
    wait.reason = WaitReason::EventFlag;
    wait.object_handle = handle.value();
    if(timeout.value() != 0xffffffffu) wait.wake_tick = current_tick_ + timeout.value();
    invocation.request_block(wait, status_timeout);
    return Result<void>::success();
}

Result<void> FuriService::event_loop_timer_alloc(ApiInvocation& invocation) {
    // furi_event_loop_timer_alloc(loop, callback, type, period_ticks, context):
    // modelled on the shared timer object; period is stored for start().
    auto callback = arg(invocation, 1);
    auto type = arg(invocation, 2);
    auto period = arg(invocation, 3);
    auto context = arg(invocation, 4);
    if(!callback || !type || !period || !context) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "event loop timer args"));
    }
    auto object = std::make_shared<TimerObject>();
    object->callback = callback.value();
    object->type = type.value();
    object->context = context.value();
    object->ticks = period.value();
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> FuriService::event_loop_timer_start(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto timer = handles_->get<TimerObject>(handle.value());
    if(timer == nullptr) return invalid_timer();
    timer->expire_tick = current_tick_ + timer->ticks;
    timer->running = true;
    invocation.set_result_u32(status_ok);
    return Result<void>::success();
}

Result<void> FuriService::queue_get_count(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto queue = handles_->get<MessageQueueObject>(handle.value());
    if(queue == nullptr) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const bool space = std::string(invocation.placement().name).find("space") != std::string::npos;
    invocation.set_result_u32(static_cast<std::uint32_t>(
        space ? queue->capacity - queue->messages.size() : queue->messages.size()));
    return Result<void>::success();
}

Result<void> FuriService::string_reserve(ApiInvocation& invocation) {
    // Host strings grow implicitly; reserve is a capacity hint only. The API
    // returns the same FuriString*, so pass the handle through.
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    invocation.set_result_u32(handle.value());
    return Result<void>::success();
}

Result<void> FuriService::record_exists(ApiInvocation& invocation) {
    auto name_ptr = arg(invocation, 0);
    if(!name_ptr || name_ptr.value() == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto name = read_guest_cstring(invocation.memory(), GuestPtr{name_ptr.value()});
    if(!name) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    if(guest_records_.count(name.value()) != 0) {
        invocation.set_result_u32(1);
        return Result<void>::success();
    }
    // Firmware furi_record_exists answers whether the record was created —
    // claiming every name exists makes apps dereference handles of records
    // they themselves never registered.
    static const char* kBuiltinRecords[] = {
        "storage", "gui", "input_events", "notification", "power", "loader",
        "dialogs", "bt", "cli", "cli_vcp", "rpc", "expansion", "dolphin",
        "desktop",
    };
    for(const char* builtin : kBuiltinRecords) {
        if(name.value() == builtin) {
            invocation.set_result_u32(1);
            return Result<void>::success();
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::record_create(ApiInvocation& invocation) {
    auto name_ptr = arg(invocation, 0);
    auto data = arg(invocation, 1);
    if(!name_ptr || !data) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "record create args"));
    if(name_ptr.value() == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto name = read_guest_cstring(invocation.memory(), GuestPtr{name_ptr.value()});
    if(!name) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    guest_records_[name.value()] = data.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::record_destroy(ApiInvocation& invocation) {
    auto name_ptr = arg(invocation, 0);
    if(!name_ptr) return Result<void>::failure(name_ptr.error());
    if(name_ptr.value() == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto name = read_guest_cstring(invocation.memory(), GuestPtr{name_ptr.value()});
    invocation.set_result_u32(name && guest_records_.erase(name.value()) > 0 ? 1u : 0u);
    return Result<void>::success();
}

Result<void> FuriService::log_set_level(ApiInvocation& invocation) {
    auto level = arg(invocation, 0);
    if(std::string(invocation.placement().name) == "furi_log_get_level") {
        invocation.set_result_u32(log_level_);
    } else {
        log_level_ = level ? level.value() : 0;
        invocation.set_result_u32(0);
    }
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

Result<void> FuriService::locale_format_date(ApiInvocation& invocation) {
    // locale_format_date(FuriString*, const DateTime*, LocaleDateFormat, const char* sep)
    auto handle = arg(invocation, 0);
    auto ptr = arg(invocation, 1);
    auto format = arg(invocation, 2);
    auto sep_ptr = arg(invocation, 3);
    if(!handle) return Result<void>::failure(handle.error());
    if(!ptr) return Result<void>::failure(ptr.error());
    if(!format) return Result<void>::failure(format.error());
    if(!sep_ptr) return Result<void>::failure(sep_ptr.error());
    auto raw = invocation.memory().read(GuestPtr{ptr.value()}, 10);
    if(!raw) return Result<void>::failure(raw.error());
    const auto* b = raw.value().data();
    const unsigned day = static_cast<unsigned>(b[3]);
    const unsigned month = static_cast<unsigned>(b[4]);
    const unsigned year = static_cast<unsigned>(b[6]) + static_cast<unsigned>(b[7]) * 256;
    std::string sep = "-";
    if(sep_ptr.value() != 0) {
        auto s = read_guest_cstring(invocation.memory(), GuestPtr{sep_ptr.value()});
        if(s) sep = std::move(s.value());
    }
    char buf[24];
    switch(format.value()) {
    case 1: // MDY
        std::snprintf(buf, sizeof(buf), "%02u%s%02u%s%04u", month, sep.c_str(), day, sep.c_str(), year);
        break;
    case 2: // YMD
        std::snprintf(buf, sizeof(buf), "%04u%s%02u%s%02u", year, sep.c_str(), month, sep.c_str(), day);
        break;
    default: // DMY
        std::snprintf(buf, sizeof(buf), "%02u%s%02u%s%04u", day, sep.c_str(), month, sep.c_str(), year);
        break;
    }
    auto written = write_string_object(handle.value(), buf, invocation.memory());
    if(!written) return Result<void>::failure(written.error());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::locale_enum(ApiInvocation& invocation) {
    // Default regional settings: 24h clock, dmy dates, metric units.
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::pseudo_thread_id(ApiInvocation& invocation) {
    // Cooperative scheduler: the calling context's identity is not observable
    // through a pointer, so a stable pseudo id distinguishes "some thread".
    invocation.set_result_u32(0x10000001u);
    return Result<void>::success();
}

Result<void> FuriService::bt_profile_start(ApiInvocation& invocation) {
    // Returns FuriHalBleProfileBase* — apps furi_check it and deref fields, so
    // it must be real guest memory, not a handle. The base struct's field 0 is
    // `config`: a pointer back to the FuriHalBleProfileTemplate the caller
    // passed — furi_hal_bt_check_profile_type (inlined by apps) verifies
    // profile->config == template, so store the template pointer itself.
    auto template_ptr = arg(invocation, 1);
    auto allocation = heap_->allocate(0x40, 4);
    if(!allocation) return Result<void>::failure(allocation.error());
    std::vector<std::byte> body(0x40, std::byte{0});
    if(template_ptr && template_ptr.value() != 0) {
        const auto tp = template_ptr.value();
        body[0] = static_cast<std::byte>(tp & 0xff);
        body[1] = static_cast<std::byte>((tp >> 8) & 0xff);
        body[2] = static_cast<std::byte>((tp >> 16) & 0xff);
        body[3] = static_cast<std::byte>((tp >> 24) & 0xff);
    }
    // Apps inline BleProfileHid/BleProfileSerial field access (report buffers,
    // service pointers) — give every pointer field a writable guest buffer so
    // reads/writes land in real memory instead of dereferencing zero.
    const std::vector<std::byte> zeros(0x40, std::byte{0});
    for(std::size_t field = 4; field < 0x20; field += 4) {
        auto sub = heap_->allocate(0x40, 4);
        if(!sub) break;
        (void)invocation.memory().write(sub.value(), zeros);
        const auto sp = sub.value().value;
        body[field + 0] = static_cast<std::byte>(sp & 0xff);
        body[field + 1] = static_cast<std::byte>((sp >> 8) & 0xff);
        body[field + 2] = static_cast<std::byte>((sp >> 16) & 0xff);
        body[field + 3] = static_cast<std::byte>((sp >> 24) & 0xff);
    }
    (void)invocation.memory().write(allocation.value(), body);
    invocation.set_result_u32(allocation.value().value);
    return Result<void>::success();
}

Result<void> FuriService::generic_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<GenericObject>()));
    return Result<void>::success();
}

Result<void> FuriService::generic_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::generic_value(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto object = handles_->get<GenericObject>(handle.value());
    invocation.set_result_u32(object ? object->value : 0);
    return Result<void>::success();
}

Result<void> FuriService::power_get_pubsub(ApiInvocation& invocation) {
    if(power_pubsub_handle_ == 0) {
        power_pubsub_handle_ = handles_->insert(std::make_shared<PubSubObject>());
    }
    invocation.set_result_u32(power_pubsub_handle_);
    return Result<void>::success();
}

Result<void> FuriService::path_append(ApiInvocation& invocation) {
    // void path_append(FuriString* path, const char* suffix)
    auto string_handle = arg(invocation, 0);
    auto suffix_ptr = arg(invocation, 1);
    if(!string_handle || !suffix_ptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "path append args"));
    }
    auto path = read_string_object(string_handle.value(), invocation.memory());
    if(!path) return Result<void>::failure(path.error());
    std::string suffix;
    if(suffix_ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{suffix_ptr.value()});
        if(read) suffix = std::move(read.value());
    }
    std::string result = path.value();
    if(!result.empty() && result.back() != '/' &&
       (suffix.empty() || suffix.front() != '/')) {
        result += '/';
    }
    result += suffix;
    auto written = write_string_object(string_handle.value(), result, invocation.memory());
    if(!written) return written;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::path_concat(ApiInvocation& invocation) {
    // void path_concat(const char* path, const char* suffix, FuriString* out)
    auto path_ptr = arg(invocation, 0);
    auto suffix_ptr = arg(invocation, 1);
    auto out_handle = arg(invocation, 2);
    if(!path_ptr || !suffix_ptr || !out_handle) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "path concat args"));
    }
    std::string path;
    if(path_ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
        if(read) path = std::move(read.value());
    }
    std::string suffix;
    if(suffix_ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{suffix_ptr.value()});
        if(read) suffix = std::move(read.value());
    }
    if(!path.empty() && path.back() != '/' &&
       (suffix.empty() || suffix.front() != '/')) {
        path += '/';
    }
    path += suffix;
    auto written = write_string_object(out_handle.value(), path, invocation.memory());
    if(!written) return written;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::string_set_char(ApiInvocation& invocation) {
    auto string_handle = arg(invocation, 0);
    auto index = arg(invocation, 1);
    auto ch = arg(invocation, 2);
    if(!string_handle || !index || !ch) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "string set char args"));
    }
    auto content = read_string_object(string_handle.value(), invocation.memory());
    if(!content) return Result<void>::failure(content.error());
    if(index.value() < content.value().size()) {
        content.value()[index.value()] = static_cast<char>(ch.value() & 0xff);
        auto written = write_string_object(string_handle.value(), content.value(), invocation.memory());
        if(!written) return written;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_alloc(ApiInvocation& invocation) {
    auto capacity = arg(invocation, 0);
    if(!capacity) return Result<void>::failure(capacity.error());
    auto buffer = std::make_shared<BitBufferObject>();
    buffer->capacity = capacity.value();
    invocation.set_result_u32(handles_->insert(buffer));
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_reset(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    if(auto buffer = handles_->get<BitBufferObject>(handle.value())) buffer->bytes.clear();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_get_size(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    const auto count = buffer ? buffer->bytes.size() : 0;
    // bit_buffer_get_size answers in bits; *_get_size_bytes in bytes.
    invocation.set_result_u32(static_cast<std::uint32_t>(
        std::string(invocation.placement().name) == "bit_buffer_get_size" ? count * 8 : count));
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_write_bytes(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto dest = arg(invocation, 1);
    auto size = arg(invocation, 2);
    if(!handle || !dest || !size) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "bit buffer write args"));
    }
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    if(!buffer || dest.value() == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const std::size_t count = std::min<std::size_t>(size.value(), buffer->bytes.size());
    std::vector<std::byte> raw(count);
    for(std::size_t i = 0; i < count; ++i) raw[i] = static_cast<std::byte>(buffer->bytes[i]);
    (void)invocation.memory().write(GuestPtr{dest.value()}, raw);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_get_byte(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto index = arg(invocation, 1);
    if(!handle || !index) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "bit buffer byte args"));
    }
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    invocation.set_result_u32(
        buffer && index.value() < buffer->bytes.size()
            ? buffer->bytes[index.value()] : 0);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_append_byte(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto byte = arg(invocation, 1);
    if(!handle || !byte) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "bit buffer append args"));
    }
    const bool append = std::string(invocation.placement().name) == "bit_buffer_append_byte";
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    if(buffer) {
        if(append) {
            buffer->bytes.push_back(static_cast<std::uint8_t>(byte.value()));
        } else {
            auto index = arg(invocation, 2);
            if(index && index.value() < buffer->bytes.size()) {
                buffer->bytes[index.value()] = static_cast<std::uint8_t>(byte.value());
            }
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::string_set_strn(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    auto ptr = arg(invocation, 1);
    auto length = arg(invocation, 2);
    if(!ptr || !length) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "string_set_strn args"));
    std::string text;
    if(ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!read) return Result<void>::failure(read.error());
        text = std::move(read.value());
    }
    if(text.size() > length.value()) text.resize(length.value());
    return write_string_object(arg(invocation, 0).value(), text, invocation.memory());
}

Result<void> FuriService::string_set_n(ApiInvocation& invocation) {
    auto source_handle = arg(invocation, 1);
    auto offset = arg(invocation, 2);
    auto length = arg(invocation, 3);
    if(!source_handle || !offset || !length) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "string_set_n args"));
    }
    auto text = read_string_object(source_handle.value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    return write_string_object(
        arg(invocation, 0).value(),
        text.value().substr(offset.value(), length.value()),
        invocation.memory());
}

Result<void> FuriService::float_is_equal(ApiInvocation& invocation) {
    // Hard-float ABI: a arrives in s0, b in s1. Firmware semantics:
    // |a - b| <= FLT_EPSILON * fmaxf(|a|, |b|)
    const float a = std::bit_cast<float>(invocation.cpu().s[0]);
    const float b = std::bit_cast<float>(invocation.cpu().s[1]);
    const float tolerance = std::numeric_limits<float>::epsilon() *
        std::max(std::fabs(a), std::fabs(b));
    invocation.set_result_u32(std::fabs(a - b) <= tolerance ? 1u : 0u);
    return Result<void>::success();
}

Result<void> FuriService::value_index_uint32(ApiInvocation& invocation) {
    auto value = arg(invocation, 0);
    auto values_ptr = arg(invocation, 1);
    auto count = arg(invocation, 2);
    if(!value || !values_ptr || !count) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "value_index_uint32 args"));
    }
    for(std::uint32_t i = 0; i < count.value(); ++i) {
        auto read = invocation.memory().read(GuestPtr{values_ptr.value() + i * 4u}, 4);
        if(!read) return Result<void>::failure(read.error());
        const auto& bytes = read.value();
        const std::uint32_t entry = static_cast<std::uint32_t>(bytes[0]) |
            (static_cast<std::uint32_t>(bytes[1]) << 8u) |
            (static_cast<std::uint32_t>(bytes[2]) << 16u) |
            (static_cast<std::uint32_t>(bytes[3]) << 24u);
        if(entry == value.value()) {
            invocation.set_result_u32(i);
            return Result<void>::success();
        }
    }
    invocation.set_result_u32(count.value());
    return Result<void>::success();
}


} // namespace narval
