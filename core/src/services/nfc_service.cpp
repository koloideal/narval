#include <narval/services/nfc_service.h>

#include <cstdio>
#include <fstream>
#include <sstream>

namespace narval {

namespace {

constexpr std::uint32_t nfc_protocol_invalid = 0xffffffffu;

template<typename T>
std::shared_ptr<T> object_from(HandleTable& handles, ApiInvocation& invocation) {
    return handles.get<T>(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
}

} // namespace

NfcService::NfcService(HandleTable& handles, GuestHeap& heap, VirtualFilesystem& vfs, GuestWorkQueue& work_queue)
    : handles_(&handles), heap_(&heap), vfs_(&vfs), work_queue_(&work_queue) {
}

Result<void> NfcService::register_handlers(ApiDispatcher& dispatcher) {
    const std::pair<const char*, Result<void> (NfcService::*)(ApiInvocation&)> handlers[] = {
        {"nfc_alloc", &NfcService::nfc_alloc},
        {"nfc_free", &NfcService::nfc_free},
        {"nfc_reset", &NfcService::nop},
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
        {"nfc_device_set_uid", &NfcService::device_set_uid},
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
        {"nfc_device_load", &NfcService::device_load},
        {"nfc_device_save", &NfcService::device_save_impl},
        {"nfc_device_get_protocol_name", &NfcService::device_get_protocol_name},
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
        const std::uint32_t handle = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
        if(handle != 0) scanner_handles_.push_back(handle);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void NfcService::notify_card_detected(
    const std::vector<std::uint32_t>& protocols,
    const std::vector<std::uint8_t>& uid,
    std::uint16_t atqa,
    std::uint8_t sak) {
    card_present_ = true;
    card_uid_ = uid;
    (void)atqa;
    (void)sak;
    if(protocols.empty() || work_queue_ == nullptr) return;
    for(std::uint32_t handle : scanner_handles_) {
        auto scanner = handles_->get<ScannerObject>(handle);
        if(!scanner || !scanner->running || scanner->callback == 0) continue;

        // protocols array backing in guest memory — the event carries a
        // pointer into it, so it must outlive the callback.
        auto alloc = heap_->allocate(protocols.size() * 4, 4);
        if(!alloc) continue;
        // note: backing memory write happens via the session memory at pump
        // time — but heap allocations are inside mapped memory, so write
        // through the heap's own memory is unavailable here. instead the
        // array is packed into a stack_payload and copied by the work queue.
        GuestWorkItem item;
        item.function = GuestPtr{scanner->callback};
        // NfcScannerEvent passed by value: 12 bytes in r0-r2, context in r3.
        // type=Detected(0), num, ptr — but ptr must reference guest memory
        // holding the protocol ids. the payload mechanism: the queue copies
        // stack_payload and substitutes payload_arg_marker with its address.
        item.args = {
            0u, // NfcScannerEventTypeDetected
            static_cast<std::uint32_t>(protocols.size()),
            GuestWorkItem::payload_arg_marker,
            scanner->context,
        };
        item.arg_count = 4;
        item.stack_payload.resize(protocols.size() * 4);
        for(std::size_t i = 0; i < protocols.size(); ++i) {
            const std::uint32_t p = protocols[i];
            item.stack_payload[i * 4 + 0] = static_cast<std::byte>(p & 0xff);
            item.stack_payload[i * 4 + 1] = static_cast<std::byte>((p >> 8) & 0xff);
            item.stack_payload[i * 4 + 2] = static_cast<std::byte>((p >> 16) & 0xff);
            item.stack_payload[i * 4 + 3] = static_cast<std::byte>((p >> 24) & 0xff);
        }
        item.debug_name = "nfc scanner detected";
        work_queue_->push(std::move(item));
    }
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
    // Truthful field state: the android bridge knows when a real card is
    // present, and detection answers exactly that.
    invocation.set_result_u32(card_present_ ? 1 : 0);
    return Result<void>::success();
}

void NfcService::notify_card_removed() {
    card_present_ = false;
    card_uid_.clear();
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
    auto device = object_from<DeviceObject>(*handles_, invocation);
    const std::uint32_t len_out = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    if(!device || device->uid_backing.value == 0) {
        if(len_out != 0) (void)invocation.memory().write_u32(GuestPtr{len_out}, 0);
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    if(len_out != 0) (void)invocation.memory().write_u32(GuestPtr{len_out}, device->uid_len);
    invocation.set_result_u32(device->uid_backing.value);
    return Result<void>::success();
}

Result<void> NfcService::device_set_uid(ApiInvocation& invocation) {
    auto device = object_from<DeviceObject>(*handles_, invocation);
    if(!device) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const std::uint32_t uid_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t uid_len = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    if(uid_ptr == 0 || uid_len == 0 || uid_len > 10) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    if(device->uid_backing.value == 0) {
        auto alloc = heap_->allocate(16, 4);
        if(!alloc) return Result<void>::failure(alloc.error());
        device->uid_backing = alloc.value();
    }
    auto bytes = invocation.memory().read(GuestPtr{uid_ptr}, uid_len);
    if(!bytes) return Result<void>::failure(bytes.error());
    auto written = invocation.memory().write(device->uid_backing, std::span<const std::byte>(bytes.value().data(), bytes.value().size()));
    if(!written) return Result<void>::failure(written.error());
    device->uid_len = uid_len;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

namespace {

// Protocol enum order matches nfc_protocol.h exactly; names match the
// protocol_name strings files are serialized with.
constexpr const char* protocol_names[] = {
    "ISO14443-3A", "ISO14443-3B", "ISO14443-4A", "ISO14443-4B",
    "ISO15693-3", "FeliCa", "NTAG/Ultralight", "Mifare Classic",
    "Mifare Plus", "Mifare DESFire", "SLIX", "ST25TB",
    "NTAG4xx", "Type4Tag",
};
constexpr std::size_t protocol_count = sizeof(protocol_names) / sizeof(protocol_names[0]);

std::int32_t protocol_by_name(const std::string& name) {
    for(std::size_t i = 0; i < protocol_count; ++i) {
        if(name == protocol_names[i]) return static_cast<std::int32_t>(i);
    }
    return -1;
}

} // namespace

Result<void> NfcService::device_get_protocol_name(ApiInvocation& invocation) {
    const std::uint32_t protocol = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0xffffffffu;
    if(protocol >= protocol_count) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    // backing cstring in guest memory, allocated once per protocol
    if(protocol_name_backings_[protocol].value == 0) {
        const std::string name = protocol_names[protocol];
        auto alloc = heap_->allocate(name.size() + 1, 1);
        if(!alloc) return Result<void>::failure(alloc.error());
        auto bytes = std::vector<std::byte>(name.size() + 1);
        for(std::size_t i = 0; i < name.size(); ++i) bytes[i] = static_cast<std::byte>(name[i]);
        bytes[name.size()] = std::byte{0};
        auto written = invocation.memory().write(alloc.value(), std::span<const std::byte>(bytes.data(), bytes.size()));
        if(!written) return Result<void>::failure(written.error());
        protocol_name_backings_[protocol] = alloc.value();
    }
    invocation.set_result_u32(protocol_name_backings_[protocol].value);
    return Result<void>::success();
}

Result<void> NfcService::device_load(ApiInvocation& invocation) {
    auto device = object_from<DeviceObject>(*handles_, invocation);
    const std::uint32_t path_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    if(!device || path_ptr == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    // read cstring path
    std::string path;
    for(std::uint32_t i = 0; i < 256; ++i) {
        auto byte = invocation.memory().read(GuestPtr{path_ptr + i}, 1);
        if(!byte || byte.value().empty() || byte.value()[0] == std::byte{0}) break;
        path.push_back(static_cast<char>(byte.value()[0]));
    }
    auto resolved = vfs_->resolve(path);
    if(!resolved) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    std::error_code error;
    if(!std::filesystem::exists(resolved.value(), error)) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    std::ifstream stream(resolved.value());
    if(!stream) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    std::string content((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());

    // line-based flipper format: only type+uid are needed for the uid layer;
    // protocol-specific sections load into the opaque container later.
    std::string type_name;
    std::vector<std::uint8_t> uid;
    std::istringstream lines(content);
    std::string line;
    while(std::getline(lines, line)) {
        if(line.rfind("Device type:", 0) == 0) {
            type_name = line.substr(12);
            while(!type_name.empty() && (type_name.front() == ' ')) type_name.erase(type_name.begin());
            while(!type_name.empty() && (type_name.back() == '\r' || type_name.back() == ' ')) type_name.pop_back();
        } else if(line.rfind("UID:", 0) == 0) {
            std::istringstream hexpart(line.substr(4));
            std::string byte_text;
            while(hexpart >> byte_text) {
                uid.push_back(static_cast<std::uint8_t>(std::stoul(byte_text, nullptr, 16)));
            }
        }
    }
    const std::int32_t protocol = protocol_by_name(type_name);
    if(protocol < 0 || uid.empty() || uid.size() > 10) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    device->protocol = static_cast<std::uint32_t>(protocol);
    if(device->uid_backing.value == 0) {
        auto alloc = heap_->allocate(16, 4);
        if(!alloc) return Result<void>::failure(alloc.error());
        device->uid_backing = alloc.value();
    }
    std::vector<std::byte> uid_bytes(uid.size());
    for(std::size_t i = 0; i < uid.size(); ++i) uid_bytes[i] = static_cast<std::byte>(uid[i]);
    auto written = invocation.memory().write(device->uid_backing, std::span<const std::byte>(uid_bytes.data(), uid_bytes.size()));
    if(!written) return Result<void>::failure(written.error());
    device->uid_len = static_cast<std::uint32_t>(uid.size());
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> NfcService::device_save_impl(ApiInvocation& invocation) {
    auto device = object_from<DeviceObject>(*handles_, invocation);
    const std::uint32_t path_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    if(!device || device->protocol >= protocol_count || path_ptr == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    std::string path;
    for(std::uint32_t i = 0; i < 256; ++i) {
        auto byte = invocation.memory().read(GuestPtr{path_ptr + i}, 1);
        if(!byte || byte.value().empty() || byte.value()[0] == std::byte{0}) break;
        path.push_back(static_cast<char>(byte.value()[0]));
    }
    auto resolved = vfs_->resolve(path);
    if(!resolved) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto uid_bytes = device->uid_backing.value != 0
        ? invocation.memory().read(device->uid_backing, device->uid_len)
        : narval::Result<std::vector<std::byte>>::failure(Error::make(ErrorCode::InvalidArgument, "no uid"));
    std::ostringstream content;
    content << "Filetype: Flipper NFC device\nVersion: 4\n";
    content << "Device type: " << protocol_names[device->protocol] << "\n";
    content << "UID:";
    if(uid_bytes) {
        for(std::size_t i = 0; i < device->uid_len && i < uid_bytes.value().size(); ++i) {
            char buffer[4];
            std::snprintf(buffer, sizeof(buffer), " %02X", static_cast<unsigned>(uid_bytes.value()[i]));
            content << buffer;
        }
    }
    content << "\n";
    std::ofstream stream(resolved.value());
    if(!stream) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    stream << content.str();
    invocation.set_result_u32(1);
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
