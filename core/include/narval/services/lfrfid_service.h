#pragma once

#include <cstdint>
#include <memory>
#include <vector>
#include <narval/api/api_dispatcher.h>
#include <narval/domain/error.h>
#include <narval/memory/guest_heap.h>
#include <narval/memory/handle_table.h>

namespace narval {

class VirtualFilesystem;

// Correct empty backend for 125 kHz rfid. No phone carries an lf field, so
// reads never complete — but the object lifecycle, the protocol database
// and the key-file format are all real: rfid player apps load saved keys,
// show protocol menus with genuine names and data, and their ui flows run
// end to end. Emulation and writing are accepted into air that is not
// there.
//
// protocol_dict is implemented generically: the host reads ProtocolBase
// structs straight from guest memory (data_size/name/manufacturer/features
// fields), so any firmware-shaped protocol array works — the materialized
// lfrfid_protocols backing, nfc protocol tables, or app-defined ones. The
// per-protocol decoder/encoder vtable entries are never invoked host-side:
// decoding needs a radio and rendering is protocol-specific formatting —
// both documented shallow points of the empty tier.
class LfrRfidService {
public:
    LfrRfidService(HandleTable& handles, GuestHeap& heap);

    void set_vfs(VirtualFilesystem* vfs) { vfs_ = vfs; }

    // Materializes the lfrfid_protocols imported-variable backing: the
    // 26-entry array of pointers to firmware-shaped ProtocolBase structs
    // with genuine names, manufacturers, data sizes and features.
    Result<void> populate_variables(const struct LoadedFapImage& image, GuestMemory& memory);

    Result<void> register_handlers(ApiDispatcher& dispatcher);

private:
    struct ProtocolMeta {
        std::uint32_t struct_ptr = 0;
        std::uint32_t data_size = 0;
        std::uint32_t name_ptr = 0;
        std::uint32_t manufacturer_ptr = 0;
        std::uint32_t features = 0;
    };
    struct ProtocolDictState {
        std::vector<ProtocolMeta> protocols;
        std::vector<std::vector<std::uint8_t>> data;
    };
    struct WorkerState {
        std::uint32_t dict = 0;
        bool thread_running = false;
        std::uint32_t read_callback = 0;
        std::uint32_t read_context = 0;
        std::uint32_t write_callback = 0;
        std::uint32_t write_context = 0;
    };

    Result<std::shared_ptr<ProtocolDictState>> dict_arg(ApiInvocation& invocation);
    static Result<ProtocolMeta> read_protocol_meta(
        GuestMemory& memory, std::uint32_t struct_ptr);

    Result<void> dict_alloc(ApiInvocation& invocation);
    Result<void> dict_free(ApiInvocation& invocation);
    Result<void> dict_get_data(ApiInvocation& invocation);
    Result<void> dict_set_data(ApiInvocation& invocation);
    Result<void> dict_get_data_size(ApiInvocation& invocation);
    Result<void> dict_get_max_data_size(ApiInvocation& invocation);
    Result<void> dict_get_name(ApiInvocation& invocation);
    Result<void> dict_get_manufacturer(ApiInvocation& invocation);
    Result<void> dict_get_protocol_by_name(ApiInvocation& invocation);
    Result<void> dict_get_features(ApiInvocation& invocation);
    Result<void> dict_noop_zero(ApiInvocation& invocation);

    Result<void> worker_alloc(ApiInvocation& invocation);
    Result<void> worker_free(ApiInvocation& invocation);
    Result<void> worker_start_thread(ApiInvocation& invocation);
    Result<void> worker_stop_thread(ApiInvocation& invocation);
    Result<void> worker_read_start(ApiInvocation& invocation);
    Result<void> worker_write_start(ApiInvocation& invocation);
    Result<void> worker_emulate_start(ApiInvocation& invocation);
    Result<void> worker_stop(ApiInvocation& invocation);
    Result<void> worker_accept_noop(ApiInvocation& invocation);

    Result<void> dict_file_load(ApiInvocation& invocation);
    Result<void> dict_file_save(ApiInvocation& invocation);

    HandleTable* handles_;
    GuestHeap* heap_;
    VirtualFilesystem* vfs_ = nullptr;
};

} // namespace narval
