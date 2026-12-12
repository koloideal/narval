#include <narval/application/runtime_catalog.h>

#include <filesystem>
#include <narval/memory/guest_heap.h>
#include <narval/memory/handle_table.h>
#include <narval/memory/segmented_guest_memory.h>
#include <narval/runtime/guest_work_queue.h>
#include <narval/services/furi_service.h>
#include <narval/services/gui_service.h>
#include <narval/services/infrared_service.h>
#include <narval/services/bt_service.h>
#include <narval/services/subghz_service.h>
#include <narval/services/nfc_service.h>
#include <narval/services/libc_service.h>
#include <narval/services/notification_service.h>
#include <narval/services/storage_service.h>
#include <narval/storage/virtual_filesystem.h>

namespace narval {
namespace {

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
            "gpio_ext_pc4"}) {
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
        {"furi_hal_spi_preset_2edge_low_8m", 40},
        {"furi_hal_spi_preset_1edge_low_8m", 40},
        {"furi_hal_spi_preset_1edge_low_4m", 40},
        {"furi_hal_spi_preset_1edge_low_16m", 40},
        {"furi_hal_spi_preset_1edge_low_2m", 40},
        {"usbd_devfs", 64},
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

Result<ApiCatalog> build_runtime_catalog() {
    SegmentedGuestMemory memory;
    auto heap_result = GuestHeap::create(memory, GuestPtr{0x20000000}, 64 * 1024);
    if(!heap_result) {
        return Result<ApiCatalog>::failure(heap_result.error());
    }
    auto heap = std::move(heap_result.value());

    ApiDispatcher dispatcher;
    HandleTable handles;
    GuestWorkQueue work_queue;

    LibcService libc{heap};
    auto registered = libc.register_handlers(dispatcher);
    if(!registered) return Result<ApiCatalog>::failure(registered.error());

    FuriService furi{handles, heap, work_queue};
    registered = furi.register_handlers(dispatcher);
    if(!registered) return Result<ApiCatalog>::failure(registered.error());

    GuiService gui{handles, work_queue, heap};
    registered = gui.register_handlers(dispatcher);
    if(!registered) return Result<ApiCatalog>::failure(registered.error());

    NotificationService notification;
    registered = notification.register_handlers(dispatcher);
    if(!registered) return Result<ApiCatalog>::failure(registered.error());

    InfraredService infrared{work_queue, heap};
    registered = infrared.register_handlers(dispatcher);
    if(!registered) return Result<ApiCatalog>::failure(registered.error());

    BtService bt{handles};
    registered = bt.register_handlers(dispatcher);
    if(!registered) return Result<ApiCatalog>::failure(registered.error());

    SubGhzService subghz{handles};
    registered = subghz.register_handlers(dispatcher);
    if(!registered) return Result<ApiCatalog>::failure(registered.error());

    VirtualFilesystem vfs{std::filesystem::temp_directory_path() / "narval-catalog-probe"};

    NfcService nfc{handles, heap, vfs, work_queue};
    registered = nfc.register_handlers(dispatcher);
    if(!registered) return Result<ApiCatalog>::failure(registered.error());

    StorageService storage{handles, vfs};
    registered = storage.register_handlers(dispatcher);
    if(!registered) return Result<ApiCatalog>::failure(registered.error());

    ApiCatalog catalog{ApiProfile{"narval-runtime", 0, 0}};
    for(const std::string& name : dispatcher.handler_names()) {
        ApiSymbolDescription symbol;
        symbol.name = name;
        symbol.kind = ApiSymbolKind::Function;
        symbol.availability = ApiSymbolAvailability::Implemented;
        auto added = catalog.register_symbol(symbol);
        if(!added) return Result<ApiCatalog>::failure(added.error());
    }
    register_gpio_symbols(catalog);
    register_notification_sequences(catalog);
    register_misc_variables(catalog);
    register_gpio_ext_pins(catalog);
    register_extra_firmware_variables(catalog);
    register_note_variables(catalog);
    register_bus_variables(catalog);
    return Result<ApiCatalog>::success(std::move(catalog));
}

} // namespace narval
