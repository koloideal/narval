#include <algorithm>
#include <narval/application/runtime_host.h>
#include <narval/loader/fap_assets.h>
#include <narval/application/input_press_model.h>

#include <narval/memory/guest_heap.h>
#include <narval/services/furi_service.h>
#include <narval/services/gui_service.h>
#include <narval/services/input_hardware_service.h>
#include <narval/services/libc_service.h>
#include <narval/services/infrared_service.h>
#include <narval/services/bt_service.h>
#include <narval/services/subghz_service.h>
#include <narval/services/nfc_service.h>
#include <narval/services/notification_service.h>
#include <narval/services/storage_service.h>
#include <narval/services/peripheral_service.h>
#include <narval/storage/virtual_filesystem.h>
#include <narval/runtime/guest_invoker.h>
#include <utility>

#ifdef NARVAL_WITH_UNICORN
#include <narval/cpu/unicorn_cpu_engine.h>
#endif

namespace narval {
namespace {

Error host_error(ErrorCode code, std::string message) {
    return Error::make(code, "runtime host: " + std::move(message));
}

void register_gpio_symbols(ApiCatalog& catalog) {
    for(const char* gpio_name : {
            "gpio_button_up",
            "gpio_button_down",
            "gpio_button_right",
            "gpio_button_left",
            "gpio_button_ok",
            "gpio_button_back"}) {
        ApiSymbolDescription gpio;
        gpio.name = gpio_name;
        gpio.kind = ApiSymbolKind::Variable;
        gpio.availability = ApiSymbolAvailability::Implemented;
        gpio.backing_size = 8;
        gpio.backing_alignment = 4;
        (void)catalog.register_symbol(gpio);
    }
}


void register_notification_sequences(ApiCatalog& catalog) {
    for(const char* sequence_name : {
            "sequence_success",
            "sequence_error",
            "sequence_display_backlight_enforce_auto",
            "sequence_display_backlight_enforce_on",
            "sequence_display_backlight_off",
            "sequence_single_vibro",
            "sequence_double_vibro",
            "sequence_blink_start_blue",
            "sequence_blink_start_red",
            "sequence_blink_start_green",
            "sequence_blink_start_magenta",
            "sequence_blink_start_cyan",
            "sequence_blink_start_yellow",
            "sequence_blink_stop",
            "sequence_reset_rgb",
            "sequence_blink_blue_100",
            "sequence_blink_red_100",
            "sequence_blink_green_100",
            "sequence_charged",
            "sequence_charging",
            "sequence_not_charging",
            "sequence_flipper_garage_door_close",
            "sequence_flipper_garage_door_open"}) {
        ApiSymbolDescription sequence;
        sequence.name = sequence_name;
        sequence.kind = ApiSymbolKind::Variable;
        sequence.availability = ApiSymbolAvailability::Implemented;
        sequence.backing_size = 64;
        sequence.backing_alignment = 4;
        (void)catalog.register_symbol(sequence);
    }
}


void register_misc_variables(ApiCatalog& catalog) {
    for(const char* variable_name : {
            "message_sound_off",
            "message_vibro_off",
            "message_vibro_on",
            "message_delay_50",
            "message_delay_100",
            "message_green_255",
            "message_green_0",
            "message_red_255",
            "message_red_0",
            "message_blue_255",
            "message_blue_0",
            "message_display_backlight_on",
            "message_display_backlight_off",
            "message_force_display_brightness_setting_1f"}) {
        ApiSymbolDescription variable;
        variable.name = variable_name;
        variable.kind = ApiSymbolKind::Variable;
        variable.availability = ApiSymbolAvailability::Implemented;
        variable.backing_size = 16;
        variable.backing_alignment = 4;
        (void)catalog.register_symbol(variable);
    }
    ApiSymbolDescription ctype;
    ctype.name = "_ctype_";
    ctype.kind = ApiSymbolKind::Variable;
    ctype.availability = ApiSymbolAvailability::Implemented;
    ctype.backing_size = 260;
    ctype.backing_alignment = 4;
    (void)catalog.register_symbol(ctype);
}


void register_gpio_ext_pins(ApiCatalog& catalog) {
    for(const char* pin_name : {
            "gpio_ext_pc3",
            "gpio_ext_pc1",
            "gpio_ext_pc0",
            "gpio_ext_pb13",
            "gpio_ext_pb14",
            "gpio_ext_pa7",
            "gpio_ext_pa6",
            "gpio_ext_pa4",
            "gpio_ext_pb3",
            "gpio_ext_pb2",
            "gpio_ext_pb7",
            "gpio_ext_pc5",
            "gpio_ext_pc4",
            // Firmware resource GpioPin objects (furi_hal_resources.c) — apps
            // dereference them for raw MMIO and bit-bang drivers.
            "gpio_button_up", "gpio_button_down", "gpio_button_right",
            "gpio_button_left", "gpio_button_ok", "gpio_button_back",
            "gpio_swdio", "gpio_swclk", "gpio_vibro", "gpio_ibutton",
            "gpio_cc1101_g0", "gpio_rf_sw_0", "gpio_subghz_cs",
            "gpio_display_cs", "gpio_display_rst_n", "gpio_display_di",
            "gpio_sdcard_cs", "gpio_sdcard_cd", "gpio_nfc_cs",
            "gpio_spi_d_miso", "gpio_spi_d_mosi", "gpio_spi_d_sck",
            "gpio_spi_r_miso", "gpio_spi_r_mosi", "gpio_spi_r_sck",
            "gpio_nfc_irq_rfid_pull", "gpio_rfid_carrier_out",
            "gpio_rfid_data_in", "gpio_rfid_carrier",
            "gpio_infrared_rx", "gpio_infrared_tx",
            "gpio_usart_tx", "gpio_usart_rx",
            "gpio_i2c_power_sda", "gpio_i2c_power_scl",
            "gpio_speaker", "gpio_periph_power",
            "gpio_usb_dm", "gpio_usb_dp"}) {
        ApiSymbolDescription pin;
        pin.name = pin_name;
        pin.kind = ApiSymbolKind::Variable;
        pin.availability = ApiSymbolAvailability::Implemented;
        pin.backing_size = 8;
        pin.backing_alignment = 4;
        (void)catalog.register_symbol(pin);
    }
}


void register_extra_firmware_variables(ApiCatalog& catalog) {
    for(const char* variable_name : {
            "sequence_display_backlight_on",
            "sequence_display_backlight_off_variant",
            "message_do_not_reset",
            "message_blink_start_show",
            "message_blink_stop",
            "message_force_volume_setting_1f",
            "message_force_speaker_volume_setting_1f",
            "message_vibro_force"}) {
        ApiSymbolDescription variable;
        variable.name = variable_name;
        variable.kind = ApiSymbolKind::Variable;
        variable.availability = ApiSymbolAvailability::Implemented;
        variable.backing_size = 16;
        variable.backing_alignment = 4;
        (void)catalog.register_symbol(variable);
    }
}


void register_bus_variables(ApiCatalog& catalog) {
    // Firmware bus structs guests dereference directly: spi bus handles carry
    // GpioPin pointers apps poke via raw MMIO (CS toggling in nrf24 drivers).
    const std::pair<const char*, std::size_t> sizes[] = {
        {"furi_hal_spi_bus_handle_external", 24},
        {"furi_hal_spi_bus_handle_subghz", 24},
        {"furi_hal_spi_bus_handle_nfc", 24},
        {"furi_hal_spi_bus_handle_display", 24},
        {"furi_hal_spi_bus_handle_sd_fast", 24},
        {"furi_hal_spi_bus_handle_sd_slow", 24},
        {"furi_hal_spi_bus_r", 12},
        {"furi_hal_spi_bus_d", 12},
        {"furi_hal_i2c_handle_external", 8},
        {"furi_hal_i2c_handle_power", 8},
        {"furi_hal_i2c_bus_external", 12},
        {"furi_hal_i2c_bus_power", 12},
        {"gpio_pins", 180}, // 15 GpioPinRecord * 12 bytes
        {"gpio_pins_count", 4},
        {"input_pins", 96}, // 6 InputPin * 16 bytes
        {"input_pins_count", 4},
        {"usb_hid", 128},
        {"usb_cdc", 128},
        {"usb_serial", 128},
        // usbd_devfs is an exported struct usbd_driver vtable (data symbol),
        // not a function — populated with noop thunks in populate_variables.
        {"usbd_devfs", 64},
        {"furi_hal_spi_preset_2edge_low_8m", 40},
        {"furi_hal_spi_preset_1edge_low_8m", 40},
        {"furi_hal_spi_preset_1edge_low_4m", 40},
        {"furi_hal_spi_preset_1edge_low_16m", 40},
        {"furi_hal_spi_preset_1edge_low_2m", 40},
        // Firmware app-registry tables (applications.h). Apps iterate them
        // with the matching *_COUNT — zero-filled count means "no apps" and
        // the array body is never indexed.
        {"FLIPPER_APPS", 32},
        {"FLIPPER_APPS_COUNT", 4},
        {"FLIPPER_EXTERNAL_APPS", 16},
        {"FLIPPER_EXTERNAL_APPS_COUNT", 4},
        {"FLIPPER_SERVICES", 32},
        {"FLIPPER_SERVICES_COUNT", 4},
        {"FLIPPER_SYSTEM_APPS", 32},
        {"FLIPPER_SYSTEM_APPS_COUNT", 4},
        {"FLIPPER_DEBUG_APPS", 32},
        {"FLIPPER_DEBUG_APPS_COUNT", 4},
        {"FLIPPER_ON_SYSTEM_START", 8},
        {"FLIPPER_ON_SYSTEM_START_COUNT", 4},
        {"FLIPPER_ARCHIVE", 24},
        {"FLIPPER_AUTORUN_APP_NAME", 16},
        // Community firmware (Momentum/unleashed) settings struct.
        {"cfw_settings", 256},
    };
    for(const auto& [name, size] : sizes) {
        ApiSymbolDescription variable;
        variable.name = name;
        variable.kind = ApiSymbolKind::Variable;
        variable.availability = ApiSymbolAvailability::Implemented;
        variable.backing_size = size;
        variable.backing_alignment = 4;
        (void)catalog.register_symbol(variable);
    }
}

void register_note_variables(ApiCatalog& catalog) {
    for(const char* variable_name : {
            "message_note_c2",
            "message_note_cs2",
            "message_note_d2",
            "message_note_ds2",
            "message_note_e2",
            "message_note_f2",
            "message_note_fs2",
            "message_note_g2",
            "message_note_gs2",
            "message_note_a2",
            "message_note_as2",
            "message_note_b2",
            "message_note_c3",
            "message_note_cs3",
            "message_note_d3",
            "message_note_ds3",
            "message_note_e3",
            "message_note_f3",
            "message_note_fs3",
            "message_note_g3",
            "message_note_gs3",
            "message_note_a3",
            "message_note_as3",
            "message_note_b3",
            "message_note_c4",
            "message_note_cs4",
            "message_note_d4",
            "message_note_ds4",
            "message_note_e4",
            "message_note_f4",
            "message_note_fs4",
            "message_note_g4",
            "message_note_gs4",
            "message_note_a4",
            "message_note_as4",
            "message_note_b4",
            "message_note_c5",
            "message_note_cs5",
            "message_note_d5",
            "message_note_ds5",
            "message_note_e5",
            "message_note_f5",
            "message_note_fs5",
            "message_note_g5",
            "message_note_gs5",
            "message_note_a5",
            "message_note_as5",
            "message_note_b5",
            "message_note_c6",
            "message_note_cs6",
            "message_note_d6",
            "message_note_ds6",
            "message_note_e6",
            "message_note_f6",
            "message_note_fs6",
            "message_note_g6",
            "message_note_gs6",
            "message_note_a6",
            "message_note_as6",
            "message_note_b6",
            "message_note_c7",
            "message_note_cs7",
            "message_note_d7",
            "message_note_ds7",
            "message_note_e7",
            "message_note_f7",
            "message_note_fs7",
            "message_note_g7",
            "message_note_gs7",
            "message_note_a7",
            "message_note_as7",
            "message_note_b7"}) {
        ApiSymbolDescription variable;
        variable.name = variable_name;
        variable.kind = ApiSymbolKind::Variable;
        variable.availability = ApiSymbolAvailability::Implemented;
        variable.backing_size = 8;
        variable.backing_alignment = 4;
        (void)catalog.register_symbol(variable);
    }
}

} // namespace

struct RuntimeHost::Impl {
    RuntimeHostOptions options;

#ifdef NARVAL_WITH_UNICORN
    std::unique_ptr<UnicornCpuEngine> engine;
#endif
    ApiCatalog catalog{ApiProfile{"narval-bootstrap", 0, 0}};


    ApiDispatcher dispatcher;
    HandleTable handles;
    GuestWorkQueue work_queue;

    std::unique_ptr<RuntimeSession> session;
    std::unique_ptr<LibcService> libc;
    std::unique_ptr<FuriService> furi;
    std::unique_ptr<GuiService> gui;
    std::unique_ptr<NotificationService> notification;
    std::unique_ptr<InfraredService> infrared;
    std::unique_ptr<NfcService> nfc;
    std::unique_ptr<BtService> bt;
    std::unique_ptr<SubGhzService> subghz;
    std::unique_ptr<PeripheralService> peripherals;
    std::unique_ptr<VirtualFilesystem> vfs;
    std::unique_ptr<StorageService> storage;
    std::unique_ptr<GuestInvoker> sync_invoker;
    std::filesystem::path temp_storage_root;
    InputHardwareService input_hardware;
    InputPressModel input_press_model;

    std::uint32_t time_ms = 0;
    std::optional<std::uint32_t> final_return_value;
    bool trace = false;
};
struct HostSyncInvoker : GuestInvoker {
    RuntimeSession* session = nullptr;

    Result<std::uint32_t> invoke_sync(
        std::uint32_t function,
        std::array<std::uint32_t, 4> args,
        std::uint8_t arg_count) override {
        if(session == nullptr) {
            return Result<std::uint32_t>::failure(Error::make(
                ErrorCode::InvalidArgument, "sync invoke without a session"));
        }
        if(depth >= 4) {
            return Result<std::uint32_t>::failure(Error::make(
                ErrorCode::Unsupported, "sync guest invocation recursion limit"));
        }
        if(stacks[depth] == 0) {
            auto allocation = session->heap().allocate(2048, 8);
            if(!allocation) return Result<std::uint32_t>::failure(allocation.error());
            stacks[depth] = allocation.value().value;
        }
        CpuContext context;
        context.pc = function;
        context.lr = session->magic_return_pc() | 1u;
        context.sp = (stacks[depth] + 2048u) & ~7u;
        for(std::uint8_t i = 0; i < arg_count && i < 4; ++i) context.r[i] = args[i];

        ++depth;
        // Nested contexts are resumable for pure budget exhaustion: the slice
        // loop continues the captured cpu state exactly like the scheduler
        // time-slices the main context. A hard total cap still protects
        // against guest infinite loops; genuine blocking inside a nested
        // callback remains unsupported and surfaces as budget exhaustion.
        constexpr std::uint64_t slice_budget = 200000;
        constexpr std::uint64_t total_budget_cap = 2000000;
        std::uint64_t total_executed = 0;
        RuntimeSliceStatus status = RuntimeSliceStatus::Suspended;
        while(status == RuntimeSliceStatus::Suspended && total_executed < total_budget_cap) {
            auto result = session->run_context_slice(context, slice_budget);
            if(!result) {
                --depth;
                return Result<std::uint32_t>::failure(result.error());
            }
            total_executed += result.value().instructions_executed;
            status = result.value().status;
        }
        --depth;
        if(status != RuntimeSliceStatus::Finished) {
            return Result<std::uint32_t>::failure(Error::make(
                ErrorCode::Unsupported,
                "sync guest callback did not finish within its budget"));
        }
        return Result<std::uint32_t>::success(context.r[0]);
    }

    std::array<std::uint32_t, 4> stacks{};
    std::uint32_t depth = 0;
};


Result<std::unique_ptr<RuntimeHost>> RuntimeHost::create(RuntimeHostOptions options) {
#ifdef NARVAL_WITH_UNICORN
    auto host = std::unique_ptr<RuntimeHost>(new RuntimeHost());
    host->impl_ = std::make_unique<Impl>();
    host->impl_->options = options;

    auto engine_result = UnicornCpuEngine::create();
    if(!engine_result) {
        return Result<std::unique_ptr<RuntimeHost>>::failure(host_error(
            engine_result.error().code,
            engine_result.error().message));
    }
    host->impl_->engine = std::move(engine_result.value());

    register_gpio_symbols(host->impl_->catalog);
    register_notification_sequences(host->impl_->catalog);
    register_misc_variables(host->impl_->catalog);
    register_gpio_ext_pins(host->impl_->catalog);
    register_extra_firmware_variables(host->impl_->catalog);
    register_note_variables(host->impl_->catalog);
    register_bus_variables(host->impl_->catalog);
    host->impl_->dispatcher.set_fallback_handler([](ApiInvocation& invocation) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    });
    return Result<std::unique_ptr<RuntimeHost>>::success(std::move(host));
#else
    (void)options;
    return Result<std::unique_ptr<RuntimeHost>>::failure(host_error(
        ErrorCode::Unsupported,
        "runtime host requires NARVAL_WITH_UNICORN=ON"));
#endif
}

RuntimeHost::~RuntimeHost() = default;

Result<void> RuntimeHost::load_fap(std::span<const std::byte> fap_bytes, FapLoadOptions load_options) {
#ifdef NARVAL_WITH_UNICORN
    auto session_result = RuntimeSession::create(
        fap_bytes,
        *impl_->engine,
        impl_->engine->memory(),
        impl_->catalog,
        impl_->dispatcher,
        load_options);
    if(!session_result) {
        return Result<void>::failure(session_result.error());
    }
    impl_->session = std::move(session_result.value());

    // Peripheral MMIO windows go up before any guest code runs: applications
    // may touch hardware registers during static init.
    impl_->peripherals = std::make_unique<PeripheralService>(
        impl_->handles, impl_->session->heap(), impl_->work_queue);
    auto peripherals_attached = impl_->peripherals->attach(*impl_->engine);
    if(!peripherals_attached) return peripherals_attached;
    auto peripherals_registered = impl_->peripherals->register_handlers(impl_->dispatcher);
    if(!peripherals_registered) return peripherals_registered;

    impl_->libc = std::make_unique<LibcService>(impl_->session->heap());
    auto libc_registered = impl_->libc->register_handlers(impl_->dispatcher);
    if(!libc_registered) return libc_registered;

    impl_->furi = std::make_unique<FuriService>(impl_->handles, impl_->session->heap(), impl_->work_queue);
    impl_->furi->set_peripherals(impl_->peripherals.get());
    auto furi_registered = impl_->furi->register_handlers(impl_->dispatcher);
    if(!furi_registered) return furi_registered;

    impl_->gui = std::make_unique<GuiService>(impl_->handles, impl_->work_queue, impl_->session->heap());
    auto gui_registered = impl_->gui->register_handlers(impl_->dispatcher);
    if(!gui_registered) return gui_registered;

    if(impl_->options.storage_root.empty()) {
        impl_->temp_storage_root = std::filesystem::temp_directory_path() / "narval-storage";
    }
    const auto root = impl_->options.storage_root.empty()
        ? impl_->temp_storage_root
        : impl_->options.storage_root;
    impl_->vfs = std::make_unique<VirtualFilesystem>(root);

    // Firmware derives the appid from the fap filename; callers pass it via
    // load options, the lowercased manifest name is the fallback.
    std::string appid = load_options.appid;
    if(appid.empty()) {
        appid = impl_->session->image().package.manifest.name;
        for(auto& ch : appid) {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if(ch == ' ') ch = '_';
        }
    }
    impl_->vfs->set_appid(appid);

    if(!load_options.appid.empty() || !appid.empty()) {
        auto extracted = extract_fap_assets(
            impl_->session->image().package.elf,
            fap_bytes,
            impl_->vfs->host_root(),
            appid);
        if(!extracted) {
            // Asset extraction failure is non-fatal: apps without assets are
            // unaffected, apps with them show their own error handling.
        }
    }

    impl_->storage = std::make_unique<StorageService>(impl_->handles, *impl_->vfs);
    auto storage_registered = impl_->storage->register_handlers(impl_->dispatcher);
    if(!storage_registered) return storage_registered;

    impl_->notification = std::make_unique<NotificationService>();
    impl_->notification->set_time_ms(impl_->time_ms);
    impl_->infrared = std::make_unique<InfraredService>(impl_->work_queue, impl_->session->heap());
    auto infrared_registered = impl_->infrared->register_handlers(impl_->dispatcher);
    if(!infrared_registered) return infrared_registered;

    impl_->nfc = std::make_unique<NfcService>(impl_->handles, impl_->session->heap(), *impl_->vfs, impl_->work_queue);
    auto nfc_registered = impl_->nfc->register_handlers(impl_->dispatcher);
    if(!nfc_registered) return nfc_registered;

    impl_->bt = std::make_unique<BtService>(impl_->handles);
    auto bt_registered = impl_->bt->register_handlers(impl_->dispatcher);
    if(!bt_registered) return bt_registered;

    impl_->subghz = std::make_unique<SubGhzService>(impl_->handles, &impl_->session->heap());
    auto subghz_registered = impl_->subghz->register_handlers(impl_->dispatcher);
    if(!subghz_registered) return subghz_registered;
    auto notification_registered = impl_->notification->register_handlers(impl_->dispatcher);
    if(!notification_registered) return notification_registered;

    if(!impl_->sync_invoker) {
        impl_->sync_invoker = std::make_unique<HostSyncInvoker>();
        static_cast<HostSyncInvoker*>(impl_->sync_invoker.get())->session = impl_->session.get();
    }
    impl_->gui->set_guest_invoker(impl_->sync_invoker.get());
    impl_->infrared->set_guest_invoker(impl_->sync_invoker.get());

    // Nested callbacks that block inside api calls resolve their waits through
    // the same satisfaction chain as the main context.
    if(impl_->session) {
        GuiService* gui = impl_->gui.get();
        FuriService* furi = impl_->furi.get();
        GuestMemory* memory = impl_->engine ? &impl_->engine->memory() : nullptr;
        impl_->session->wait_satisfier = [furi, gui, memory](const WaitDescriptor& wait, CpuContext& context)
            -> std::optional<std::uint32_t> {
            if(furi) {
                auto satisfied = furi->try_satisfy_wait(wait, context, *memory);
                if(satisfied) return satisfied;
            }
            if(gui) {
                auto satisfied = gui->try_satisfy_wait(wait);
                if(satisfied) return satisfied;
                return gui->try_satisfy_file_browser(wait);
            }
            return std::nullopt;
        };
    }
    if(impl_->storage) {
        auto* vfs_ptr = &impl_->storage->vfs();
        impl_->gui->set_directory_lister([vfs_ptr](const std::string& path) {
            std::vector<FileBrowserEntry> entries;
            entries.push_back(FileBrowserEntry{"..", true});
            auto resolved = vfs_ptr->resolve(path);
            if(!resolved) return entries;
            std::error_code error;
            if(!std::filesystem::is_directory(resolved.value(), error)) return entries;
            std::vector<FileBrowserEntry> directories;
            std::vector<FileBrowserEntry> files;
            for(const auto& item : std::filesystem::directory_iterator(resolved.value(), error)) {
                FileBrowserEntry entry;
                entry.name = item.path().filename().string();
                entry.is_directory = item.is_directory(error);
                if(entry.is_directory) directories.push_back(entry);
                else files.push_back(entry);
            }
            auto by_name = [](const FileBrowserEntry& lhs, const FileBrowserEntry& rhs) {
                return lhs.name < rhs.name;
            };
            std::sort(directories.begin(), directories.end(), by_name);
            std::sort(files.begin(), files.end(), by_name);
            entries.insert(entries.end(), directories.begin(), directories.end());
            entries.insert(entries.end(), files.begin(), files.end());
            return entries;
        });
    }
    if(impl_->furi) {
        auto* furi_ptr = impl_->furi.get();
        impl_->gui->set_string_writer(
            [furi_ptr](std::uint32_t handle, const std::string& text, GuestMemory& memory) {
                return furi_ptr->set_string_content(handle, text, memory).has_value();
            });
        impl_->storage->set_string_writer(
            [furi_ptr](std::uint32_t handle, const std::string& text, GuestMemory& memory) {
                return furi_ptr->set_string_content(handle, text, memory).has_value();
            });
        impl_->storage->set_string_reader(
            [furi_ptr](std::uint32_t handle, GuestMemory& memory) {
                auto content = furi_ptr->read_string_content(handle, memory);
                return content ? content.value() : std::string{};
            });
        impl_->gui->set_string_reader(
            [furi_ptr](std::uint32_t handle, GuestMemory& memory) {
                auto content = furi_ptr->read_string_content(handle, memory);
                return content ? content.value() : std::string{};
            });
    }
    impl_->session->set_guest_work_queue(impl_->work_queue);

    auto hardware_prepared = impl_->input_hardware.prepare(
        impl_->engine->memory(),
        impl_->session->image(),
        *impl_->peripherals);
    if(!hardware_prepared) return hardware_prepared;

    auto variables_populated = impl_->peripherals->populate_variables(
        impl_->session->image(),
        impl_->engine->memory());
    if(!variables_populated) return variables_populated;

    return Result<void>::success();
#else
    (void)fap_bytes;
    (void)load_options;
    return Result<void>::failure(host_error(ErrorCode::Unsupported, "no CPU engine"));
#endif
}

Result<void> RuntimeHost::load_fap(std::span<const std::byte> fap_bytes, ApiResolutionMode mode) {
    FapLoadOptions options;
    options.resolution_mode = mode;
    return load_fap(fap_bytes, options);
}

Result<RuntimeSliceResult> RuntimeHost::pump_once(std::uint64_t max_instructions) {
    if(!impl_->session) {
        return Result<RuntimeSliceResult>::failure(host_error(ErrorCode::InvalidArgument, "no FAP is loaded"));
    }

    // Guest callbacks run first: they are the producers that can satisfy a
    // blocked main context (input events, timer expirations).
    for(std::size_t i = 0; i < impl_->options.work_items_per_pump; ++i) {
        auto pumped = impl_->session->pump_guest_work(impl_->options.callback_instruction_budget);
        if(!pumped) {
            return Result<RuntimeSliceResult>::failure(pumped.error());
        }
        if(!pumped.value()) break;
    }

    // Input/navigation callback results drive the view dispatcher state
    // machine before any wait satisfaction is evaluated.
    if(impl_->gui) {
        impl_->gui->process_callback_results();
    }

    // Cooperative thread scheduling: every started thread gets a bounded
    // slice per pump. Blocked threads are woken when their wait completes.
    if(impl_->furi && impl_->session) {
        for(auto& [thread_handle, thread] : impl_->furi->live_threads()) {
            if(thread->finished) continue;
            if(thread->blocked) {
                if(thread->wait) {
                    auto satisfied = impl_->furi->try_satisfy_wait(
                        *thread->wait,
                        thread->context,
                        impl_->engine->memory());
                    if(satisfied) {
                        impl_->furi->wake_thread(thread, *satisfied);
                    }
                }
                if(thread->blocked) continue;
            }
            if(!thread->started || thread->context.pc == 0) {
                // Initialize the thread context on first execution.
                if(thread->stack_ptr == 0) {
                    auto allocation = impl_->session->heap().allocate(
                        std::max<std::uint32_t>(thread->stack_size, 1024), 8);
                    if(!allocation) continue;
                    thread->stack_ptr = allocation.value().value;
                }
                thread->context.pc = thread->entry;
                thread->context.lr = impl_->session->magic_return_pc() | 1u;
                thread->context.sp = (thread->stack_ptr +
                    static_cast<std::uint32_t>(std::max<std::uint32_t>(thread->stack_size, 1024))) & ~7u;
                thread->context.r[0] = thread->context_arg;
                thread->started = true;
            }
            auto sliced = impl_->session->run_context_slice(thread->context, 1500);
            if(!sliced) continue;
            if(sliced.value().status == RuntimeSliceStatus::Finished) {
                thread->finished = true;
                thread->return_value = static_cast<std::int32_t>(sliced.value().return_value.value_or(0));
            } else if(sliced.value().status == RuntimeSliceStatus::Blocked && sliced.value().wait) {
                impl_->furi->mark_thread_blocked(thread, *sliced.value().wait);
            }
        }
    }

    // Continuation completion: if the main context is blocked, check whether
    // the wait is now satisfiable and resume it with the completion result.
    if(impl_->session->blocked() && impl_->furi) {
        const auto& wait = impl_->session->blocked_wait();
        if(wait) {
            auto satisfied = impl_->furi->try_satisfy_wait(
                *wait,
                impl_->session->main_context(),
                impl_->engine->memory());
            if(!satisfied && impl_->gui) {
                satisfied = impl_->gui->try_satisfy_wait(*wait);
                if(!satisfied) {
                    satisfied = impl_->gui->try_satisfy_file_browser(*wait);
                }
            }
            if(satisfied) {
                auto woken = impl_->session->wake_blocked(*satisfied);
                if(!woken) {
                    return Result<RuntimeSliceResult>::failure(woken.error());
                }
            }
        }
    }

    RuntimeSliceResult result;

    // GUI orchestration is host-side work and must run on every pump
    // regardless of guest execution state: dispatcher-driven applications
    // spend their whole lifetime blocked inside view_dispatcher_run, and an
    // early return here would starve view draw callbacks forever.
    if(impl_->gui) {
        impl_->gui->process_callback_results();
        impl_->gui->pump_redraw(impl_->time_ms);
    }

    // Nfc card-driven orchestration shares the same constraint: poller
    // activation events must flow while the application sits blocked in its
    // dispatcher, so the service pump runs unconditionally on every slice.
    if(impl_->nfc && impl_->engine) {
        impl_->nfc->pump(impl_->engine->memory(), impl_->time_ms);
    }

    if(impl_->session->blocked()) {
        result.status = RuntimeSliceStatus::Blocked;
        result.wait = impl_->session->blocked_wait();
        return Result<RuntimeSliceResult>::success(result);
    }

    auto executed = impl_->session->run_slice(max_instructions);
    if(!executed) return executed;
    result = executed.value();

    if(result.status == RuntimeSliceStatus::Finished && !impl_->final_return_value) {
        impl_->final_return_value = result.return_value.value_or(0);
    }
    return Result<RuntimeSliceResult>::success(result);
}

void RuntimeHost::advance_time(std::uint32_t milliseconds) {
    if(!impl_->furi) return;
    impl_->time_ms += milliseconds;
    impl_->furi->advance_ticks(milliseconds);
    if(impl_->peripherals) impl_->peripherals->advance_time(impl_->time_ms);
    if(impl_->notification) impl_->notification->set_time_ms(impl_->time_ms);
    for(const auto& synthesized : impl_->input_press_model.advance(impl_->time_ms)) {
        impl_->furi->publish_input_event(synthesized.key, synthesized.type);
        if(impl_->gui && impl_->engine) {
            (void)impl_->gui->inject_input(synthesized.key, synthesized.type, impl_->engine->memory());
        }
    }
    for(const auto& expired : impl_->furi->collect_expired_timers()) {
        GuestWorkItem item;
        item.function = GuestPtr{expired.callback};
        item.args = {expired.context, 0, 0, 0};
        item.arg_count = 1;
        item.debug_name = "furi-timer";
        impl_->work_queue.push(std::move(item));
    }
}

std::uint32_t RuntimeHost::current_time_ms() const {
    return impl_->time_ms;
}

Result<bool> RuntimeHost::inject_input(InputKey key, InputType type) {
#ifdef NARVAL_WITH_UNICORN
    if(!impl_->gui || !impl_->engine) {
        return Result<bool>::failure(host_error(ErrorCode::InvalidArgument, "no FAP is loaded"));
    }
    const bool pressed = type == InputType::Press || type == InputType::Long || type == InputType::Repeat;
    auto hardware_updated = impl_->input_hardware.set_button(*impl_->peripherals, key, pressed);
    if(!hardware_updated) {
        return Result<bool>::failure(hardware_updated.error());
    }
    // The firmware input service never emits a bare Press/Release pair for a
    // quick tap: InputTypeShort is published ahead of the Release, and held
    // keys produce Long/Repeat from the press timer. Track physical edges here
    // and synthesize the logical events so applications observing only those
    // types respond to injected input exactly as on hardware.
    bool emit_short_first = false;
    if(type == InputType::Press) {
        impl_->input_press_model.press(key, impl_->time_ms);
    } else if(type == InputType::Release) {
        emit_short_first = impl_->input_press_model.release(key);
    }
    if(emit_short_first) {
        impl_->furi->publish_input_event(key, InputType::Short);
        (void)impl_->gui->inject_input(key, InputType::Short, impl_->engine->memory());
    }
    if(impl_->furi) {
        impl_->furi->publish_input_event(key, type);
    }
    return impl_->gui->inject_input(key, type, impl_->engine->memory());
#else
    (void)key;
    (void)type;
    return Result<bool>::failure(host_error(ErrorCode::Unsupported, "no CPU engine"));
#endif
}

const MonoFramebuffer& RuntimeHost::framebuffer() const {
    return impl_->gui->framebuffer();
}

bool RuntimeHost::loaded() const {
    return impl_->session != nullptr;
}

std::optional<NotificationEffect> RuntimeHost::poll_notification_effect() {
    if(!impl_->notification) return std::nullopt;
    return impl_->notification->poll_effect();
}

LedColor RuntimeHost::led_color() const {
    if(!impl_ || !impl_->notification) return {};
    return impl_->notification->led_color();
}

void RuntimeHost::notify_nfc_card(
    const std::vector<std::uint32_t>& protocols,
    const std::vector<std::uint8_t>& uid,
    std::uint16_t atqa,
    std::uint8_t sak) {
    if(impl_ && impl_->nfc) impl_->nfc->notify_card_detected(protocols, uid, atqa, sak);
}

void RuntimeHost::notify_nfc_card_removed() {
    if(impl_ && impl_->nfc) impl_->nfc->notify_card_removed();
}

std::optional<IrTransmission> RuntimeHost::poll_ir_transmission() {
    if(!impl_ || !impl_->infrared) return std::nullopt;
    return impl_->infrared->poll_transmission();
}

bool RuntimeHost::finished() const {
    return impl_->final_return_value.has_value() ||
        (impl_->session != nullptr && impl_->session->finished());
}

std::optional<std::uint32_t> RuntimeHost::return_value() const {
    return impl_->final_return_value;
}

void RuntimeHost::set_api_trace(bool enabled) {
    impl_->trace = enabled;
}

} // namespace narval
