#pragma once

#include <cstdint>
#include <deque>
#include <memory>
#include <narval/api/api_dispatcher.h>
#include <narval/cpu/cpu_context.h>
#include <narval/memory/guest_heap.h>
#include <narval/memory/guest_memory.h>
#include <narval/memory/handle_table.h>
#include <narval/runtime/guest_invoker.h>
#include <narval/domain/input_types.h>
#include <narval/runtime/guest_work_queue.h>
#include <narval/runtime/execution_context.h>
#include <narval/services/hardware/peripheral_service.h>
#include <optional>
#include <string>
#include <vector>

namespace narval {

struct FuriTimerExpiry {
    std::uint32_t callback = 0;
    std::uint32_t context = 0;
    std::uint32_t timer_handle = 0;
};

class FuriService {
public:
    FuriService(HandleTable& handles, GuestHeap& heap, GuestWorkQueue& work_queue);

    // Publishes a host-injected key event to every active subscriber of the
    // shared input_events pubsub, mirroring how the firmware input service
    // broadcasts InputEvents independently of gui routing.

    Result<void> register_handlers(ApiDispatcher& dispatcher);

    void advance_ticks(std::uint32_t ticks);
    void publish_input_event(InputKey key, InputType type);
    std::uint32_t current_tick() const;
    std::vector<FuriTimerExpiry> collect_expired_timers();

    // Cross-service string writeback used by dialogs and widgets that return
    // text through caller-provided furi strings.
    Result<void> set_string_content(std::uint32_t handle, const std::string& text, GuestMemory& memory);

    // GPIO read/write helpers route through the shared peripheral register
    // model so furi_hal_gpio_* and raw MMIO stay coherent.
    void set_peripherals(PeripheralService* peripherals) { peripherals_ = peripherals; }
    void set_guest_invoker(GuestInvoker* invoker) { invoker_ = invoker; }

    struct StreamBufferObject {
        std::vector<std::uint8_t> buffer;
        std::size_t read_pos = 0;
        std::size_t write_pos = 0;
        std::size_t length = 0;
        std::size_t trigger_level = 1;
    };
    struct ThreadObject {
        std::uint32_t entry = 0;
        std::uint32_t context_arg = 0;
        std::uint32_t stack_size = 0;
        std::string name;
        // firmware/furi/core/thread.c:285-293 duplicates appid into thread
        // metadata. It is diagnostic ownership metadata in narval too; the
        // app-scoped vfs appid itself is established at FAP load time.
        std::string appid;
        // firmware/furi/core/thread.c:783-788 stdout configuration is
        // per-thread (callback + context). Stored but not routed: stdout
        // piping is outside the current runtime slice.
        std::uint32_t stdout_callback = 0;
        std::uint32_t stdout_context = 0;
        CpuContext context;
        std::uint32_t stack_ptr = 0;
        bool started = false;
        bool context_initialized = false;
        bool finished = false;
        bool blocked = false;
        std::optional<WaitDescriptor> wait;
        std::int32_t return_value = 0;
    };

    // Threads that are started and not finished; the runtime host executes
    // them cooperatively through RuntimeSession::run_context_slice.
    std::vector<std::pair<std::uint32_t, std::shared_ptr<ThreadObject>>> live_threads();
    // RuntimeHost scopes this to the worker currently executing a CPU slice;
    // zero means the main context or a callback work item. Needed only for
    // firmware APIs whose implicit target is "the current thread".
    void set_executing_thread_handle(std::uint32_t handle) { executing_thread_handle_ = handle; }
    void mark_thread_blocked(std::shared_ptr<ThreadObject> thread, WaitDescriptor wait);
    void wake_thread(std::shared_ptr<ThreadObject> thread, std::uint32_t result);

    // Continuation completion: if the blocked wait can now be satisfied, performs
    // the pending operation (consuming a message, acquiring a mutex, ...) and
    // returns the API result code the guest should observe. Returns nullopt
    // while the wait is still unsatisfied.
    std::optional<std::uint32_t> try_satisfy_wait(
        const WaitDescriptor& wait,
        const CpuContext& captured_context,
        GuestMemory& memory);

    // Cross-service string read used by storage-backed string streams.
    Result<std::string> read_string_content(std::uint32_t handle, GuestMemory& memory) {
        return read_string_object(handle, memory);
    }
    // FuriString backing: a handle-table object whose data field is the guest
    // cstring pointer. Public so sibling services (storage) can resolve
    // FuriString* arguments arriving as handles.
    struct StringObject {
        std::uint32_t data = 0;
        std::uint32_t size = 0;
        std::uint32_t capacity = 0;
        // Firmware furi_string_free releases heap memory but the struct and
        // content survive until recycling overwrites them — producer-consumer
        // apps (sigdiary) hand strings across threads and read them after the
        // producing side already freed, a race hardware wins in practice.
        // The faithful model keeps the object readable post-free: reads land
        // in whatever the guest memory holds now, exactly like the hardware
        // heap, and double-free is the tolerated no-op of invariant 4.1.9.
        bool freed = false;
    };
    // BitBuffer backing shared with the nfc service: poller txrx emulation
    // reads tx frames and fills rx frames through the common handle table.
    struct BitBufferObject {
        std::vector<std::uint8_t> bytes;
        std::size_t capacity = 0;
        // Bit-granular data size with exact firmware semantics (firmware
        // struct BitBuffer tracks size_bits separately from the byte array).
        // Byte-oriented legacy ops keep it equal to bytes.size()*8; the
        // crypto1/parity surface needs partial-byte resolution. Invariant:
        // bytes.size() == ceil(size_bits/8).
        std::size_t size_bits = 0;
        // Parity bit per byte, stored host-side as one byte per entry
        // (unpacked). The firmware packing (bit index%8 of parity[index/8])
        // is applied only when mirroring into guest memory for get_parity.
        std::vector<std::uint8_t> parity;
        // Guest-memory mirror of the byte content, allocated at buffer-alloc
        // time so bit_buffer_get_data returns a stable pointer exactly like
        // firmware's internal array. Mutations sync through; get_data does a
        // full refresh for content written by host services (nfc rx frames).
        GuestPtr backing{0};
        // Guest-memory mirror of the packed parity array (ceil(capacity/8)
        // bytes), same stable-pointer contract for bit_buffer_get_parity.
        GuestPtr parity_backing{0};
    };

private:
    struct MutexObject {
        std::uint32_t type = 0;
        bool locked = false;
        // Firmware-faithful handoff: releasing a mutex with blocked waiters
        // reserves it for a waiter instead of unlocking — a re-acquiring
        // owner must queue behind them. Without this a context that holds the
        // mutex across a slice boundary starves callback work items forever.
        bool handoff = false;
        std::uint32_t waiters = 0;
        // Owning context identity (caller sp & ~0xfff — main/callback/thread
        // stacks live in distinct regions) + recursion depth for
        // FuriMutexTypeRecursive (=1). Without it a recursive re-acquire is a
        // self-deadlock (tama_p1: main re-locks inside its message loop).
        std::uint32_t owner_key = 0;
        std::uint32_t recursion = 0;
    };

    struct SemaphoreObject {
        std::uint32_t max_count = 1;
        std::uint32_t count = 0;
    };
    struct MessageQueueObject {
        std::uint32_t capacity = 0;
        std::uint32_t message_size = 0;
        std::deque<std::vector<std::byte>> messages;
        // The power record's api_queue: firmware-internal apps push PowerMessage
        // values here and expect the power service to answer synchronously.
        bool power_api = false;
        bool bt_api = false;
    };
    struct TimerObject {
        std::uint32_t callback = 0;
        std::uint32_t type = 0;
        std::uint32_t context = 0;
        bool running = false;
        std::uint32_t ticks = 0;
        std::uint32_t expire_tick = 0;
    };
    struct RecordObject {
        std::string name;
    };
    // Shared handle for opaque guest objects that only need alloc/free
    // identity (event loops, thread lists, app/plugin handles, protocol sets).
    struct GenericObject {
        std::uint32_t value = 0;
    };
    struct PubSubObject {
        struct Subscription {
            std::uint32_t callback = 0;
            std::uint32_t context = 0;
            bool active = true;
        };
        std::vector<Subscription> subscriptions;
    };
    struct PubSubSubscriptionObject {
        std::uint32_t pubsub_handle = 0;
        std::size_t index = 0;
    };
    struct EventFlagObject {
        std::uint32_t flags = 0;
        // Wait parameters captured at request_block time so the satisfier can
        // evaluate any/all matching without re-reading argument registers.
        std::uint32_t wait_mask = 0;
        std::uint32_t wait_options = 0;
    };
    // Shared flag word backing furi_thread_flags_*: the cooperative scheduler
    // gives every context one pseudo id, so all ids alias this object.
    std::uint32_t shared_thread_flags_handle_ = 0;
    std::uint32_t version_struct_ptr_ = 0;
    // Currently installed usb interface (furi_hal_usb_set_config/get_config
    // on the empty backend echo each other).
    std::uint32_t usb_current_config_ = 0;
    std::uint32_t usb_noop_thunk_ = 0;
    // Materialized `struct Bt` record ptr — firmware-internal settings apps
    // dereference bt->message_queue at +0x18 for request/response RPC.
    std::uint32_t bt_record_ptr_ = 0;
    std::uint32_t desktop_record_ptr_ = 0;
    std::uint32_t serial_handle_ptr_ = 0;
    std::uint32_t version_name_ptr_ = 0;



    Result<void> pubsub_alloc(ApiInvocation& invocation);
    Result<void> pubsub_free(ApiInvocation& invocation);
    Result<void> pubsub_subscribe(ApiInvocation& invocation);
    Result<void> pubsub_unsubscribe(ApiInvocation& invocation);
    Result<void> pubsub_publish(ApiInvocation& invocation);
    void publish_to_pubsub(const std::shared_ptr<PubSubObject>& pubsub, std::uint32_t message_ptr);
    Result<std::string> read_string_object(std::uint32_t handle, GuestMemory& memory);
    Result<void> write_string_object(std::uint32_t handle, const std::string& value, GuestMemory& memory);
    Result<std::shared_ptr<StringObject>> string_from(ApiInvocation& invocation, std::size_t index = 0);
    Result<void> string_alloc(ApiInvocation& invocation);
    Result<void> string_free(ApiInvocation& invocation);
    Result<void> string_alloc_set(ApiInvocation& invocation);
    Result<void> string_alloc_set_str(ApiInvocation& invocation);
    Result<void> string_alloc_printf(ApiInvocation& invocation);
    Result<void> string_alloc_vprintf(ApiInvocation& invocation);
    Result<void> string_alloc_printf_common(ApiInvocation& invocation, bool va_list_form);
    Result<void> string_set(ApiInvocation& invocation);
    Result<void> string_set_str(ApiInvocation& invocation);
    Result<void> string_push_back(ApiInvocation& invocation);
    Result<void> string_cat(ApiInvocation& invocation);
    Result<void> string_cat_str(ApiInvocation& invocation);
    Result<void> string_cat_char(ApiInvocation& invocation);
    Result<void> string_cat_printf(ApiInvocation& invocation);
    Result<void> string_cat_vprintf(ApiInvocation& invocation);
    Result<void> string_cat_printf_common(ApiInvocation& invocation, bool va_list_form);
    Result<void> string_printf(ApiInvocation& invocation);
    Result<void> string_vprintf(ApiInvocation& invocation);
    Result<void> string_printf_common(ApiInvocation& invocation, bool va_list_form);
    Result<void> string_get_cstr(ApiInvocation& invocation);
    Result<void> string_size(ApiInvocation& invocation);
    Result<void> string_empty(ApiInvocation& invocation);
    Result<void> string_clear(ApiInvocation& invocation);
    Result<void> string_search_str(ApiInvocation& invocation);
    Result<void> string_cmp(ApiInvocation& invocation);
    Result<void> string_cmp_str(ApiInvocation& invocation);
    Result<void> string_equal(ApiInvocation& invocation);
    Result<void> string_equal_str(ApiInvocation& invocation);
    Result<void> string_get_char(ApiInvocation& invocation);
    Result<void> string_start_with_str(ApiInvocation& invocation);
    Result<void> string_end_with_str(ApiInvocation& invocation);
    Result<void> string_left(ApiInvocation& invocation);
    Result<void> string_mid(ApiInvocation& invocation);
    Result<void> string_set_strn(ApiInvocation& invocation);
    Result<void> string_set_n(ApiInvocation& invocation);
    Result<void> float_is_equal(ApiInvocation& invocation);
    Result<void> value_index_uint32(ApiInvocation& invocation);
    Result<void> string_right(ApiInvocation& invocation);
    Result<void> string_trim(ApiInvocation& invocation);
    Result<void> string_replace_all_str(ApiInvocation& invocation);

    static constexpr std::uint32_t status_ok = 0;
    static constexpr std::uint32_t wait_forever = 0xFFFFFFFFu;
    static constexpr std::uint32_t status_timeout = static_cast<std::uint32_t>(-2);
    static constexpr std::uint32_t status_resource = static_cast<std::uint32_t>(-3);
    static constexpr std::uint32_t status_parameter = static_cast<std::uint32_t>(-4);

    Result<void> accept_noop(ApiInvocation& invocation);
    Result<void> return_zero(ApiInvocation& invocation);
    Result<void> return_one(ApiInvocation& invocation);
    Result<void> mutex_alloc(ApiInvocation& invocation);
    Result<void> mutex_free(ApiInvocation& invocation);
    Result<void> mutex_acquire(ApiInvocation& invocation);
    Result<void> mutex_release(ApiInvocation& invocation);
    Result<void> semaphore_alloc(ApiInvocation& invocation);
    Result<void> semaphore_free(ApiInvocation& invocation);
    Result<void> semaphore_acquire(ApiInvocation& invocation);
    Result<void> semaphore_release(ApiInvocation& invocation);
    Result<void> semaphore_get_count(ApiInvocation& invocation);
    Result<void> queue_alloc(ApiInvocation& invocation);
    Result<void> queue_free(ApiInvocation& invocation);
    Result<void> queue_put(ApiInvocation& invocation);
    Result<void> queue_reset(ApiInvocation& invocation);
    Result<void> string_search_char(ApiInvocation& invocation);
    Result<void> dolphin_stats(ApiInvocation& invocation);
    Result<void> version_get(ApiInvocation& invocation);
    Result<void> version_get_string_field(ApiInvocation& invocation);
    Result<void> version_get_target(ApiInvocation& invocation);
    Result<void> version_get_dirty_flag(ApiInvocation& invocation);
    Result<void> thread_flags_clear_current(ApiInvocation& invocation);
    Result<void> queue_get(ApiInvocation& invocation);
    Result<void> timer_alloc(ApiInvocation& invocation);
    Result<void> timer_free(ApiInvocation& invocation);
    Result<void> timer_start(ApiInvocation& invocation);
    Result<void> timer_restart(ApiInvocation& invocation);
    Result<void> timer_stop(ApiInvocation& invocation);
    Result<void> timer_is_running(ApiInvocation& invocation);
    Result<void> timer_set_thread_priority(ApiInvocation& invocation);
    Result<void> delay_ms(ApiInvocation& invocation);
    Result<void> delay_tick(ApiInvocation& invocation);
    Result<void> kernel_get_tick(ApiInvocation& invocation);
    Result<void> record_open(ApiInvocation& invocation);
    Result<void> record_close(ApiInvocation& invocation);
    Result<void> log_print_format(ApiInvocation& invocation);
    Result<void> dolphin_deed(ApiInvocation& invocation);
    Result<void> crash_implementation(ApiInvocation& invocation);
    Result<void> thread_alloc(ApiInvocation& invocation);
    Result<void> thread_alloc_ex(ApiInvocation& invocation);
    Result<void> thread_free(ApiInvocation& invocation);
    Result<void> thread_start(ApiInvocation& invocation);
    Result<void> thread_join(ApiInvocation& invocation);
    Result<void> thread_get_return_code(ApiInvocation& invocation);
    Result<void> thread_get_id(ApiInvocation& invocation);
    Result<void> thread_set_name(ApiInvocation& invocation);
    Result<void> thread_get_state(ApiInvocation& invocation);
    Result<void> thread_flags_set(ApiInvocation& invocation);
    Result<void> thread_flags_get(ApiInvocation& invocation);
    Result<void> thread_yield(ApiInvocation& invocation);
    Result<void> ms_to_ticks(ApiInvocation& invocation);
    Result<void> rtc_get_datetime(ApiInvocation& invocation);
    Result<void> hal_gpio_init(ApiInvocation& invocation);
    Result<void> hal_gpio_init_simple(ApiInvocation& invocation);
    Result<void> hal_gpio_write(ApiInvocation& invocation);
    Result<void> hal_gpio_read(ApiInvocation& invocation);
    Result<void> hal_serial_control_acquire(ApiInvocation& invocation);
    Result<void> hal_serial_control_release(ApiInvocation& invocation);
    Result<void> hal_serial_init(ApiInvocation& invocation);
    Result<void> hal_serial_deinit(ApiInvocation& invocation);
    Result<void> hal_serial_tx(ApiInvocation& invocation);
    Result<void> hal_speaker_acquire(ApiInvocation& invocation);
    Result<void> hal_speaker_release(ApiInvocation& invocation);
    Result<void> hal_power_enable_otg(ApiInvocation& invocation);
    Result<void> hal_power_disable_otg(ApiInvocation& invocation);
    Result<void> hal_power_get_battery_percent(ApiInvocation& invocation);
    Result<void> hal_vibro_on(ApiInvocation& invocation);
    Result<void> hal_light_set(ApiInvocation& invocation);
    Result<void> hal_random_get(ApiInvocation& invocation);
    Result<void> hal_serial_async_rx_start(ApiInvocation& invocation);
    Result<void> hal_serial_async_rx(ApiInvocation& invocation);
    Result<void> hal_serial_async_rx_stop(ApiInvocation& invocation);
    Result<void> hal_power_is_otg_enabled(ApiInvocation& invocation);
    Result<void> hal_speaker_stop(ApiInvocation& invocation);
    Result<void> expansion_control(ApiInvocation& invocation);
    Result<void> hal_usb_set_config(ApiInvocation& invocation);
    Result<void> delay_us(ApiInvocation& invocation);
    Result<void> rtc_get_timestamp(ApiInvocation& invocation);
    Result<void> hal_speaker_is_mine(ApiInvocation& invocation);
    Result<void> hal_version_get_name_ptr(ApiInvocation& invocation);
    Result<void> memmgr_get_free_heap(ApiInvocation& invocation);
    Result<void> hal_random_fill_buf(ApiInvocation& invocation);
    Result<void> path_extract_filename(ApiInvocation& invocation);
    Result<void> path_extract_dirname(ApiInvocation& invocation);
    Result<void> path_extract_basename(ApiInvocation& invocation);
    Result<void> path_extract_extension(ApiInvocation& invocation);
    Result<void> hal_usb_get_config(ApiInvocation& invocation);
    Result<void> nfc_alloc(ApiInvocation& invocation);
    Result<void> nfc_free(ApiInvocation& invocation);
    struct NfcObject {
        std::uint32_t placeholder = 0;
    };
    Result<void> kernel_tick_frequency(ApiInvocation& invocation);
    Result<void> kernel_lock(ApiInvocation& invocation);
    Result<void> kernel_unlock(ApiInvocation& invocation);
    Result<void> kernel_restore_lock(ApiInvocation& invocation);
    Result<void> thread_set_callback(ApiInvocation& invocation);
    Result<void> thread_set_context(ApiInvocation& invocation);
    Result<void> thread_set_stack_size(ApiInvocation& invocation);
    Result<void> thread_set_appid(ApiInvocation& invocation);
    Result<void> thread_set_stdout_callback(ApiInvocation& invocation);
    Result<void> thread_flags_wait(ApiInvocation& invocation);
    Result<void> stream_buffer_alloc(ApiInvocation& invocation);
    Result<void> stream_buffer_free(ApiInvocation& invocation);
    Result<void> stream_buffer_send(ApiInvocation& invocation);
    Result<void> stream_buffer_receive(ApiInvocation& invocation);
    Result<void> stream_buffer_reset(ApiInvocation& invocation);
    Result<void> stream_buffer_bytes_available(ApiInvocation& invocation);
    Result<void> stream_buffer_spaces_available(ApiInvocation& invocation);
    Result<void> stream_buffer_is_full(ApiInvocation& invocation);
    Result<void> stream_buffer_is_empty(ApiInvocation& invocation);
    Result<void> stream_buffer_set_trigger_level(ApiInvocation& invocation);
    Result<void> event_flag_alloc(ApiInvocation& invocation);
    Result<void> event_flag_free(ApiInvocation& invocation);
    Result<void> event_flag_set(ApiInvocation& invocation);
    Result<void> event_flag_get(ApiInvocation& invocation);
    Result<void> event_flag_clear(ApiInvocation& invocation);
    Result<void> event_flag_wait(ApiInvocation& invocation);
    Result<void> event_loop_timer_alloc(ApiInvocation& invocation);
    Result<void> event_loop_timer_start(ApiInvocation& invocation);
    Result<void> queue_get_count(ApiInvocation& invocation);
    Result<void> string_reserve(ApiInvocation& invocation);
    Result<void> record_exists(ApiInvocation& invocation);
    Result<void> record_create(ApiInvocation& invocation);
    Result<void> record_destroy(ApiInvocation& invocation);
    Result<void> generic_alloc(ApiInvocation& invocation);
    Result<void> bt_profile_start(ApiInvocation& invocation);
    Result<void> generic_free(ApiInvocation& invocation);
    Result<void> generic_value(ApiInvocation& invocation);
    Result<void> power_get_pubsub(ApiInvocation& invocation);
    Result<void> path_append(ApiInvocation& invocation);
    Result<void> path_concat(ApiInvocation& invocation);
    Result<void> string_set_char(ApiInvocation& invocation);
    Result<void> bit_buffer_alloc(ApiInvocation& invocation);
    Result<void> bit_buffer_get_data(ApiInvocation& invocation);
    Result<void> bit_buffer_free(ApiInvocation& invocation);
    Result<void> bit_buffer_reset(ApiInvocation& invocation);
    Result<void> bit_buffer_get_size(ApiInvocation& invocation);
    Result<void> bit_buffer_write_bytes(ApiInvocation& invocation);
    Result<void> bit_buffer_get_byte(ApiInvocation& invocation);
    Result<void> bit_buffer_append_byte(ApiInvocation& invocation);
    // Extended bit-level surface (lib/toolbox/bit_buffer.h) required by the
    // crypto1/mifare-classic toolchain: indexed writes, bit resolution sizes,
    // parity bits, partial copies and byte-array copies from guest memory.
    Result<void> bit_buffer_set_byte(ApiInvocation& invocation);
    Result<void> bit_buffer_set_byte_with_parity(ApiInvocation& invocation);
    Result<void> bit_buffer_set_size(ApiInvocation& invocation);
    Result<void> bit_buffer_append_bit(ApiInvocation& invocation);
    Result<void> bit_buffer_append_bytes(ApiInvocation& invocation);
    Result<void> bit_buffer_copy_left(ApiInvocation& invocation);
    Result<void> bit_buffer_copy_right(ApiInvocation& invocation);
    Result<void> bit_buffer_copy_bytes(ApiInvocation& invocation);
    Result<void> bit_buffer_get_byte_from_bit(ApiInvocation& invocation);
    Result<void> bit_buffer_get_parity(ApiInvocation& invocation);
    Result<void> bit_buffer_get_capacity_bytes(ApiInvocation& invocation);
    Result<void> bit_buffer_has_partial_byte(ApiInvocation& invocation);
    Result<void> bit_buffer_starts_with_byte(ApiInvocation& invocation);
    Result<void> log_set_level(ApiInvocation& invocation);
    Result<void> datetime_validate_datetime(ApiInvocation& invocation);
    Result<void> datetime_to_timestamp(ApiInvocation& invocation);
    Result<void> datetime_timestamp_to_datetime(ApiInvocation& invocation);
    Result<void> datetime_is_leap_year(ApiInvocation& invocation);
    Result<void> datetime_get_days_per_month(ApiInvocation& invocation);
    Result<void> string_search_rchar(ApiInvocation& invocation);
    Result<void> string_utf8_decode(ApiInvocation& invocation);
    Result<void> string_utf8_length(ApiInvocation& invocation);
    Result<void> strint_to_uint64(ApiInvocation& invocation);
    Result<void> input_get_key_name(ApiInvocation& invocation);
    Result<void> input_get_type_name(ApiInvocation& invocation);
    // Lazily materializes a firmware static string in the guest heap and
    // caches the pointer — const-char* firmware answers must stay valid for
    // the rest of the run because apps may hold them indefinitely.
    Result<std::uint32_t> materialize_static_string(GuestMemory& memory, const char* text);
    Result<void> locale_format_time(ApiInvocation& invocation);
    Result<void> locale_format_date(ApiInvocation& invocation);
    Result<void> locale_enum(ApiInvocation& invocation);
    Result<void> pseudo_thread_id(ApiInvocation& invocation);

    HandleTable* handles_;
    GuestHeap* heap_;
    GuestWorkQueue* work_queue_;
    std::uint32_t executing_thread_handle_ = 0;
    // The main context is not scheduled through a HandleTable ThreadObject,
    // but firmware still gives it per-thread stdio metadata. This object is
    // host-side metadata only; it is never exposed as a thread handle.
    std::shared_ptr<ThreadObject> main_thread_object_ = std::make_shared<ThreadObject>();
    // Software kernel-lock state only: narval service calls are not preempted,
    // but keeping the state preserves the firmware-visible previous/new lock
    // return contract (furi/core/kernel.c:39-119).
    std::int32_t kernel_lock_state_ = 0;
    PeripheralService* peripherals_ = nullptr;
    GuestInvoker* invoker_ = nullptr;
    std::uint32_t input_pubsub_handle_ = 0;
    std::uint32_t power_pubsub_handle_ = 0;
    std::uint32_t power_record_ptr_ = 0;
    std::uint32_t notification_record_ptr_ = 0;
    std::uint32_t notification_pubsub_handle_ = 0;
    void process_power_api_message(const std::vector<std::byte>& message, ApiInvocation& invocation);
    void process_bt_api_message(const std::vector<std::byte>& message, ApiInvocation& invocation);
    bool bt_enabled_ = true;
    bool otg_enabled_ = false;
    // Records created by the guest itself via furi_record_create: open must
    // hand back the very data pointer it registered (cross-app data sharing).
    std::unordered_map<std::string, std::uint32_t> guest_records_;
    // Unknown firmware-service records materialize as zeroed guest-memory
    // structs (apps dereference internal layouts; a handle here is a crash).
    std::unordered_map<std::string, std::uint32_t> materialized_records_;
    std::uint32_t filler_record_ptr_ = 0;
    // Cache for materialize_static_string: firmware static strings live for
    // the whole run, so each unique text is allocated exactly once.
    std::unordered_map<std::string, std::uint32_t> static_strings_;
    std::uint32_t input_sequence_ = 1;
    std::uint32_t current_tick_ = 0;
    std::uint32_t log_level_ = 6; // FuriLogLevelDefault
};

} // namespace narval
