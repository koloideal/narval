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

/** Root orchestration: construction, handler registration, delays, logging, records, tick plumbing. Module implementations live in the furi/ module files along the firmware's own seams. */
#include "furi/furi_internal.h"

namespace narval {
namespace {

} // namespace

FuriService::FuriService(HandleTable& handles, GuestHeap& heap, GuestWorkQueue& work_queue)
    : handles_(&handles), heap_(&heap), work_queue_(&work_queue) {}


Result<void> FuriService::queue_reset(ApiInvocation& invocation) {
    // Firmware xQueueReset: drain every pending message, capacity and message
    // size unchanged; FuriStatusOk on success.
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto queue = handles_->get<MessageQueueObject>(handle.value());
    if(queue) queue->messages.clear();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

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
        {"furi_message_queue_reset", &FuriService::queue_reset},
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
        {"furi_string_search_str", &FuriService::string_search_str},
        {"furi_string_search_char", &FuriService::string_search_char},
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
        {"furi_thread_get_return_code", &FuriService::thread_get_return_code},
        {"furi_thread_get_id", &FuriService::thread_get_id},
        {"furi_thread_set_name", &FuriService::thread_set_name},
        {"furi_thread_set_appid", &FuriService::thread_set_appid},
        {"furi_thread_set_stdout_callback", &FuriService::thread_set_stdout_callback},
        {"furi_thread_get_state", &FuriService::thread_get_state},
        {"furi_thread_flags_set", &FuriService::thread_flags_set},
        {"furi_thread_flags_get", &FuriService::thread_flags_get},
        {"furi_thread_flags_clear", &FuriService::thread_flags_clear_current},
        {"version_get", &FuriService::version_get},
        {"version_get_githash", &FuriService::version_get_string_field},
        {"version_get_gitbranch", &FuriService::version_get_string_field},
        {"version_get_gitbranchnum", &FuriService::version_get_string_field},
        {"version_get_builddate", &FuriService::version_get_string_field},
        {"version_get_version", &FuriService::version_get_string_field},
        {"version_get_firmware_origin", &FuriService::version_get_string_field},
        {"version_get_git_origin", &FuriService::version_get_string_field},
        {"version_get_target", &FuriService::version_get_target},
        {"version_get_dirty_flag", &FuriService::version_get_dirty_flag},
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
        {"furi_hal_power_suppress_charge_enter", &FuriService::accept_noop},
        {"furi_hal_power_suppress_charge_exit", &FuriService::accept_noop},
        {"furi_hal_random_fill_buf", &FuriService::hal_random_fill_buf},
        {"furi_hal_usb_get_config", &FuriService::hal_usb_get_config},
        {"furi_hal_usb_enable", &FuriService::return_one},
        {"furi_hal_usb_disable", &FuriService::accept_noop},
        {"expansion_disable", &FuriService::expansion_control},
        {"furi_kernel_get_tick_frequency", &FuriService::kernel_tick_frequency},
        {"furi_kernel_lock", &FuriService::kernel_lock},
        {"furi_kernel_unlock", &FuriService::kernel_unlock},
        {"furi_kernel_restore_lock", &FuriService::kernel_restore_lock},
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
        {"cli_registry_alloc", &FuriService::generic_alloc},
        {"cli_registry_free", &FuriService::generic_free},
        {"cli_registry_add_command", &FuriService::accept_noop},
        {"cli_registry_add_command_ex", &FuriService::accept_noop},
        {"cli_registry_delete_command", &FuriService::accept_noop},
        {"cli_vcp_enable", &FuriService::accept_noop},
        {"cli_vcp_disable", &FuriService::accept_noop},
        {"cli_vcp_is_connected", &FuriService::return_zero},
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
        {"bit_buffer_get_data", &FuriService::bit_buffer_get_data},
        {"bit_buffer_set_byte", &FuriService::bit_buffer_set_byte},
        {"bit_buffer_append_byte", &FuriService::bit_buffer_append_byte},
        // Bit-resolution and parity surface: crypto1 encrypt/decrypt and
        // the mf_classic poller auth chain are bit-exact consumers.
        {"bit_buffer_set_size", &FuriService::bit_buffer_set_size},
        {"bit_buffer_set_size_bytes", &FuriService::bit_buffer_set_size},
        {"bit_buffer_set_byte_with_parity", &FuriService::bit_buffer_set_byte_with_parity},
        {"bit_buffer_append_bit", &FuriService::bit_buffer_append_bit},
        {"bit_buffer_append_bytes", &FuriService::bit_buffer_append_bytes},
        {"bit_buffer_copy_left", &FuriService::bit_buffer_copy_left},
        {"bit_buffer_copy_right", &FuriService::bit_buffer_copy_right},
        {"bit_buffer_copy_bytes", &FuriService::bit_buffer_copy_bytes},
        {"bit_buffer_get_byte_from_bit", &FuriService::bit_buffer_get_byte_from_bit},
        {"bit_buffer_get_parity", &FuriService::bit_buffer_get_parity},
        {"bit_buffer_get_capacity_bytes", &FuriService::bit_buffer_get_capacity_bytes},
        {"bit_buffer_has_partial_byte", &FuriService::bit_buffer_has_partial_byte},
        {"bit_buffer_starts_with_byte", &FuriService::bit_buffer_starts_with_byte},
        {"furi_log_set_level", &FuriService::log_set_level},
        {"furi_log_get_level", &FuriService::log_set_level},
        {"__furi_critical_enter", &FuriService::return_zero},
        {"__furi_critical_exit", &FuriService::accept_noop},
        {"furi_thread_get_current_id", &FuriService::pseudo_thread_id},
        {"furi_thread_get_current", &FuriService::pseudo_thread_id},
        {"furi_thread_get_appid", &FuriService::pseudo_thread_id},
        {"furi_thread_set_signal_callback", &FuriService::accept_noop},
        {"datetime_validate_datetime", &FuriService::datetime_validate_datetime},
        {"datetime_datetime_to_timestamp", &FuriService::datetime_to_timestamp},
        {"datetime_timestamp_to_datetime", &FuriService::datetime_timestamp_to_datetime},
        {"datetime_is_leap_year", &FuriService::datetime_is_leap_year},
        {"datetime_get_days_per_month", &FuriService::datetime_get_days_per_month},
        {"furi_string_search_rchar", &FuriService::string_search_rchar},
        {"furi_string_utf8_decode", &FuriService::string_utf8_decode},
        {"furi_string_utf8_length", &FuriService::string_utf8_length},
        {"strint_to_uint64", &FuriService::strint_to_uint64},
        {"input_get_key_name", &FuriService::input_get_key_name},
        {"input_get_type_name", &FuriService::input_get_type_name},
        {"locale_format_time", &FuriService::locale_format_time},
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
        {"dolphin_stats", &FuriService::dolphin_stats},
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

std::uint32_t FuriService::current_tick() const {
    return current_tick_;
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
            if(std::getenv("NARVAL_TRACE_QUEUE") != nullptr) {
                const auto& msg = queue->messages.front();
                fprintf(stderr, "[queue] deliver handle=%u out=%08x key=%u type=%u\n",
                    wait.object_handle, out_ptr.value,
                    msg.size() > 4 ? static_cast<unsigned>(static_cast<std::uint8_t>(msg[4])) : 0u,
                    msg.size() > 5 ? static_cast<unsigned>(static_cast<std::uint8_t>(msg[5])) : 0u);
            }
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
            if(std::getenv("NARVAL_TRACE_MUTEX") != nullptr) {
                fprintf(stderr, "[mutex] wake handle=%u waiters=%u sp=%08x\n",
                    wait.object_handle, mutex->waiters, captured_context.sp);
            }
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

    // FileBrowserPick and DialogMessage are satisfied by the gui service's
    // own pass — furi has no answer for them and the wait stays pending.
    case WaitReason::FileBrowserPick:
    case WaitReason::DialogMessage:
        break;
    }
    return std::nullopt;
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
        // The queue is bt_api-marked: the host consumes BtMessages
        // synchronously at put time exactly like the power service does —
        // firmware-internal apps (bt_settings) compile the private client
        // side of bt_api.c into themselves and deadlock without a consumer.
        if(bt_record_ptr_ == 0) {
            auto queue = std::make_shared<MessageQueueObject>();
            queue->capacity = 8;
            queue->message_size = 24;
            queue->bt_api = true;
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
    // Unknown firmware-service records: apps that open them were built for a
    // firmware (or fork) where the record exists, and the established pattern
    // above (power/notification/desktop/bt) is to materialize the struct in
    // guest memory — settings apps dereference records through internal
    // layouts and a raw small-integer handle is a crash at the first store
    // (input_settings wrote the vibro byte to address 0x8). A shared filler
    // backing keeps every pointer-shaped slot mapped; data writes land in a
    // real zeroed struct the app owns. Cached per name: same record, same
    // pointer — firmware identity semantics.
    // Builtin service records are opaque handle tokens — apps pass them back
    // into matching service APIs and nothing in practice dereferences them,
    // EXCEPT gui: plugin_demo dereferences it through a fork-sdk internal
    // layout (ldr [record, #0x48] — a crash at the first load when the record
    // is a small-integer token). The gui record therefore materializes like
    // the fork records below, AND is additionally registered in the handle
    // table: the registration-insert is load-bearing for furious_birds,
    // which freezes at its splash screen iff record_open("gui") performs no
    // insert — magnitude, heap layout, backing content and handle numbering
    // were each isolated by control experiments and ruled out; the residual
    // mechanism is scheduling-order sensitivity through host-side container
    // iteration, not fully reversed. Treat the insert as part of the gui
    // record contract, not dead weight to optimize away.
    static const char* kTokenRecords[] = {
        "storage", "input_events", "loader", "dialogs", "cli",
        "cli_vcp", "rpc", "expansion", "dolphin",
    };
    for(const char* token : kTokenRecords) {
        if(name.value() == token) {
            auto object = std::make_shared<RecordObject>();
            object->name = name.value();
            invocation.set_result_u32(handles_->insert(object));
            return Result<void>::success();
        }
    }
    if(name.value() == "gui") {
        auto object = std::make_shared<RecordObject>();
        object->name = name.value();
        (void)handles_->insert(object);
    }
    auto materialized = materialized_records_.find(name.value());
    if(materialized != materialized_records_.end()) {
        invocation.set_result_u32(materialized->second);
        return Result<void>::success();
    }
    auto record = heap_->allocate(0x100, 4);
    if(!record) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    if(filler_record_ptr_ == 0) {
        auto filler = heap_->allocate(0x100, 4);
        filler_record_ptr_ = filler ? filler.value().value : 0;
    }
    std::vector<std::byte> body(0x100, std::byte{0});
    if(filler_record_ptr_ != 0) {
        for(std::uint32_t off = 0; off < 0x100; off += 4) {
            for(int i = 0; i < 4; ++i) {
                body[off + i] = static_cast<std::byte>((filler_record_ptr_ >> (8u * i)) & 0xffu);
            }
        }
    }
    (void)invocation.memory().write(GuestPtr{record.value().value}, body);
    materialized_records_[name.value()] = record.value().value;
    invocation.set_result_u32(record.value().value);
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

Result<std::uint32_t> FuriService::materialize_static_string(GuestMemory& memory, const char* text) {
    const std::string key{text};
    auto cached = static_strings_.find(key);
    if(cached != static_strings_.end()) return Result<std::uint32_t>::success(cached->second);
    const std::uint32_t capacity = static_cast<std::uint32_t>(key.size()) + 1;
    auto allocation = heap_->allocate(capacity, 4);
    if(!allocation) {
        return Result<std::uint32_t>::failure(Error::make(
            ErrorCode::OutOfBounds, "static string allocation failed"));
    }
    auto written = write_guest_cstring(memory, GuestPtr{allocation.value().value}, key, capacity);
    if(!written) return Result<std::uint32_t>::failure(written.error());
    static_strings_[key] = allocation.value().value;
    return Result<std::uint32_t>::success(allocation.value().value);
}

Result<void> FuriService::input_get_key_name(ApiInvocation& invocation) {
    // applications/services/input/input.c truth: linear scan of input_pins,
    // the names are the f7 target's static strings, unknown keys answer
    // "Unknown". InputKey ordering matches domain/input_types.h.
    static constexpr const char* key_names[] = {"Up", "Down", "Right", "Left", "OK", "Back"};
    auto key = arg(invocation, 0);
    if(!key) return Result<void>::failure(key.error());
    const char* name = key.value() < 6 ? key_names[key.value()] : "Unknown";
    auto ptr = materialize_static_string(invocation.memory(), name);
    if(!ptr) return Result<void>::failure(ptr.error());
    invocation.set_result_u32(ptr.value());
    return Result<void>::success();
}

Result<void> FuriService::input_get_type_name(ApiInvocation& invocation) {
    // Firmware switch over InputType: Press/Release/Short/Long/Repeat,
    // default "Unknown".
    static constexpr const char* type_names[] = {"Press", "Release", "Short", "Long", "Repeat"};
    auto type = arg(invocation, 0);
    if(!type) return Result<void>::failure(type.error());
    const char* name = type.value() < 5 ? type_names[type.value()] : "Unknown";
    auto ptr = materialize_static_string(invocation.memory(), name);
    if(!ptr) return Result<void>::failure(ptr.error());
    invocation.set_result_u32(ptr.value());
    return Result<void>::success();
}

Result<void> FuriService::record_close(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::log_print_format(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::dolphin_stats(ApiInvocation& invocation) {
    // DolphinStats is returned BY VALUE: under AAPCS a 24-byte struct travels
    // through a hidden first pointer — r0 is the caller's out buffer, the
    // dolphin handle shifts to r1. Layout (lib/dolphin): u32 icounter @0,
    // u32 butthurt @4, u64 timestamp @8, u8 level @16, bool pending @17.
    auto out_ptr = arg(invocation, 0);
    if(!out_ptr) return Result<void>::failure(out_ptr.error());
    if(out_ptr.value() != 0) {
        std::vector<std::byte> raw(24, std::byte{0});
        auto put32 = [&](std::size_t off, std::uint32_t v) {
            for(int i = 0; i < 4; ++i) raw[off + i] = static_cast<std::byte>((v >> (i * 8)) & 0xffu);
        };
        auto put64 = [&](std::size_t off, std::uint64_t v) {
            for(int i = 0; i < 8; ++i) raw[off + i] = static_cast<std::byte>((v >> (i * 8)) & 0xffu);
        };
        // A contented mid-level companion: deed tracking has no persistent
        // economy in emulation, but apps render level/mood straight from
        // these fields, so they must be plausible rather than zero.
        put32(0, 100);   // icounter
        put32(4, 0);     // butthurt
        put64(8, static_cast<std::uint64_t>(std::time(nullptr)));
        raw[16] = std::byte{2}; // level
        raw[17] = std::byte{0}; // level_up_is_pending
        invocation.memory().write(GuestPtr{out_ptr.value()}, raw);
    }
    // AAPCS: the hidden struct pointer is also the return value in r0.
    invocation.set_result_u32(out_ptr.value());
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

Result<void> FuriService::memmgr_get_free_heap(ApiInvocation& invocation) {
    invocation.set_result_u32(48 * 1024);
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

Result<void> FuriService::locale_format_time(ApiInvocation& invocation) {
    // Verified against firmware/applications/services/locale/locale.h:74-78
    // and locale.c:37-67: LocaleTimeFormat24h=0, LocaleTimeFormat12h=1.
    // DateTime layout is firmware/lib/datetime/datetime.h:12-20 with C
    // alignment: u8 hour@0, minute@1, second@2, day@3, month@4, u16 year@6,
    // u8 weekday@8 (10 bytes total). The firmware's exact 12h edge behavior
    // is preserved: hour 12 is AM because only hours > 12 become PM.
    auto handle = arg(invocation, 0);
    auto ptr = arg(invocation, 1);
    auto format = arg(invocation, 2);
    auto show_seconds = arg(invocation, 3);
    if(!handle) return Result<void>::failure(handle.error());
    if(!ptr) return Result<void>::failure(ptr.error());
    if(!format) return Result<void>::failure(format.error());
    if(!show_seconds) return Result<void>::failure(show_seconds.error());
    auto raw = invocation.memory().read(GuestPtr{ptr.value()}, 10);
    if(!raw) return Result<void>::failure(raw.error());
    const auto* b = raw.value().data();
    unsigned hour = static_cast<unsigned>(b[0]);
    const unsigned minute = static_cast<unsigned>(b[1]);
    const unsigned second = static_cast<unsigned>(b[2]);
    const char* suffix = nullptr;
    if(format.value() == 1) {
        if(hour > 12) {
            hour -= 12;
            suffix = "PM";
        } else {
            suffix = "AM";
        }
        if(hour == 0) hour = 12;
    }

    char buf[24];
    if(show_seconds.value() != 0) {
        std::snprintf(buf, sizeof(buf), "%02u:%02u:%02u", hour, minute, second);
    } else {
        std::snprintf(buf, sizeof(buf), "%02u:%02u", hour, minute);
    }
    std::string text{buf};
    if(suffix != nullptr) {
        text += ' ';
        text += suffix;
    }
    auto written = write_string_object(handle.value(), text, invocation.memory());
    if(!written) return Result<void>::failure(written.error());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::locale_format_date(ApiInvocation& invocation) {
    // locale_format_date(FuriString*, const DateTime*, LocaleDateFormat, const char* sep)
    // Verified against firmware/applications/services/locale/locale.c:70-107;
    // enum values are locale.h:21-25 (DMY=0, MDY=1, YMD=2).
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

Result<void> FuriService::bt_profile_start(ApiInvocation& invocation) {
    // Firmware semantics (furi_hal_bt_start_app): the bt service calls
    // template->start(params) — guest code that allocates and initializes the
    // real profile struct (BleProfileHid with report buffers and svc handles).
    // Fabricating a generic struct here leaves every field the inlined profile
    // accessors dereference as zero, and the first hid_hal_keyboard_press
    // furi_crashes on the null profile pieces. Invoke the guest constructor
    // when the template materializes one; fabrication below is the fallback
    // for templates that are themselves empty backing (serial profile apps
    // reading the zero-filled variable import).
    auto template_ptr = arg(invocation, 1);
    auto params = arg(invocation, 2);
    if(template_ptr && template_ptr.value() != 0 && invoker_ != nullptr) {
        auto start_fn = invocation.memory().read_u32(GuestPtr{template_ptr.value()});
        if(start_fn && start_fn.value() != 0) {
            auto started = invoker_->invoke_sync(
                start_fn.value(), {params ? params.value() : 0, 0, 0, 0}, 1);
            if(started && started.value() != 0) {
                invocation.set_result_u32(started.value());
                return Result<void>::success();
            }
        }
    }
    // Returns FuriHalBleProfileBase* — apps furi_check it and deref fields, so
    // it must be real guest memory, not a handle. The base struct's field 0 is
    // `config`: a pointer back to the FuriHalBleProfileTemplate the caller
    // passed — furi_hal_bt_check_profile_type (inlined by apps) verifies
    // profile->config == template, so store the template pointer itself.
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

// ---- toolbox Version ---------------------------------------------------------
// Firmware Version struct (lib/toolbox/version.c): u16 magic, u8 major,
// u8 minor, then const char* payload pointers, target byte, dirty bool,
// origin strings. Narval reports the firmware release its system-apps
// resources pin to — identity claims must be consistent across the surface.

namespace {
constexpr std::uint32_t version_magic = 0xBE40;
}

Result<void> FuriService::version_get(ApiInvocation& invocation) {
    if(version_struct_ptr_ == 0) {
        struct Field { const char* text; std::uint32_t offset_in_block; std::uint32_t struct_offset; };
        // Layout: 0x20 struct, then NUL-terminated strings back to back.
        const std::pair<const char*, std::uint32_t> fields[] = {
            {"abcdef0", 0x04},   // git_hash
            {"release", 0x08},   // git_branch
            {"2025-06-01", 0x0c},// build_date
            {"1.5.1", 0x10},     // version
            {"official", 0x18},  // firmware_origin
            {"https://github.com/flipperdevices/flipperzero-firmware.git", 0x1c}, // git_origin
        };
        std::uint32_t total = 0x20;
        for(const auto& [text, _] : fields) total += static_cast<std::uint32_t>(std::strlen(text)) + 1;
        auto allocation = heap_->allocate(total, 4);
        if(!allocation) {
            invocation.set_result_u32(0);
            return Result<void>::success();
        }
        version_struct_ptr_ = allocation.value().value;
        auto put = [&](std::uint32_t addr, std::uint32_t value) {
            const std::vector<std::byte> word{
                static_cast<std::byte>(value & 0xffu),
                static_cast<std::byte>((value >> 8u) & 0xffu),
                static_cast<std::byte>((value >> 16u) & 0xffu),
                static_cast<std::byte>((value >> 24u) & 0xffu)};
            (void)invocation.memory().write(GuestPtr{addr}, word);
        };
        put(version_struct_ptr_ + 0x00, version_magic | (1u << 16) | (1u << 24)); // magic, major=1, minor=1 packed LE
        put(version_struct_ptr_ + 0x14, 7); // target f7, dirty=0
        std::uint32_t cursor = version_struct_ptr_ + 0x20;
        for(const auto& [text, struct_offset] : fields) {
            put(version_struct_ptr_ + struct_offset, cursor);
            const std::size_t len = std::strlen(text) + 1;
            std::vector<std::byte> raw(len);
            for(std::size_t i = 0; i < len; ++i) raw[i] = static_cast<std::byte>(text[i]);
            (void)invocation.memory().write(GuestPtr{cursor}, raw);
            cursor += static_cast<std::uint32_t>(len);
        }
    }
    invocation.set_result_u32(version_struct_ptr_);
    return Result<void>::success();
}

Result<void> FuriService::version_get_string_field(ApiInvocation& invocation) {
    // Accessors accept NULL for the running version; narval has exactly one,
    // so the answer is field-invariant. The placement name picks the field.
    if(version_struct_ptr_ == 0) {
        ApiInvocation primer = invocation;
        (void)version_get(primer);
    }
    if(version_struct_ptr_ == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const std::string name = invocation.placement().name;
    std::uint32_t struct_offset = 0x10; // version string by default
    if(name == "version_get_githash") struct_offset = 0x04;
    else if(name == "version_get_gitbranch") struct_offset = 0x08;
    else if(name == "version_get_builddate") struct_offset = 0x0c;
    else if(name == "version_get_firmware_origin") struct_offset = 0x18;
    else if(name == "version_get_git_origin") struct_offset = 0x1c;
    else if(name == "version_get_gitbranchnum") struct_offset = 0; // "0" — falls back below
    if(struct_offset == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto bytes = invocation.memory().read(GuestPtr{version_struct_ptr_ + struct_offset}, 4);
    if(!bytes || bytes.value().size() < 4) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const auto* b = bytes.value().data();
    invocation.set_result_u32(
        static_cast<std::uint32_t>(b[0]) | (static_cast<std::uint32_t>(b[1]) << 8u) |
        (static_cast<std::uint32_t>(b[2]) << 16u) | (static_cast<std::uint32_t>(b[3]) << 24u));
    return Result<void>::success();
}

Result<void> FuriService::version_get_target(ApiInvocation& invocation) {
    invocation.set_result_u32(7); // f7 — the only target narval emulates
    return Result<void>::success();
}

Result<void> FuriService::version_get_dirty_flag(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
