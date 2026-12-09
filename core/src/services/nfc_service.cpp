#include <narval/services/nfc_service.h>

namespace narval {

namespace {

constexpr std::uint32_t nfc_protocol_invalid = 0xffffffffu;

template<typename T>
std::shared_ptr<T> object_from(HandleTable& handles, ApiInvocation& invocation) {
    return handles.get<T>(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
}

} // namespace

NfcService::NfcService(HandleTable& handles) : handles_(&handles) {
}

Result<void> NfcService::register_handlers(ApiDispatcher& dispatcher) {
    const std::pair<const char*, Result<void> (NfcService::*)(ApiInvocation&)> handlers[] = {
        {"nfc_alloc", &NfcService::nfc_alloc},
        {"nfc_free", &NfcService::nfc_free},
        {"nfc_scanner_alloc", &NfcService::scanner_alloc},
        {"nfc_scanner_free", &NfcService::scanner_free},
        {"nfc_scanner_start", &NfcService::scanner_start},
        {"nfc_scanner_stop", &NfcService::scanner_stop},
        {"nfc_poller_alloc", &NfcService::poller_alloc},
        {"nfc_poller_free", &NfcService::poller_free},
        {"nfc_poller_start", &NfcService::poller_start},
        {"nfc_poller_start_ex", &NfcService::poller_start_ex},
        {"nfc_poller_stop", &NfcService::poller_stop},
        {"nfc_poller_detect", &NfcService::poller_detect},
        {"nfc_poller_get_protocol", &NfcService::poller_get_protocol},
        {"nfc_poller_get_data", &NfcService::poller_get_data},
        {"nfc_listener_alloc", &NfcService::listener_alloc},
        {"nfc_listener_free", &NfcService::listener_free},
        {"nfc_listener_start", &NfcService::listener_start},
        {"nfc_listener_stop", &NfcService::listener_stop},
        {"nfc_device_alloc", &NfcService::device_alloc},
        {"nfc_device_free", &NfcService::device_free},
        {"nfc_device_get_protocol", &NfcService::device_get_protocol},
        {"nfc_device_set_data", &NfcService::device_set_data},
        {"nfc_device_get_data", &NfcService::device_get_data},
        {"nfc_device_get_uid", &NfcService::device_get_uid},
        {"mf_ultralight_alloc", &NfcService::protocol_data_alloc},
        {"mf_ultralight_free", &NfcService::protocol_data_free},
        {"mf_classic_alloc", &NfcService::protocol_data_alloc},
        {"mf_classic_free", &NfcService::protocol_data_free},
        {"iso14443_3a_alloc", &NfcService::protocol_data_alloc},
        {"iso14443_3a_free", &NfcService::protocol_data_free},
        // Idle-field truth for the rest of the surface: detection never
        // succeeds, tx without a card is an error, low-level hal accepts.
        {"nfc_poller_check_presence", &NfcService::return_false},
        {"iso14443_3a_get_uid", &NfcService::return_false},
        {"iso14443_3a_set_uid", &NfcService::nop},
        {"iso14443_3a_set_atqa", &NfcService::nop},
        {"iso14443_3a_set_sak", &NfcService::nop},
        {"iso14443_4a_poller_send_block", &NfcService::return_false},
        {"mf_classic_poller_sync_write_block", &NfcService::return_false},
        {"mf_classic_get_total_sectors_num", &NfcService::return_zero},
        {"nfc_listener_tx", &NfcService::return_false},
        {"nfc_device_load", &NfcService::return_false},
        {"nfc_device_save", &NfcService::return_false},
        {"nfc_device_get_protocol_name", &NfcService::return_null_handle},
    };
    for(const auto& [name, method] : handlers) {
        auto registered = dispatcher.register_handler(name, [this, method](ApiInvocation& invocation) {
            return (this->*method)(invocation);
        });
        if(!registered) return registered;
    }
    return Result<void>::success();
}

Result<void> NfcService::nop(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::return_false(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::return_zero(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::return_null_handle(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::return_invalid_protocol(ApiInvocation& invocation) {
    invocation.set_result_u32(nfc_protocol_invalid);
    return Result<void>::success();
}

Result<void> NfcService::nfc_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<NfcObject>()));
    return Result<void>::success();
}

Result<void> NfcService::nfc_free(ApiInvocation& invocation) {
    handles_->remove(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::scanner_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<ScannerObject>()));
    return Result<void>::success();
}

Result<void> NfcService::scanner_free(ApiInvocation& invocation) {
    handles_->remove(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::scanner_start(ApiInvocation& invocation) {
    auto scanner = object_from<ScannerObject>(*handles_, invocation);
    if(scanner) {
        scanner->callback = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
        scanner->context = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
        scanner->running = true;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::scanner_stop(ApiInvocation& invocation) {
    auto scanner = object_from<ScannerObject>(*handles_, invocation);
    if(scanner) scanner->running = false;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::poller_alloc(ApiInvocation& invocation) {
    auto poller = std::make_shared<PollerObject>();
    poller->protocol = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    invocation.set_result_u32(handles_->insert(poller));
    return Result<void>::success();
}

Result<void> NfcService::poller_free(ApiInvocation& invocation) {
    handles_->remove(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::poller_start(ApiInvocation& invocation) {
    auto poller = object_from<PollerObject>(*handles_, invocation);
    if(poller) {
        poller->callback = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
        poller->context = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
        poller->running = true;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::poller_start_ex(ApiInvocation& invocation) {
    return poller_start(invocation);
}

Result<void> NfcService::poller_stop(ApiInvocation& invocation) {
    auto poller = object_from<PollerObject>(*handles_, invocation);
    if(poller) poller->running = false;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::poller_detect(ApiInvocation& invocation) {
    // No card in the field: detection fails, exactly as on idle hardware.
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::poller_get_protocol(ApiInvocation& invocation) {
    auto poller = object_from<PollerObject>(*handles_, invocation);
    invocation.set_result_u32(poller ? poller->protocol : nfc_protocol_invalid);
    return Result<void>::success();
}

Result<void> NfcService::poller_get_data(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::listener_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<NfcObject>()));
    return Result<void>::success();
}

Result<void> NfcService::listener_free(ApiInvocation& invocation) {
    handles_->remove(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::listener_start(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::listener_stop(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::device_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<DeviceObject>()));
    return Result<void>::success();
}

Result<void> NfcService::device_free(ApiInvocation& invocation) {
    handles_->remove(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::device_get_protocol(ApiInvocation& invocation) {
    auto device = object_from<DeviceObject>(*handles_, invocation);
    invocation.set_result_u32(device ? device->protocol : nfc_protocol_invalid);
    return Result<void>::success();
}

Result<void> NfcService::device_set_data(ApiInvocation& invocation) {
    auto device = object_from<DeviceObject>(*handles_, invocation);
    if(device) {
        device->protocol = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : nfc_protocol_invalid;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::device_get_data(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::device_get_uid(ApiInvocation& invocation) {
    // No data, no uid: null pointer out, as firmware returns for empty data.
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::protocol_data_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<NfcObject>()));
    return Result<void>::success();
}

Result<void> NfcService::protocol_data_free(ApiInvocation& invocation) {
    handles_->remove(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
