#include <narval/application/runtime_catalog.h>

#include <filesystem>
#include <narval/memory/guest_heap.h>
#include <narval/memory/handle_table.h>
#include <narval/memory/segmented_guest_memory.h>
#include <narval/runtime/guest_work_queue.h>
#include <narval/services/kernel/furi_service.h>
#include <narval/services/gui/gui_service.h>
#include <narval/services/hardware/infrared_service.h>
#include <narval/services/hardware/bt_service.h>
#include <narval/services/hardware/subghz_service.h>
#include <narval/services/hardware/lfrfid_service.h>
#include <narval/services/hardware/nfc_service.h>
#include <narval/services/kernel/libc_service.h>
#include <narval/services/system/notification_service.h>
#include <narval/services/hardware/peripheral_service.h>
#include <narval/services/system/storage_service.h>
#include <narval/services/system/firmware_assets.h>
#include <narval/storage/virtual_filesystem.h>

namespace narval {

namespace {

void register_variable(
    ApiCatalog& catalog,
    const char* name,
    std::size_t backing_size,
    std::size_t backing_alignment = 4) {
    ApiSymbolDescription variable;
    variable.name = name;
    variable.kind = ApiSymbolKind::Variable;
    variable.availability = ApiSymbolAvailability::Implemented;
    variable.backing_size = backing_size;
    variable.backing_alignment = backing_alignment;
    // Duplicate registrations lose silently by design: extracted firmware
    // tables win over the hand-maintained extras below them.
    (void)catalog.register_symbol(variable);
}

} // namespace

// Single source of truth for every variable symbol the runtime implements,
// shared by the running host and the static compatibility probe. Icon,
// notification message and notification sequence tables are extracted
// verbatim from the official firmware image (tools/extract_firmware_icons.py)
// — hand-maintained lists used to drift behind firmware reality, which made
// the static report pessimistic and the runtime backing content empty.
void register_runtime_variable_symbols(ApiCatalog& catalog) {
    for(const char* gpio_name : {
            "gpio_button_up",
            "gpio_button_down",
            "gpio_button_right",
            "gpio_button_left",
            "gpio_button_ok",
            "gpio_button_back"}) {
        register_variable(catalog, gpio_name, 8);
    }

    // lfrfid_protocols: array of 26 ProtocolBase pointers — content
    // materialized by LfrRfidService::populate_variables at load.
    register_variable(catalog, "lfrfid_protocols", 26 * 4);
    // subghz_protocol_registry: backing only needs to exist — the registry
    // query api answers host-side.
    register_variable(catalog, "subghz_protocol_registry", 16);

    // Complete firmware-exported GpioPin variable set (targets/f7
    // api_symbols.csv, all `const GpioPin` exports). Apps bit-bang through
    // pin->port->BSRR inline — a missing backing faults deep inside the app
    // instead of being absorbed by the MMIO window (usping crash).
    for(const char* pin_name : {
            "gpio_cc1101_g0",
            "gpio_display_cs",
            "gpio_display_di",
            "gpio_display_rst_n",
            "gpio_ext_pa4",
            "gpio_ext_pa6",
            "gpio_ext_pa7",
            "gpio_ext_pb2",
            "gpio_ext_pb3",
            "gpio_ext_pc0",
            "gpio_ext_pc1",
            "gpio_ext_pc3",
            "gpio_i2c_power_scl",
            "gpio_i2c_power_sda",
            "gpio_ibutton",
            "gpio_infrared_rx",
            "gpio_infrared_tx",
            "gpio_nfc_cs",
            "gpio_nfc_irq_rfid_pull",
            "gpio_periph_power",
            "gpio_rfid_carrier",
            "gpio_rfid_carrier_out",
            "gpio_rfid_data_in",
            "gpio_rf_sw_0",
            "gpio_sdcard_cd",
            "gpio_sdcard_cs",
            "gpio_speaker",
            "gpio_spi_d_miso",
            "gpio_spi_d_mosi",
            "gpio_spi_d_sck",
            "gpio_spi_r_miso",
            "gpio_spi_r_mosi",
            "gpio_spi_r_sck",
            "gpio_subghz_cs",
            "gpio_swclk",
            "gpio_swdio",
            "gpio_usart_rx",
            "gpio_usart_tx",
            "gpio_usb_dm",
            "gpio_usb_dp",
            "gpio_vibro"}) {
        register_variable(catalog, pin_name, 8);
    }

    // Firmware-extracted tables: exact backing sizes per symbol.
    for(std::uint32_t i = 0; i < firmware_icons_count(); ++i) {
        // struct Icon: u16 w, u16 h, u8 frames, u8 rate, pad, u32 frames_ptr
        register_variable(catalog, firmware_icons()[i].name, 12);
    }
    for(std::uint32_t i = 0; i < firmware_messages_count(); ++i) {
        register_variable(catalog, firmware_messages()[i].name, 16);
    }
    for(std::uint32_t i = 0; i < firmware_sequences_count(); ++i) {
        const auto& sequence = firmware_sequences()[i];
        register_variable(catalog, sequence.name, (sequence.count + 1) * 4);
    }

    // Plugin host applications pass firmware_api_interface to
    // flipper_application_alloc; narval resolves plugin imports through its
    // own catalog, so the backing content is never read — only the symbol
    // must exist for the import to resolve.
    register_variable(catalog, "firmware_api_interface", 4);

    // Hand-maintained extras the extraction does not cover: ctype table,
    // brightness force-settings (cfm/cfw variants) and the bus/struct
    // registry guests dereference directly.
    for(const char* variable_name : {
            "message_force_display_brightness_setting_1f",
            "message_force_volume_setting_1f",
            "message_force_speaker_volume_setting_1f",
            "message_vibro_force"}) {
        register_variable(catalog, variable_name, 16);
    }
    register_variable(catalog, "_ctype_", 260);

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
        {"usb_cdc_single", 128},
        {"usb_cdc_dual", 128},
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
        register_variable(catalog, name, size);
    }
}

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

    PeripheralService peripherals{handles, heap, work_queue};
    registered = peripherals.register_handlers(dispatcher);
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

    InfraredService infrared{work_queue, heap, handles};
    registered = infrared.register_handlers(dispatcher);
    if(!registered) return Result<ApiCatalog>::failure(registered.error());

    BtService bt{handles, heap, work_queue};
    registered = bt.register_handlers(dispatcher);
    if(!registered) return Result<ApiCatalog>::failure(registered.error());

    SubGhzService subghz{handles};
    registered = subghz.register_handlers(dispatcher);
    if(!registered) return Result<ApiCatalog>::failure(registered.error());

    LfrRfidService lfrfid{handles, heap};
    registered = lfrfid.register_handlers(dispatcher);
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
    register_runtime_variable_symbols(catalog);
    return Result<ApiCatalog>::success(std::move(catalog));
}

} // namespace narval
