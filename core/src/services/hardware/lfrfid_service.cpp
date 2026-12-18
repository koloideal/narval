#include <narval/services/hardware/lfrfid_service.h>

#include <fstream>
#include <narval/application/fap_image_loader.h>
#include <narval/memory/guest_string.h>
#include <narval/storage/virtual_filesystem.h>
#include <sstream>

namespace narval {

namespace {

std::uint32_t arg_or_zero(const Result<std::uint32_t>& result) {
    return result.has_value() ? result.value() : 0u;
}

// Firmware constants extracted verbatim from lib/lfrfid/protocols/*.c — the
// designated-initializer order of lfrfid_protocols[] follows the
// LFRFIDProtocol enum, and every field was resolved against the real
// decoder macros (EM4100=5 bytes, Noralsy=96/8, Securakey=48/8, ...).
struct LfrfidProtocolInfo {
    const char* name;
    const char* manufacturer;
    std::uint32_t data_size;
    std::uint32_t features; // LFRFIDFeatureASK = 1, PSK = 2
    std::uint32_t validate_count;
};

constexpr std::uint32_t feature_ask = 1;
constexpr std::uint32_t feature_psk = 2;

constexpr LfrfidProtocolInfo lfrfid_protocol_table[] = {
    {"EM4100", "EM-Micro", 5, feature_ask | feature_psk, 3},
    {"EM4100/32", "EM-Micro", 5, feature_ask | feature_psk, 3},
    {"EM4100/16", "EM-Micro", 5, feature_ask | feature_psk, 3},
    {"Electra", "Electra Group", 8, feature_ask | feature_psk, 3},
    {"H10301", "HID", 3, feature_ask, 3},
    {"Idteck", "IDTECK", 8, feature_psk, 6},
    {"Indala26", "Motorola", 4, feature_psk, 6},
    {"IoProxXSF", "Kantech", 4, feature_ask, 3},
    {"AWID", "AWID", 9, feature_ask, 3},
    {"FDX-A", "FECAVA", 5, feature_ask, 3},
    {"FDX-B", "ISO", 11, feature_ask, 3},
    {"HIDProx", "Generic", 6, feature_ask, 6},
    {"HIDExt", "Generic", 6, feature_ask, 3},
    {"Pyramid", "Farpointe", 4, feature_ask, 3},
    {"Viking", "Viking", 4, feature_ask, 3},
    {"Jablotron", "Jablotron", 5, feature_ask, 3},
    {"Paradox", "Paradox", 6, feature_ask, 3},
    {"PAC/Stanley", "N/A", 4, feature_ask, 3},
    {"Keri", "Keri", 4, feature_psk, 6},
    {"Gallagher", "Gallagher", 8, feature_ask, 3},
    {"Nexwatch", "Honeywell", 8, feature_psk, 6},
    {"Radio Key", "Securakey", 6, feature_ask, 3},
    {"GProxII", "Guardall", 12, feature_ask, 3},
    {"Noralsy", "Noralsy", 12, feature_ask, 3},
    {"Indala224", "Motorola", 28, feature_psk, 6},
    {"PyramidExt", "Farpointe", 13, feature_ask, 3},
};
constexpr std::size_t lfrfid_protocol_count = sizeof(lfrfid_protocol_table) / sizeof(lfrfid_protocol_table[0]);

void write_u32_le(std::vector<std::byte>& bytes, std::size_t offset, std::uint32_t value) {
    for(int i = 0; i < 4; ++i) {
        bytes[offset + i] = static_cast<std::byte>((value >> (8u * i)) & 0xffu);
    }
}

} // namespace

LfrRfidService::LfrRfidService(HandleTable& handles, GuestHeap& heap)
    : handles_(&handles), heap_(&heap) {
}

Result<void> LfrRfidService::register_handlers(ApiDispatcher& dispatcher) {
    const std::pair<const char*, Result<void> (LfrRfidService::*)(ApiInvocation&)> handlers[] = {
        {"protocol_dict_alloc", &LfrRfidService::dict_alloc},
        {"protocol_dict_free", &LfrRfidService::dict_free},
        {"protocol_dict_get_data", &LfrRfidService::dict_get_data},
        {"protocol_dict_set_data", &LfrRfidService::dict_set_data},
        {"protocol_dict_get_data_size", &LfrRfidService::dict_get_data_size},
        {"protocol_dict_get_max_data_size", &LfrRfidService::dict_get_max_data_size},
        {"protocol_dict_get_name", &LfrRfidService::dict_get_name},
        {"protocol_dict_get_manufacturer", &LfrRfidService::dict_get_manufacturer},
        {"protocol_dict_get_protocol_by_name", &LfrRfidService::dict_get_protocol_by_name},
        {"protocol_dict_get_features", &LfrRfidService::dict_get_features},
        {"protocol_dict_decoders_start", &LfrRfidService::dict_noop_zero},
        {"protocol_dict_decoders_feed", &LfrRfidService::dict_noop_zero},
        {"protocol_dict_encoder_start", &LfrRfidService::dict_noop_zero},
        {"protocol_dict_encoder_yield", &LfrRfidService::dict_noop_zero},
        {"protocol_dict_render_uid", &LfrRfidService::dict_noop_zero},
        {"protocol_dict_render_data", &LfrRfidService::dict_noop_zero},
        {"protocol_dict_render_brief_data", &LfrRfidService::dict_noop_zero},
        {"protocol_dict_write_data", &LfrRfidService::dict_noop_zero},
        {"lfrfid_worker_alloc", &LfrRfidService::worker_alloc},
        {"lfrfid_worker_free", &LfrRfidService::worker_free},
        {"lfrfid_worker_start_thread", &LfrRfidService::worker_start_thread},
        {"lfrfid_worker_stop_thread", &LfrRfidService::worker_stop_thread},
        {"lfrfid_worker_read_start", &LfrRfidService::worker_read_start},
        {"lfrfid_worker_write_start", &LfrRfidService::worker_write_start},
        {"lfrfid_worker_emulate_start", &LfrRfidService::worker_emulate_start},
        {"lfrfid_worker_stop", &LfrRfidService::worker_stop},
        {"lfrfid_worker_read_raw_start", &LfrRfidService::worker_accept_noop},
        {"lfrfid_worker_emulate_raw_start", &LfrRfidService::worker_accept_noop},
        {"lfrfid_dict_file_load", &LfrRfidService::dict_file_load},
        {"lfrfid_dict_file_save", &LfrRfidService::dict_file_save},
    };
    for(const auto& [name, method] : handlers) {
        auto registered = dispatcher.register_handler(name, [this, method](ApiInvocation& invocation) {
            return (this->*method)(invocation);
        });
        if(!registered) return registered;
    }
    return Result<void>::success();
}

Result<void> LfrRfidService::populate_variables(const LoadedFapImage& image, GuestMemory& memory) {
    for(const auto& placement : image.api_import_plan.placements) {
        if(placement.kind != ApiSymbolKind::Variable) continue;
        if(placement.name != "lfrfid_protocols") continue;
        const GuestPtr array_at = placement.resolved_address;
        if(array_at.value == 0 || placement.backing_size < lfrfid_protocol_count * 4) continue;
        // ProtocolBase layout (arm32): +0 data_size, +4 name, +8 manufacturer,
        // +12 features, +16 validate_count(u8), +20..+63 vtable slots. The
        // vtable entries stay zero: host protocol_dict reads only the
        // constant fields, and no firmware-shaped caller should ever invoke
        // decoder/encoder slots on empty air.
        std::vector<std::byte> array_bytes(lfrfid_protocol_count * 4, std::byte{0});
        for(std::size_t i = 0; i < lfrfid_protocol_count; ++i) {
            const auto& info = lfrfid_protocol_table[i];
            auto struct_alloc = heap_->allocate(64, 4);
            if(!struct_alloc) break;
            const std::uint32_t struct_ptr = struct_alloc.value().value;
            const std::uint32_t name_len = static_cast<std::uint32_t>(std::char_traits<char>::length(info.name)) + 1;
            const std::uint32_t mfr_len = static_cast<std::uint32_t>(std::char_traits<char>::length(info.manufacturer)) + 1;
            auto name_alloc = heap_->allocate(name_len, 1);
            auto mfr_alloc = heap_->allocate(mfr_len, 1);
            if(!name_alloc || !mfr_alloc) break;
            std::vector<std::byte> name_bytes(name_len, std::byte{0});
            for(std::size_t c = 0; c < name_len - 1; ++c) name_bytes[c] = static_cast<std::byte>(info.name[c]);
            (void)memory.write(GuestPtr{name_alloc.value().value}, name_bytes);
            std::vector<std::byte> mfr_bytes(mfr_len, std::byte{0});
            for(std::size_t c = 0; c < mfr_len - 1; ++c) mfr_bytes[c] = static_cast<std::byte>(info.manufacturer[c]);
            (void)memory.write(GuestPtr{mfr_alloc.value().value}, mfr_bytes);
            std::vector<std::byte> struct_bytes(64, std::byte{0});
            write_u32_le(struct_bytes, 0, info.data_size);
            write_u32_le(struct_bytes, 4, name_alloc.value().value);
            write_u32_le(struct_bytes, 8, mfr_alloc.value().value);
            write_u32_le(struct_bytes, 12, info.features);
            struct_bytes[16] = static_cast<std::byte>(info.validate_count & 0xffu);
            (void)memory.write(GuestPtr{struct_ptr}, struct_bytes);
            write_u32_le(array_bytes, i * 4, struct_ptr);
        }
        (void)memory.write(array_at, array_bytes);
    }
    return Result<void>::success();
}

Result<std::shared_ptr<LfrRfidService::ProtocolDictState>> LfrRfidService::dict_arg(ApiInvocation& invocation) {
    const auto handle = invocation.arg32(0);
    auto dict = handles_->get<ProtocolDictState>(handle.has_value() ? handle.value() : 0);
    if(dict == nullptr) {
        return Result<std::shared_ptr<ProtocolDictState>>::failure(
            Error::make(ErrorCode::InvalidArgument, "invalid protocol dict handle"));
    }
    return Result<std::shared_ptr<ProtocolDictState>>::success(std::move(dict));
}

Result<LfrRfidService::ProtocolMeta> LfrRfidService::read_protocol_meta(
    GuestMemory& memory, std::uint32_t struct_ptr) {
    ProtocolMeta meta;
    meta.struct_ptr = struct_ptr;
    auto bytes = memory.read(GuestPtr{struct_ptr}, 20);
    if(!bytes) return Result<ProtocolMeta>::failure(bytes.error());
    const auto rd = [&bytes](std::size_t off) {
        std::uint32_t v = 0;
        for(int i = 0; i < 4; ++i) {
            v |= static_cast<std::uint32_t>(bytes.value()[off + i]) << (8u * i);
        }
        return v;
    };
    meta.data_size = rd(0);
    meta.name_ptr = rd(4);
    meta.manufacturer_ptr = rd(8);
    meta.features = rd(12);
    return Result<ProtocolMeta>::success(meta);
}

Result<void> LfrRfidService::dict_alloc(ApiInvocation& invocation) {
    auto array_ptr = invocation.arg32(0);
    auto count = invocation.arg32(1);
    if(!array_ptr || array_ptr.value() == 0 || !count || count.value() == 0 || count.value() > 256) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto state = std::make_shared<ProtocolDictState>();
    auto entries = invocation.memory().read(GuestPtr{array_ptr.value()}, count.value() * 4);
    if(!entries) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    for(std::uint32_t i = 0; i < count.value(); ++i) {
        std::uint32_t struct_ptr = 0;
        for(int b = 0; b < 4; ++b) {
            struct_ptr |= static_cast<std::uint32_t>(entries.value()[i * 4 + b]) << (8u * b);
        }
        ProtocolMeta meta;
        if(struct_ptr != 0) {
            auto read_meta = read_protocol_meta(invocation.memory(), struct_ptr);
            if(read_meta) meta = read_meta.value();
        }
        state->protocols.push_back(meta);
        state->data.emplace_back(meta.data_size, 0);
    }
    invocation.set_result_u32(handles_->insert(std::move(state)));
    return Result<void>::success();
}

Result<void> LfrRfidService::dict_free(ApiInvocation& invocation) {
    handles_->remove(arg_or_zero(invocation.arg32(0)));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> LfrRfidService::dict_get_data(ApiInvocation& invocation) {
    auto dict = dict_arg(invocation);
    if(!dict) return Result<void>::failure(dict.error());
    const auto index = arg_or_zero(invocation.arg32(1));
    const auto buffer = arg_or_zero(invocation.arg32(2));
    auto& state = dict.value();
    if(index >= state->protocols.size() || buffer == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const auto& blob = state->data[index];
    if(!blob.empty()) {
        std::vector<std::byte> bytes(blob.size());
        for(std::size_t i = 0; i < blob.size(); ++i) bytes[i] = static_cast<std::byte>(blob[i]);
        (void)invocation.memory().write(GuestPtr{buffer}, bytes);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> LfrRfidService::dict_set_data(ApiInvocation& invocation) {
    auto dict = dict_arg(invocation);
    if(!dict) return Result<void>::failure(dict.error());
    const auto index = arg_or_zero(invocation.arg32(1));
    const auto buffer = arg_or_zero(invocation.arg32(2));
    auto& state = dict.value();
    if(index >= state->protocols.size() || buffer == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto& blob = state->data[index];
    if(!blob.empty()) {
        auto bytes = invocation.memory().read(GuestPtr{buffer}, blob.size());
        if(bytes) {
            for(std::size_t i = 0; i < blob.size(); ++i) {
                blob[i] = static_cast<std::uint8_t>(bytes.value()[i]);
            }
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> LfrRfidService::dict_get_data_size(ApiInvocation& invocation) {
    auto dict = dict_arg(invocation);
    if(!dict) return Result<void>::failure(dict.error());
    const auto index = arg_or_zero(invocation.arg32(1));
    auto& state = dict.value();
    invocation.set_result_u32(index < state->protocols.size() ? state->protocols[index].data_size : 0);
    return Result<void>::success();
}

Result<void> LfrRfidService::dict_get_max_data_size(ApiInvocation& invocation) {
    auto dict = dict_arg(invocation);
    if(!dict) return Result<void>::failure(dict.error());
    std::uint32_t max_size = 0;
    for(const auto& meta : dict.value()->protocols) {
        if(meta.data_size > max_size) max_size = meta.data_size;
    }
    invocation.set_result_u32(max_size);
    return Result<void>::success();
}

Result<void> LfrRfidService::dict_get_name(ApiInvocation& invocation) {
    auto dict = dict_arg(invocation);
    if(!dict) return Result<void>::failure(dict.error());
    const auto index = arg_or_zero(invocation.arg32(1));
    auto& state = dict.value();
    invocation.set_result_u32(index < state->protocols.size() ? state->protocols[index].name_ptr : 0);
    return Result<void>::success();
}

Result<void> LfrRfidService::dict_get_manufacturer(ApiInvocation& invocation) {
    auto dict = dict_arg(invocation);
    if(!dict) return Result<void>::failure(dict.error());
    const auto index = arg_or_zero(invocation.arg32(1));
    auto& state = dict.value();
    invocation.set_result_u32(index < state->protocols.size() ? state->protocols[index].manufacturer_ptr : 0);
    return Result<void>::success();
}

Result<void> LfrRfidService::dict_get_protocol_by_name(ApiInvocation& invocation) {
    auto dict = dict_arg(invocation);
    if(!dict) return Result<void>::failure(dict.error());
    const auto name_ptr = arg_or_zero(invocation.arg32(1));
    std::int32_t found = -1;
    if(name_ptr != 0) {
        auto wanted = read_guest_cstring(invocation.memory(), GuestPtr{name_ptr});
        if(wanted) {
            auto& state = dict.value();
            for(std::size_t i = 0; i < state->protocols.size(); ++i) {
                const auto ptr = state->protocols[i].name_ptr;
                if(ptr == 0) continue;
                auto candidate = read_guest_cstring(invocation.memory(), GuestPtr{ptr});
                if(candidate && candidate.value() == wanted.value()) {
                    found = static_cast<std::int32_t>(i);
                    break;
                }
            }
        }
    }
    invocation.set_result_u32(static_cast<std::uint32_t>(found));
    return Result<void>::success();
}

Result<void> LfrRfidService::dict_get_features(ApiInvocation& invocation) {
    auto dict = dict_arg(invocation);
    if(!dict) return Result<void>::failure(dict.error());
    const auto index = arg_or_zero(invocation.arg32(1));
    auto& state = dict.value();
    invocation.set_result_u32(index < state->protocols.size() ? state->protocols[index].features : 0);
    return Result<void>::success();
}

Result<void> LfrRfidService::dict_noop_zero(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> LfrRfidService::worker_alloc(ApiInvocation& invocation) {
    auto state = std::make_shared<WorkerState>();
    state->dict = arg_or_zero(invocation.arg32(0));
    invocation.set_result_u32(handles_->insert(std::move(state)));
    return Result<void>::success();
}

Result<void> LfrRfidService::worker_free(ApiInvocation& invocation) {
    handles_->remove(arg_or_zero(invocation.arg32(0)));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> LfrRfidService::worker_start_thread(ApiInvocation& invocation) {
    auto worker = handles_->get<WorkerState>(arg_or_zero(invocation.arg32(0)));
    if(worker) worker->thread_running = true;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> LfrRfidService::worker_stop_thread(ApiInvocation& invocation) {
    auto worker = handles_->get<WorkerState>(arg_or_zero(invocation.arg32(0)));
    if(worker) worker->thread_running = false;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> LfrRfidService::worker_read_start(ApiInvocation& invocation) {
    // The read is accepted and never completes: no card enters the field
    // because there is no field. Apps poll or wait on the callback, which
    // is the correct empty-air behavior.
    auto worker = handles_->get<WorkerState>(arg_or_zero(invocation.arg32(0)));
    if(worker) {
        worker->read_callback = arg_or_zero(invocation.arg32(2));
        worker->read_context = arg_or_zero(invocation.arg32(3));
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> LfrRfidService::worker_write_start(ApiInvocation& invocation) {
    auto worker = handles_->get<WorkerState>(arg_or_zero(invocation.arg32(0)));
    if(worker) {
        worker->write_callback = arg_or_zero(invocation.arg32(2));
        worker->write_context = arg_or_zero(invocation.arg32(3));
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> LfrRfidService::worker_emulate_start(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> LfrRfidService::worker_stop(ApiInvocation& invocation) {
    auto worker = handles_->get<WorkerState>(arg_or_zero(invocation.arg32(0)));
    if(worker) {
        worker->read_callback = 0;
        worker->write_callback = 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> LfrRfidService::worker_accept_noop(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> LfrRfidService::dict_file_load(ApiInvocation& invocation) {
    // Flipper rfid key files are small key-value text:
    //   Filetype: Flipper RFID Key
    //   Version: 1
    //   Key type: EM4100
    //   Data: 01 02 03 04 05
    auto dict = dict_arg(invocation);
    if(!dict) return Result<void>::failure(dict.error());
    const auto path_ptr = arg_or_zero(invocation.arg32(1));
    invocation.set_result_u32(0);
    if(path_ptr == 0 || vfs_ == nullptr) return Result<void>::success();
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr});
    if(!path) return Result<void>::success();
    auto resolved = vfs_->resolve(path.value());
    if(!resolved) return Result<void>::success();
    std::ifstream file(resolved.value());
    if(!file) return Result<void>::success();
    std::string key_type;
    std::vector<std::uint8_t> key_data;
    std::string line;
    while(std::getline(file, line)) {
        if(line.rfind("Key type:", 0) == 0) {
            key_type = line.substr(9);
            while(!key_type.empty() && (key_type.front() == ' ')) key_type.erase(key_type.begin());
            while(!key_type.empty() && (key_type.back() == ' ' || key_type.back() == '\r')) key_type.pop_back();
        } else if(line.rfind("Data:", 0) == 0) {
            std::istringstream hex(line.substr(5));
            std::string byte;
            while(hex >> byte) {
                key_data.push_back(static_cast<std::uint8_t>(std::stoul(byte, nullptr, 16)));
            }
        }
    }
    if(key_type.empty() || key_data.empty()) return Result<void>::success();
    auto& state = dict.value();
    for(std::size_t i = 0; i < state->protocols.size(); ++i) {
        const auto ptr = state->protocols[i].name_ptr;
        if(ptr == 0) continue;
        auto candidate = read_guest_cstring(invocation.memory(), GuestPtr{ptr});
        if(candidate && candidate.value() == key_type) {
            auto& blob = state->data[i];
            for(std::size_t b = 0; b < blob.size() && b < key_data.size(); ++b) {
                blob[b] = key_data[b];
            }
            invocation.set_result_u32(1);
            return Result<void>::success();
        }
    }
    return Result<void>::success();
}

Result<void> LfrRfidService::dict_file_save(ApiInvocation& invocation) {
    // (dict, protocol_index, filename) — write the FlipperFormat text.
    auto dict = dict_arg(invocation);
    if(!dict) return Result<void>::failure(dict.error());
    const auto index = arg_or_zero(invocation.arg32(1));
    const auto path_ptr = arg_or_zero(invocation.arg32(2));
    invocation.set_result_u32(0);
    if(path_ptr == 0 || vfs_ == nullptr) return Result<void>::success();
    auto& state = dict.value();
    if(index >= state->protocols.size()) return Result<void>::success();
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr});
    if(!path) return Result<void>::success();
    auto resolved = vfs_->resolve(path.value());
    if(!resolved) return Result<void>::success();
    auto name = read_guest_cstring(invocation.memory(), GuestPtr{state->protocols[index].name_ptr});
    if(!name) return Result<void>::success();
    std::ofstream file(resolved.value());
    if(!file) return Result<void>::success();
    file << "Filetype: Flipper RFID Key\nVersion: 1\nKey type: " << name.value() << "\nData:";
    const char* hex_digits = "0123456789ABCDEF";
    for(const auto byte : state->data[index]) {
        file << ' ' << hex_digits[byte >> 4u] << hex_digits[byte & 0xfu];
    }
    file << "\n";
    invocation.set_result_u32(file.good() ? 1u : 0u);
    return Result<void>::success();
}

} // namespace narval
