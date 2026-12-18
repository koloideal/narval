#pragma once

#include <cstdint>
#include <fstream>
#include <functional>
#include <narval/api/api_dispatcher.h>
#include <narval/memory/handle_table.h>
#include <narval/memory/guest_memory.h>
#include <narval/storage/virtual_filesystem.h>
#include <map>
#include <vector>

namespace narval {

// Flipper storage API on top of the jailed virtual filesystem. File and
// directory instances are opaque handle-table objects; file contents live
// in the host backing store under the namespace directories.
class StorageService {
public:
    // Writes text into a guest-visible FuriString handle; owned by FuriService,
    // wired by the runtime host the same way the gui string writer is.
    using StringWriter = std::function<bool(std::uint32_t handle, const std::string& text, GuestMemory& memory)>;
    using StringReader = std::function<std::string(std::uint32_t handle, GuestMemory& memory)>;

    StorageService(HandleTable& handles, VirtualFilesystem& vfs);

    Result<void> register_handlers(ApiDispatcher& dispatcher);
    VirtualFilesystem& vfs();
    void set_string_writer(StringWriter writer);
    void set_string_reader(StringReader reader) { string_reader_ = std::move(reader); }

private:
    struct FileObject {
        std::fstream stream;
        std::string path;
        std::uint32_t error = 0;
        bool open = false;
    };
    struct DirObject {
        std::vector<std::pair<std::string, bool>> entries; // name, is_directory
        std::size_t position = 0;
        std::uint32_t error = 0;
    };
    // Toolbox DirWalk: recursive-or-flat enumeration snapshotted at open,
    // matching firmware semantics closely enough for apps that enumerate
    // saved data. The guest filter callback is stored but not invoked —
    // synchronous guest calls from inside a host API are outside the current
    // runtime model; filters are rare in practice.
    // Toolbox keys dictionary: hex-encoded keys one per line, `#` comments
    // skipped — the mfc/ibutton key files are exactly this format.
    struct KeysDictObject {
        std::string path;
        std::size_t key_size = 0;
        std::vector<std::vector<std::uint8_t>> keys;
        std::size_t position = 0;
        bool dirty = false;
    };
    struct DirWalkObject {
        std::vector<std::pair<std::string, bool>> entries; // full guest path, is_directory
        std::size_t position = 0;
        bool recursive = true;
        std::uint32_t filter_cb = 0;
        std::uint32_t filter_ctx = 0;
        std::uint32_t error = 0;
    };

    Result<std::shared_ptr<FileObject>> file_from(ApiInvocation& invocation, std::size_t index = 0);

    Result<void> file_alloc(ApiInvocation& invocation);
    Result<void> file_free(ApiInvocation& invocation);
    Result<void> file_open(ApiInvocation& invocation);
    Result<void> file_close(ApiInvocation& invocation);
    Result<void> file_is_open(ApiInvocation& invocation);
    Result<void> file_read(ApiInvocation& invocation);
    Result<void> file_write(ApiInvocation& invocation);
    Result<void> file_seek(ApiInvocation& invocation);
    Result<void> file_tell(ApiInvocation& invocation);
    Result<void> file_size(ApiInvocation& invocation);
    Result<void> file_eof(ApiInvocation& invocation);
    Result<void> file_truncate(ApiInvocation& invocation);
    Result<void> file_get_error(ApiInvocation& invocation);
    Result<void> dir_open(ApiInvocation& invocation);
    Result<void> dir_close(ApiInvocation& invocation);
    Result<void> dir_read(ApiInvocation& invocation);
    Result<void> dir_rewind(ApiInvocation& invocation);
    Result<void> dir_exists(ApiInvocation& invocation);
    Result<void> common_stat(ApiInvocation& invocation);
    Result<void> common_mkdir(ApiInvocation& invocation);
    Result<void> simply_mkdir(ApiInvocation& invocation);
    Result<void> simply_remove(ApiInvocation& invocation);
    Result<void> file_sync(ApiInvocation& invocation);
    Result<void> file_info_is_dir(ApiInvocation& invocation);
    Result<void> flipper_format_read_hex(ApiInvocation& invocation);
    Result<void> file_exists(ApiInvocation& invocation);
    Result<void> common_remove(ApiInvocation& invocation);
    Result<void> common_rename(ApiInvocation& invocation);
    Result<void> common_exists(ApiInvocation& invocation);
    Result<void> common_copy(ApiInvocation& invocation);
    Result<void> common_resolve_app_directory(ApiInvocation& invocation);
    Result<void> error_get_desc(ApiInvocation& invocation);
    Result<void> flipper_format_file_alloc(ApiInvocation& invocation);
    Result<void> flipper_format_free(ApiInvocation& invocation);
    Result<void> flipper_format_file_open_existing(ApiInvocation& invocation);
    Result<void> flipper_format_file_open_always(ApiInvocation& invocation);
    Result<void> flipper_format_file_close(ApiInvocation& invocation);
    Result<void> flipper_format_read_header(ApiInvocation& invocation);
    Result<void> flipper_format_write_header_cstr(ApiInvocation& invocation);
    Result<void> flipper_format_read_uint32(ApiInvocation& invocation);
    Result<void> flipper_format_write_uint32(ApiInvocation& invocation);
    Result<void> flipper_format_read_int32(ApiInvocation& invocation);
    Result<void> flipper_format_write_int32(ApiInvocation& invocation);
    Result<void> flipper_format_read_bool(ApiInvocation& invocation);
    Result<void> flipper_format_write_bool(ApiInvocation& invocation);
    Result<void> flipper_format_read_string(ApiInvocation& invocation);
    Result<void> flipper_format_write_string_cstr(ApiInvocation& invocation);
    Result<void> flipper_format_write_comment_cstr(ApiInvocation& invocation);
    Result<void> flipper_format_read_float(ApiInvocation& invocation);
    Result<void> flipper_format_write_float(ApiInvocation& invocation);
    Result<void> flipper_format_rewind(ApiInvocation& invocation);
    Result<void> flipper_format_delete_key(ApiInvocation& invocation);
    Result<void> flipper_format_get_value_count(ApiInvocation& invocation);
    Result<void> flipper_format_update_string(ApiInvocation& invocation);
    Result<void> flipper_format_update_string_cstr(ApiInvocation& invocation);
    Result<void> flipper_format_update_string_common(ApiInvocation& invocation, bool cstr);
    Result<void> flipper_format_string_alloc(ApiInvocation& invocation);
    Result<void> storage_return_ok(ApiInvocation& invocation);
    Result<void> dir_walk_alloc(ApiInvocation& invocation);
    Result<void> dir_walk_free(ApiInvocation& invocation);
    Result<void> dir_walk_close(ApiInvocation& invocation);
    Result<void> dir_walk_open(ApiInvocation& invocation);
    Result<void> dir_walk_read(ApiInvocation& invocation);
    Result<void> dir_walk_set_recursive(ApiInvocation& invocation);
    Result<void> dir_walk_set_filter_cb(ApiInvocation& invocation);
    Result<void> dir_walk_get_error(ApiInvocation& invocation);
    Result<void> stream_write_format(ApiInvocation& invocation);
    Result<void> keys_dict_alloc(ApiInvocation& invocation);
    Result<void> keys_dict_free(ApiInvocation& invocation);
    Result<void> keys_dict_check_presence(ApiInvocation& invocation);
    Result<void> keys_dict_add_key(ApiInvocation& invocation);
    Result<void> keys_dict_delete_key(ApiInvocation& invocation);
    Result<void> keys_dict_is_key_present(ApiInvocation& invocation);
    Result<void> keys_dict_get_next_key(ApiInvocation& invocation);
    Result<void> keys_dict_get_total_keys(ApiInvocation& invocation);
    Result<void> keys_dict_rewind(ApiInvocation& invocation);

    HandleTable* handles_;
    VirtualFilesystem* vfs_;
    std::uint32_t next_file_handle_ = 1;
    std::map<std::uint32_t, std::shared_ptr<DirObject>> dir_entries_;

    // Toolbox Stream API backing: whole content lives in memory, file-backed
    // streams sync with the host file at open and flush on close/free. Apps
    // use streams for configs and small data files, so buffering is faithful
    // enough — and it makes read/write/seek semantics exact.
    struct StreamObject {
        std::vector<std::byte> buffer;
        std::size_t position = 0;
        bool writable = false;
        bool dirty = false;
        bool open = false;
        std::filesystem::path backing_file;
        std::uint32_t error = 0;
    };

    Result<void> stream_free(ApiInvocation& invocation);
    Result<void> stream_clean(ApiInvocation& invocation);
    Result<void> stream_eof(ApiInvocation& invocation);
    Result<void> stream_seek(ApiInvocation& invocation);
    Result<void> stream_seek_to_char(ApiInvocation& invocation);
    Result<void> stream_tell(ApiInvocation& invocation);
    Result<void> stream_size(ApiInvocation& invocation);
    Result<void> stream_write(ApiInvocation& invocation);
    Result<void> stream_read(ApiInvocation& invocation);
    Result<void> stream_read_line(ApiInvocation& invocation);
    Result<void> stream_rewind(ApiInvocation& invocation);
    Result<void> stream_write_char(ApiInvocation& invocation);
    Result<void> flipper_format_get_raw_stream(ApiInvocation& invocation);
    Result<void> stream_write_cstring(ApiInvocation& invocation);
    Result<void> stream_copy(ApiInvocation& invocation);
    Result<void> file_stream_alloc(ApiInvocation& invocation);
    Result<void> file_stream_open(ApiInvocation& invocation);
    Result<void> file_stream_close(ApiInvocation& invocation);
    Result<void> file_stream_get_error(ApiInvocation& invocation);
    Result<void> string_stream_alloc(ApiInvocation& invocation);
    Result<void> saved_struct_load(ApiInvocation& invocation);
    Result<void> saved_struct_save(ApiInvocation& invocation);
    Result<void> buffered_file_stream_alloc(ApiInvocation& invocation);

    Result<std::shared_ptr<StreamObject>> stream_from(ApiInvocation& invocation, std::size_t index = 0);
    bool stream_seek_object(StreamObject& stream, std::int32_t offset, std::uint32_t offset_type);
    void stream_flush(const std::shared_ptr<StreamObject>& stream);

    struct FlipperFormatObject {
        std::vector<std::string> lines;
        std::string path;
        bool writable = false;
        bool dirty = false;
        std::size_t scan_pos = 0;
        // String-backed formats (flipper_format_string_alloc) flush into the
        // furi string on free instead of the filesystem.
        std::uint32_t string_handle = 0;
        // Backing StreamObject for flipper_format_get_raw_stream — callers
        // (totp secrets loading) rewind/seek the raw stream directly.
        std::uint32_t raw_stream_handle = 0;
    };

    StringWriter string_writer_;
    StringReader string_reader_;
};

} // namespace narval
