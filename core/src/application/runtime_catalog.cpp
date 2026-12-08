#include <narval/application/runtime_catalog.h>

#include <filesystem>
#include <narval/memory/guest_heap.h>
#include <narval/memory/handle_table.h>
#include <narval/memory/segmented_guest_memory.h>
#include <narval/runtime/guest_work_queue.h>
#include <narval/services/furi_service.h>
#include <narval/services/gui_service.h>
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

    FuriService furi{handles, heap};
    registered = furi.register_handlers(dispatcher);
    if(!registered) return Result<ApiCatalog>::failure(registered.error());

    GuiService gui{handles, work_queue, heap};
    registered = gui.register_handlers(dispatcher);
    if(!registered) return Result<ApiCatalog>::failure(registered.error());

    NotificationService notification;
    registered = notification.register_handlers(dispatcher);
    if(!registered) return Result<ApiCatalog>::failure(registered.error());

    VirtualFilesystem vfs{std::filesystem::temp_directory_path() / "narval-catalog-probe"};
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
    return Result<ApiCatalog>::success(std::move(catalog));
}

} // namespace narval
