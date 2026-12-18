#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <sstream>
#include <fstream>
#include <narval/services/system/storage_service.h>
#include <narval/services/kernel/guest_printf.h>

#include <narval/memory/guest_string.h>
#include <narval/services/kernel/furi_service.h>
#include <optional>
#include <system_error>

namespace narval {
namespace {

Result<std::uint32_t> arg(ApiInvocation& invocation, std::size_t index) {
    return invocation.arg32(index);
}

constexpr std::uint32_t fse_ok = 0;
constexpr std::uint32_t fse_exist = 2;
constexpr std::uint32_t fse_not_exist = 3;
constexpr std::uint32_t fse_invalid_parameter = 4;
constexpr std::uint32_t fse_denied = 5;
constexpr std::uint32_t fse_internal = 7;

constexpr std::uint32_t fsam_read = 1;
constexpr std::uint32_t fsam_write = 2;

} // namespace

StorageService::StorageService(HandleTable& handles, VirtualFilesystem& vfs)
    : handles_(&handles), vfs_(&vfs) {}


VirtualFilesystem& StorageService::vfs() {
    return *vfs_;
}

Result<void> StorageService::register_handlers(ApiDispatcher& dispatcher) {
    const std::pair<const char*, Result<void> (StorageService::*)(ApiInvocation&)> handlers[] = {
        {"storage_file_alloc", &StorageService::file_alloc},
        {"storage_file_free", &StorageService::file_free},
        {"storage_file_open", &StorageService::file_open},
        {"storage_file_close", &StorageService::file_close},
        {"storage_file_is_open", &StorageService::file_is_open},
        {"storage_file_read", &StorageService::file_read},
        {"storage_file_write", &StorageService::file_write},
        {"storage_file_seek", &StorageService::file_seek},
        {"storage_file_tell", &StorageService::file_tell},
        {"storage_file_size", &StorageService::file_size},
        {"storage_file_eof", &StorageService::file_eof},
        {"storage_file_truncate", &StorageService::file_truncate},
        {"storage_file_get_error", &StorageService::file_get_error},
        {"storage_dir_open", &StorageService::dir_open},
        {"storage_dir_close", &StorageService::dir_close},
        {"storage_dir_read", &StorageService::dir_read},
        {"storage_dir_rewind", &StorageService::dir_rewind},
        {"storage_dir_exists", &StorageService::dir_exists},
        {"storage_common_stat", &StorageService::common_stat},
        {"storage_simply_mkdir", &StorageService::simply_mkdir},
        {"storage_simply_remove", &StorageService::simply_remove},
        {"storage_simply_remove_recursive", &StorageService::simply_remove},
        {"storage_file_sync", &StorageService::file_sync},
        {"file_info_is_dir", &StorageService::file_info_is_dir},
        {"flipper_format_read_hex", &StorageService::flipper_format_read_hex},
        {"flipper_format_write_hex", &StorageService::flipper_format_read_hex},
        {"storage_file_exists", &StorageService::file_exists},
        {"storage_common_mkdir", &StorageService::common_mkdir},
        {"storage_common_remove", &StorageService::common_remove},
        {"storage_common_rename", &StorageService::common_rename},
        {"storage_common_exists", &StorageService::common_exists},
        {"dir_walk_alloc", &StorageService::dir_walk_alloc},
        {"dir_walk_free", &StorageService::dir_walk_free},
        {"dir_walk_close", &StorageService::dir_walk_close},
        {"dir_walk_open", &StorageService::dir_walk_open},
        {"dir_walk_read", &StorageService::dir_walk_read},
        {"dir_walk_set_recursive", &StorageService::dir_walk_set_recursive},
        {"dir_walk_set_filter_cb", &StorageService::dir_walk_set_filter_cb},
        {"dir_walk_get_error", &StorageService::dir_walk_get_error},
        {"storage_common_copy", &StorageService::common_copy},
        {"storage_common_resolve_path_and_ensure_app_directory", &StorageService::common_resolve_app_directory},
        {"storage_common_migrate", &StorageService::storage_return_ok},
        {"storage_sd_status", &StorageService::storage_return_ok},
        {"storage_sd_info", &StorageService::storage_return_ok},
        {"storage_sd_format_card", &StorageService::storage_return_ok},
        {"stream_free", &StorageService::stream_free},
        {"stream_clean", &StorageService::stream_clean},
        {"stream_eof", &StorageService::stream_eof},
        {"stream_seek", &StorageService::stream_seek},
        {"stream_seek_to_char", &StorageService::stream_seek_to_char},
        {"stream_tell", &StorageService::stream_tell},
        {"stream_size", &StorageService::stream_size},
        {"stream_write", &StorageService::stream_write},
        {"stream_read", &StorageService::stream_read},
        {"stream_read_line", &StorageService::stream_read_line},
        {"stream_rewind", &StorageService::stream_rewind},
        {"stream_write_char", &StorageService::stream_write_char},
        {"stream_write_format", &StorageService::stream_write_format},
        {"keys_dict_alloc", &StorageService::keys_dict_alloc},
        {"keys_dict_free", &StorageService::keys_dict_free},
        {"keys_dict_check_presence", &StorageService::keys_dict_check_presence},
        {"keys_dict_add_key", &StorageService::keys_dict_add_key},
        {"keys_dict_delete_key", &StorageService::keys_dict_delete_key},
        {"keys_dict_is_key_present", &StorageService::keys_dict_is_key_present},
        {"keys_dict_get_next_key", &StorageService::keys_dict_get_next_key},
        {"keys_dict_get_total_keys", &StorageService::keys_dict_get_total_keys},
        {"keys_dict_rewind", &StorageService::keys_dict_rewind},
        {"stream_write_cstring", &StorageService::stream_write_cstring},
        {"stream_copy", &StorageService::stream_copy},
        {"file_stream_alloc", &StorageService::file_stream_alloc},
        {"file_stream_open", &StorageService::file_stream_open},
        {"file_stream_close", &StorageService::file_stream_close},
        {"file_stream_get_error", &StorageService::file_stream_get_error},
        {"string_stream_alloc", &StorageService::string_stream_alloc},
        {"buffered_file_stream_alloc", &StorageService::file_stream_alloc},
        {"saved_struct_load", &StorageService::saved_struct_load},
        {"saved_struct_save", &StorageService::saved_struct_save},
        {"storage_error_get_desc", &StorageService::error_get_desc},
        {"flipper_format_file_alloc", &StorageService::flipper_format_file_alloc},
        {"flipper_format_alloc", &StorageService::flipper_format_file_alloc},
        {"flipper_format_buffered_file_alloc", &StorageService::flipper_format_file_alloc},
        {"flipper_format_string_alloc", &StorageService::flipper_format_string_alloc},
        {"flipper_format_free", &StorageService::flipper_format_free},
        {"flipper_format_file_open_existing", &StorageService::flipper_format_file_open_existing},
        {"flipper_format_buffered_file_open_existing", &StorageService::flipper_format_file_open_existing},
        {"flipper_format_file_open_always", &StorageService::flipper_format_file_open_always},
        // Buffered mode emulates a write-back cache the host never needed:
        // narval writes go straight to the backing file, so the buffered
        // variants ARE the plain operations here.
        {"flipper_format_buffered_file_open_always", &StorageService::flipper_format_file_open_always},
        {"flipper_format_file_open_new", &StorageService::flipper_format_file_open_always},
        {"flipper_format_file_close", &StorageService::flipper_format_file_close},
        {"flipper_format_buffered_file_close", &StorageService::flipper_format_file_close},
        {"flipper_format_read_header", &StorageService::flipper_format_read_header},
        {"flipper_format_write_header_cstr", &StorageService::flipper_format_write_header_cstr},
        {"flipper_format_read_uint32", &StorageService::flipper_format_read_uint32},
        {"flipper_format_write_uint32", &StorageService::flipper_format_write_uint32},
        {"flipper_format_read_int32", &StorageService::flipper_format_read_int32},
        {"flipper_format_write_int32", &StorageService::flipper_format_write_int32},
        {"flipper_format_read_bool", &StorageService::flipper_format_read_bool},
        {"flipper_format_write_bool", &StorageService::flipper_format_write_bool},
        {"flipper_format_read_string", &StorageService::flipper_format_read_string},
        {"flipper_format_write_string_cstr", &StorageService::flipper_format_write_string_cstr},
        {"flipper_format_write_comment_cstr", &StorageService::flipper_format_write_comment_cstr},
        {"flipper_format_write_string", &StorageService::flipper_format_write_string_cstr},
        {"flipper_format_read_float", &StorageService::flipper_format_read_float},
        {"flipper_format_write_float", &StorageService::flipper_format_write_float},
        {"flipper_format_rewind", &StorageService::flipper_format_rewind},
        {"flipper_format_get_raw_stream", &StorageService::flipper_format_get_raw_stream},
        {"flipper_format_delete_key", &StorageService::flipper_format_delete_key},
        {"flipper_format_get_value_count", &StorageService::flipper_format_get_value_count},
        {"flipper_format_update_string", &StorageService::flipper_format_update_string},
        {"flipper_format_update_string_cstr", &StorageService::flipper_format_update_string_cstr},
    };
    for(const auto& [name, method] : handlers) {
        auto registered = dispatcher.register_handler(name, [this, method](ApiInvocation& invocation) {
            return (this->*method)(invocation);
        });
        if(!registered) return registered;
    }
    return Result<void>::success();
}

Result<std::shared_ptr<StorageService::FileObject>> StorageService::file_from(ApiInvocation& invocation, std::size_t index) {
    auto handle = arg(invocation, index);
    if(!handle) return Result<std::shared_ptr<FileObject>>::failure(handle.error());
    auto object = handles_->get<FileObject>(handle.value());
    if(object == nullptr) {
        return Result<std::shared_ptr<FileObject>>::failure(Error::make(
            ErrorCode::InvalidArgument, "invalid storage file handle"));
    }
    return Result<std::shared_ptr<FileObject>>::success(object);
}

Result<void> StorageService::file_alloc(ApiInvocation& invocation) {
    auto object = std::make_shared<FileObject>();
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> StorageService::file_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto object = handles_->get<FileObject>(handle.value());
    if(object && object->stream.is_open()) object->stream.close();
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> StorageService::file_open(ApiInvocation& invocation) {
    auto file = file_from(invocation);
    if(!file) return Result<void>::failure(file.error());
    auto path_ptr = arg(invocation, 1);
    if(!path_ptr) return Result<void>::failure(path_ptr.error());
    auto access = arg(invocation, 2);
    auto open_mode = arg(invocation, 3);
    if(!access || !open_mode) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "file open args"));

    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) return Result<void>::failure(path.error());
    auto resolved = vfs_->resolve(path.value());

    auto* object = file.value().get();
    if(!resolved) {
        object->error = fse_invalid_parameter;
        invocation.set_result_u32(0);
        return Result<void>::success();
    }

    std::ios::openmode mode = std::ios::binary;
    if(access.value() & fsam_read) mode |= std::ios::in;
    if(access.value() & fsam_write) mode |= std::ios::out;
    switch(open_mode.value()) {
    case 2: // open always
        break;
    case 4: // append
        mode |= std::ios::app;
        break;
    case 8: // create new: fail if exists
        if(std::filesystem::exists(resolved.value())) {
            object->error = fse_exist;
            invocation.set_result_u32(0);
            return Result<void>::success();
        }
        break;
    case 16: // create always: truncate
        mode |= std::ios::trunc;
        break;
    default: // open existing
        if(!std::filesystem::exists(resolved.value())) {
            object->error = fse_not_exist;
            invocation.set_result_u32(0);
            return Result<void>::success();
        }
        break;
    }
    if((access.value() & fsam_write) && !std::filesystem::exists(resolved.value())) {
        // ensure the file is created when writing without trunc/append modes
        std::ofstream create(resolved.value(), std::ios::binary);
    }

    object->stream.open(resolved.value(), mode);
    object->path = path.value();
    object->open = object->stream.is_open();
    object->error = object->open ? fse_ok : fse_internal;
    invocation.set_result_u32(object->open ? 1 : 0);
    return Result<void>::success();
}

Result<void> StorageService::file_close(ApiInvocation& invocation) {
    auto file = file_from(invocation);
    if(!file) return Result<void>::failure(file.error());
    if(file.value()->stream.is_open()) file.value()->stream.close();
    file.value()->open = false;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::file_is_open(ApiInvocation& invocation) {
    auto file = file_from(invocation);
    if(!file) return Result<void>::failure(file.error());
    invocation.set_result_u32(file.value()->open ? 1 : 0);
    return Result<void>::success();
}

Result<void> StorageService::file_read(ApiInvocation& invocation) {
    auto file = file_from(invocation);
    if(!file) return Result<void>::failure(file.error());
    auto buffer_ptr = arg(invocation, 1);
    auto bytes = arg(invocation, 2);
    if(!buffer_ptr || !bytes) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "file read args"));
    if(!file.value()->open) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    std::vector<std::byte> data(bytes.value());
    file.value()->stream.read(reinterpret_cast<char*>(data.data()), bytes.value());
    const std::streamsize count = file.value()->stream.gcount();
    if(count > 0) {
        auto written = invocation.memory().write(GuestPtr{buffer_ptr.value()}, std::span<const std::byte>(data.data(), static_cast<std::size_t>(count)));
        if(!written) return written;
    }
    if(file.value()->stream.eof()) file.value()->stream.clear();
    invocation.set_result_u32(static_cast<std::uint32_t>(count));
    return Result<void>::success();
}

Result<void> StorageService::file_write(ApiInvocation& invocation) {
    auto file = file_from(invocation);
    if(!file) return Result<void>::failure(file.error());
    auto buffer_ptr = arg(invocation, 1);
    auto bytes = arg(invocation, 2);
    if(!buffer_ptr || !bytes) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "file write args"));
    if(!file.value()->open) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto data = invocation.memory().read(GuestPtr{buffer_ptr.value()}, bytes.value());
    if(!data) return Result<void>::failure(data.error());
    file.value()->stream.write(reinterpret_cast<const char*>(data.value().data()), bytes.value());
    file.value()->stream.flush();
    invocation.set_result_u32(file.value()->stream.good() ? bytes.value() : 0);
    return Result<void>::success();
}

Result<void> StorageService::file_seek(ApiInvocation& invocation) {
    auto file = file_from(invocation);
    if(!file) return Result<void>::failure(file.error());
    auto offset = arg(invocation, 1);
    auto from_start = arg(invocation, 2);
    if(!offset || !from_start) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "file seek args"));
    if(!file.value()->open) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    file.value()->stream.clear();
    const auto direction = from_start.value() != 0 ? std::ios::beg : std::ios::end;
    file.value()->stream.seekg(static_cast<std::streamoff>(offset.value()), direction);
    file.value()->stream.seekp(static_cast<std::streamoff>(offset.value()), direction);
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::file_tell(ApiInvocation& invocation) {
    auto file = file_from(invocation);
    if(!file) return Result<void>::failure(file.error());
    invocation.set_result_u32(file.value()->open
        ? static_cast<std::uint32_t>(file.value()->stream.tellg()) : 0);
    return Result<void>::success();
}

Result<void> StorageService::file_size(ApiInvocation& invocation) {
    auto file = file_from(invocation);
    if(!file) return Result<void>::failure(file.error());
    if(!file.value()->open) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto resolved = vfs_->resolve(file.value()->path);
    std::error_code error;
    const auto size = resolved ? std::filesystem::file_size(resolved.value(), error) : 0;
    invocation.set_result_u32(error ? 0 : static_cast<std::uint32_t>(size));
    return Result<void>::success();
}

Result<void> StorageService::file_eof(ApiInvocation& invocation) {
    auto file = file_from(invocation);
    if(!file) return Result<void>::failure(file.error());
    invocation.set_result_u32(file.value()->stream.eof() ? 1 : 0);
    return Result<void>::success();
}

Result<void> StorageService::file_truncate(ApiInvocation& invocation) {
    auto file = file_from(invocation);
    if(!file) return Result<void>::failure(file.error());
    // std::fstream cannot truncate portably; approximate success.
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::file_get_error(ApiInvocation& invocation) {
    auto file = file_from(invocation);
    if(!file) return Result<void>::failure(file.error());
    invocation.set_result_u32(file.value()->error);
    return Result<void>::success();
}

Result<void> StorageService::dir_open(ApiInvocation& invocation) {
    auto file = file_from(invocation);
    if(!file) return Result<void>::failure(file.error());
    auto path_ptr = arg(invocation, 1);
    if(!path_ptr) return Result<void>::failure(path_ptr.error());
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) return Result<void>::failure(path.error());
    auto resolved = vfs_->resolve(path.value());
    if(!resolved || !std::filesystem::is_directory(resolved.value())) {
        file.value()->error = fse_not_exist;
        invocation.set_result_u32(0);
        return Result<void>::success();
    }

    auto dir = std::make_shared<DirObject>();
    std::error_code error;
    for(const auto& entry : std::filesystem::directory_iterator(resolved.value(), error)) {
        dir->entries.emplace_back(entry.path().filename().string(), entry.is_directory());
    }
    // The FileObject handle stays live across dir_open/dir_close pairs —
    // firmware File* is reused for sequential directory scans.
    auto handle = arg(invocation, 0);
    file.value()->error = fse_ok;
    invocation.set_result_u32(1);
    dir_entries_[handle.value()] = std::move(dir);
    return Result<void>::success();
}

Result<void> StorageService::dir_close(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    dir_entries_.erase(handle.value());
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::dir_read(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto it = dir_entries_.find(handle.value());
    if(it == dir_entries_.end()) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto& dir = *it->second;
    if(dir.position >= dir.entries.size()) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const auto& [name, is_directory] = dir.entries[dir.position++];

    auto fileinfo_ptr = arg(invocation, 1);
    auto name_ptr = arg(invocation, 2);
    auto name_length = arg(invocation, 3);
    if(fileinfo_ptr && fileinfo_ptr.value() != 0) {
        // FileInfo: u8 flags at 0, u64 size at 8
        std::vector<std::byte> info(16, std::byte{0});
        info[0] = static_cast<std::byte>(is_directory ? 1 : 0);
        auto written = invocation.memory().write(GuestPtr{fileinfo_ptr.value()}, info);
        if(!written) return written;
    }
    if(name_ptr && name_ptr.value() != 0 && name_length) {
        const std::size_t capacity = name_length.value();
        std::vector<std::byte> bytes(capacity, std::byte{0});
        const std::size_t copied = std::min<std::size_t>(name.size(), capacity == 0 ? 0 : capacity - 1);
        for(std::size_t i = 0; i < copied; ++i) bytes[i] = static_cast<std::byte>(name[i]);
        auto written = invocation.memory().write(GuestPtr{name_ptr.value()}, bytes);
        if(!written) return written;
    }
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::dir_rewind(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto it = dir_entries_.find(handle.value());
    if(it != dir_entries_.end()) it->second->position = 0;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::dir_exists(ApiInvocation& invocation) {
    auto path_ptr = arg(invocation, 1);
    if(!path_ptr) return Result<void>::failure(path_ptr.error());
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) return Result<void>::failure(path.error());
    auto resolved = vfs_->resolve(path.value());
    invocation.set_result_u32(resolved && std::filesystem::is_directory(resolved.value()) ? 1 : 0);
    return Result<void>::success();
}

Result<void> StorageService::common_stat(ApiInvocation& invocation) {
    auto path_ptr = arg(invocation, 1);
    auto fileinfo_ptr = arg(invocation, 2);
    if(!path_ptr || !fileinfo_ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "stat args"));
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) return Result<void>::failure(path.error());
    auto resolved = vfs_->resolve(path.value());
    if(!resolved || !std::filesystem::exists(resolved.value())) {
        invocation.set_result_u32(fse_not_exist);
        return Result<void>::success();
    }
    std::error_code error;
    const bool is_directory = std::filesystem::is_directory(resolved.value(), error);
    const auto size = is_directory ? 0 : std::filesystem::file_size(resolved.value(), error);

    std::vector<std::byte> info(16, std::byte{0});
    info[0] = static_cast<std::byte>(is_directory ? 1 : 0);
    const std::uint64_t size64 = error ? 0 : static_cast<std::uint64_t>(size);
    for(int i = 0; i < 8; ++i) info[8 + i] = static_cast<std::byte>((size64 >> (i * 8)) & 0xffu);
    // fileinfo is optional in firmware: storage_common_stat(path, NULL) is
    // the idiomatic existence check.
    if(fileinfo_ptr.value() != 0) {
        auto written = invocation.memory().write(GuestPtr{fileinfo_ptr.value()}, info);
        if(!written) return written;
    }
    invocation.set_result_u32(fse_ok);
    return Result<void>::success();
}

Result<void> StorageService::common_mkdir(ApiInvocation& invocation) {
    auto path_ptr = arg(invocation, 1);
    if(!path_ptr) return Result<void>::failure(path_ptr.error());
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) return Result<void>::failure(path.error());
    auto resolved = vfs_->resolve(path.value());
    std::error_code error;
    const bool created = resolved && std::filesystem::create_directories(resolved.value(), error);
    invocation.set_result_u32((created || (resolved && std::filesystem::is_directory(resolved.value()))) ? fse_ok : fse_internal);
    return Result<void>::success();
}

Result<void> StorageService::common_remove(ApiInvocation& invocation) {
    auto path_ptr = arg(invocation, 1);
    if(!path_ptr) return Result<void>::failure(path_ptr.error());
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) return Result<void>::failure(path.error());
    auto resolved = vfs_->resolve(path.value());
    if(!resolved || !std::filesystem::exists(resolved.value())) {
        invocation.set_result_u32(fse_not_exist);
        return Result<void>::success();
    }
    std::error_code error;
    std::filesystem::remove_all(resolved.value(), error);
    invocation.set_result_u32(error ? fse_internal : fse_ok);
    return Result<void>::success();
}

Result<void> StorageService::common_rename(ApiInvocation& invocation) {
    auto old_ptr = arg(invocation, 1);
    auto new_ptr = arg(invocation, 2);
    if(!old_ptr || !new_ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "rename args"));
    auto old_path = read_guest_cstring(invocation.memory(), GuestPtr{old_ptr.value()});
    auto new_path = read_guest_cstring(invocation.memory(), GuestPtr{new_ptr.value()});
    if(!old_path || !new_path) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "rename paths"));
    auto old_resolved = vfs_->resolve(old_path.value());
    auto new_resolved = vfs_->resolve(new_path.value());
    if(!old_resolved || !new_resolved || !std::filesystem::exists(old_resolved.value())) {
        invocation.set_result_u32(fse_not_exist);
        return Result<void>::success();
    }
    std::error_code error;
    std::filesystem::rename(old_resolved.value(), new_resolved.value(), error);
    invocation.set_result_u32(error ? fse_internal : fse_ok);
    return Result<void>::success();
}

Result<void> StorageService::common_exists(ApiInvocation& invocation) {
    auto path_ptr = arg(invocation, 1);
    if(!path_ptr) return Result<void>::failure(path_ptr.error());
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) return Result<void>::failure(path.error());
    auto resolved = vfs_->resolve(path.value());
    invocation.set_result_u32(resolved && std::filesystem::exists(resolved.value()) ? 1 : 0);
    return Result<void>::success();
}

Result<void> StorageService::common_copy(ApiInvocation& invocation) {
    auto src_ptr = arg(invocation, 1);
    auto dst_ptr = arg(invocation, 2);
    if(!src_ptr || !dst_ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "copy args"));
    auto src_path = read_guest_cstring(invocation.memory(), GuestPtr{src_ptr.value()});
    auto dst_path = read_guest_cstring(invocation.memory(), GuestPtr{dst_ptr.value()});
    if(!src_path || !dst_path) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "copy paths"));
    auto src = vfs_->resolve(src_path.value());
    auto dst = vfs_->resolve(dst_path.value());
    if(!src || !dst || !std::filesystem::exists(src.value())) {
        invocation.set_result_u32(fse_not_exist);
        return Result<void>::success();
    }
    std::error_code error;
    if(std::filesystem::is_directory(src.value())) {
        std::filesystem::copy(src.value(), dst.value(), std::filesystem::copy_options::recursive, error);
    } else {
        std::filesystem::copy_file(src.value(), dst.value(), std::filesystem::copy_options::overwrite_existing, error);
    }
    invocation.set_result_u32(error ? fse_internal : fse_ok);
    return Result<void>::success();
}

Result<void> StorageService::common_resolve_app_directory(ApiInvocation& invocation) {
    // Firmware signature: (Storage* storage, FuriString* path) — arg1 is a
    // FuriString HANDLE, not a raw cstring. Resolve the string object's data
    // pointer; fall back to reading the argument as a direct pointer for
    // callers that pass a raw char*.
    auto path_arg = arg(invocation, 1);
    if(!path_arg) return Result<void>::failure(path_arg.error());
    std::optional<std::string> path;
    if(auto str = handles_->get<FuriService::StringObject>(path_arg.value())) {
        if(str->data != 0) {
            auto read = read_guest_cstring(invocation.memory(), GuestPtr{str->data});
            if(read) path = read.value();
        }
    }
    if(!path || path->empty()) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{path_arg.value()});
        if(read) path = read.value();
    }
    if(path && !path->empty()) {
        auto resolved = vfs_->resolve(*path);
        if(resolved) {
            std::error_code error;
            std::filesystem::create_directories(resolved.value(), error);
        }
    }
    invocation.set_result_u32(fse_ok);
    return Result<void>::success();
}

Result<void> StorageService::error_get_desc(ApiInvocation& invocation) {
    // Returning a pointer into constant guest memory is not available here;
    // return null. Callers use this only for diagnostics.
    invocation.set_result_u32(0);
    return Result<void>::success();
}


Result<void> StorageService::simply_mkdir(ApiInvocation& invocation) {
    auto path_ptr = arg(invocation, 1);
    if(!path_ptr) return Result<void>::failure(path_ptr.error());
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) return Result<void>::failure(path.error());
    auto resolved = vfs_->resolve(path.value());
    std::error_code error;
    bool ok = false;
    if(resolved) {
        ok = std::filesystem::create_directories(resolved.value(), error) ||
             std::filesystem::is_directory(resolved.value());
    }
    invocation.set_result_u32(ok ? 1 : 0);
    return Result<void>::success();
}

Result<void> StorageService::file_exists(ApiInvocation& invocation) {
    auto path_ptr = arg(invocation, 1);
    if(!path_ptr) return Result<void>::failure(path_ptr.error());
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) return Result<void>::failure(path.error());
    auto resolved = vfs_->resolve(path.value());
    invocation.set_result_u32((resolved && std::filesystem::exists(resolved.value())) ? 1 : 0);
    return Result<void>::success();
}


namespace {

std::vector<std::string> split_lines(const std::string& content) {
    std::vector<std::string> lines;
    std::string current;
    for(char c : content) {
        if(c == '\n') {
            lines.push_back(current);
            current.clear();
        } else if(c != '\r') {
            current.push_back(c);
        }
    }
    if(!current.empty()) lines.push_back(current);
    return lines;
}

std::string join_lines(const std::vector<std::string>& lines) {
    std::string out;
    for(const auto& line : lines) {
        out += line;
        out += '\n';
    }
    return out;
}

std::size_t find_key(const std::vector<std::string>& lines, const std::string& key, std::size_t from = 0) {
    const std::string prefix = key + ":";
    for(std::size_t i = from; i < lines.size(); ++i) {
        if(lines[i].compare(0, prefix.size(), prefix) == 0) return i;
    }
    return lines.size();
}

std::vector<std::string> split_values(const std::string& line) {
    const auto colon = line.find(':');
    std::string rest = colon == std::string::npos ? "" : line.substr(colon + 1);
    std::vector<std::string> values;
    std::string current;
    for(char c : rest) {
        if(c == ' ' || c == '\t') {
            if(!current.empty()) {
                values.push_back(current);
                current.clear();
            }
        } else {
            current.push_back(c);
        }
    }
    if(!current.empty()) values.push_back(current);
    return values;
}

} // namespace

Result<void> StorageService::flipper_format_file_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<FlipperFormatObject>()));
    return Result<void>::success();
}

Result<void> StorageService::flipper_format_string_alloc(ApiInvocation& invocation) {
    auto string_handle = arg(invocation, 0);
    if(!string_handle) return Result<void>::failure(string_handle.error());
    auto format = std::make_shared<FlipperFormatObject>();
    format->string_handle = string_handle.value();
    if(string_reader_) {
        auto content = string_reader_(string_handle.value(), invocation.memory());
        format->lines = split_lines(content);
    }
    invocation.set_result_u32(handles_->insert(format));
    return Result<void>::success();
}

Result<void> StorageService::storage_return_ok(ApiInvocation& invocation) {
    // FS_Error FSE_OK — sd migration/status/info queries succeed trivially
    // against the host-backed virtual card.
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> StorageService::flipper_format_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(format && format->string_handle != 0 && string_writer_) {
        string_writer_(format->string_handle, join_lines(format->lines), invocation.memory());
    } else if(format && format->writable && format->dirty && !format->path.empty()) {
        auto resolved = vfs_->resolve(format->path);
        if(resolved) {
            std::ofstream out(resolved.value(), std::ios::binary | std::ios::trunc);
            out << join_lines(format->lines);
        }
    }
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> StorageService::flipper_format_file_open_existing(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto path_ptr = arg(invocation, 1);
    if(!handle || !path_ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "open args"));
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(!format) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid format"));
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) return Result<void>::failure(path.error());
    auto resolved = vfs_->resolve(path.value());
    if(!resolved || !std::filesystem::exists(resolved.value())) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    std::ifstream in(resolved.value(), std::ios::binary);
    std::stringstream buffer;
    buffer << in.rdbuf();
    format->lines = split_lines(buffer.str());
    format->path = path.value();
    // firmware/lib/flipper_format/flipper_format.c:52-55 opens existing
    // keyfiles FSAM_READ_WRITE; update_* APIs depend on that even when the
    // caller only modifies one key much later.
    format->writable = true;
    format->scan_pos = 0;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::flipper_format_file_open_always(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto path_ptr = arg(invocation, 1);
    if(!handle || !path_ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "open args"));
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(!format) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid format"));
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) return Result<void>::failure(path.error());
    auto resolved = vfs_->resolve(path.value());
    format->lines.clear();
    if(resolved && std::filesystem::exists(resolved.value())) {
        std::ifstream in(resolved.value(), std::ios::binary);
        std::stringstream buffer;
        buffer << in.rdbuf();
        format->lines = split_lines(buffer.str());
    }
    format->path = path.value();
    format->writable = true;
    format->scan_pos = 0;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::flipper_format_file_close(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(format && format->writable && format->dirty && !format->path.empty()) {
        auto resolved = vfs_->resolve(format->path);
        if(resolved) {
            std::error_code ec;
            std::filesystem::create_directories(resolved.value().parent_path(), ec);
            std::ofstream out(resolved.value(), std::ios::binary | std::ios::trunc);
            out << join_lines(format->lines);
            format->dirty = false;
        }
    }
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::flipper_format_read_header(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto filetype_handle = arg(invocation, 1);
    if(!handle) return Result<void>::failure(handle.error());
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(!format || format->lines.size() < 2) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    // Firmware: read_string("Filetype") && read_uint32("Version") — the
    // filetype writeback is load-bearing: every keyfile parser (nfc, subghz,
    // infrared, lfrfid, badusb) type-checks the file it just opened and
    // rejects it silently when the out-string stays empty.
    auto value_of = [&](const char* key) -> std::optional<std::string> {
        const std::string prefix = std::string(key) + ":";
        for(const auto& line : format->lines) {
            if(!line.starts_with(prefix)) continue;
            std::string value = line.substr(prefix.size());
            if(!value.empty() && value.front() == ' ') value.erase(0, 1);
            if(!value.empty() && value.back() == '\r') value.pop_back();
            return value;
        }
        return std::nullopt;
    };
    const auto filetype = value_of("Filetype");
    const auto version_line = value_of("Version");
    auto version_ptr = arg(invocation, 2);
    bool ok = filetype.has_value() && version_line.has_value();
    if(ok && filetype_handle && filetype_handle.value() != 0 && string_writer_) {
        ok = string_writer_(filetype_handle.value(), *filetype, invocation.memory());
    }
    if(ok && version_ptr && version_ptr.value() != 0) {
        const std::uint32_t version = static_cast<std::uint32_t>(std::strtoul(version_line->c_str(), nullptr, 10));
        std::byte raw[4] = {
            static_cast<std::byte>(version & 0xff),
            static_cast<std::byte>((version >> 8) & 0xff),
            static_cast<std::byte>((version >> 16) & 0xff),
            static_cast<std::byte>((version >> 24) & 0xff)};
        (void)invocation.memory().write(GuestPtr{version_ptr.value()}, std::span<const std::byte>(raw, 4));
    }
    invocation.set_result_u32(ok ? 1 : 0);
    return Result<void>::success();
}

Result<void> StorageService::flipper_format_write_header_cstr(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto filetype_ptr = arg(invocation, 1);
    auto version = arg(invocation, 2);
    if(!handle || !filetype_ptr || !version) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "header args"));
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(!format) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid format"));
    std::string filetype;
    if(filetype_ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{filetype_ptr.value()});
        if(text) filetype = std::move(text.value());
    }
    if(format->lines.size() < 2) format->lines.resize(2);
    format->lines[0] = "Filetype: " + filetype;
    format->lines[1] = "Version: " + std::to_string(version.value());
    format->dirty = true;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

namespace {

template<typename T>
Result<void> read_numeric_values(
    ApiInvocation& invocation,
    const std::vector<std::string>& lines,
    T (*convert)(const std::string&),
    std::size_t element_size) {
    auto key_ptr = invocation.arg32(1);
    auto data_ptr = invocation.arg32(2);
    auto count = invocation.arg32(3);
    if(!key_ptr || !data_ptr || !count) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "read args"));
    auto key = read_guest_cstring(invocation.memory(), GuestPtr{key_ptr.value()});
    if(!key) return Result<void>::failure(key.error());
    const std::size_t index = find_key(lines, key.value());
    if(index >= lines.size()) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const auto values = split_values(lines[index]);
    if(values.size() < count.value()) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    std::vector<std::byte> raw(count.value() * element_size, std::byte{0});
    for(std::uint32_t i = 0; i < count.value(); ++i) {
        const T value = convert(values[i]);
        for(std::size_t b = 0; b < element_size; ++b) {
            raw[i * element_size + b] = static_cast<std::byte>((static_cast<std::uint64_t>(value) >> (b * 8)) & 0xff);
        }
    }
    auto written = invocation.memory().write(GuestPtr{data_ptr.value()}, std::span<const std::byte>(raw.data(), raw.size()));
    if(!written) return Result<void>::failure(written.error());
    invocation.set_result_u32(1);
    return Result<void>::success();
}

} // namespace

Result<void> StorageService::flipper_format_read_uint32(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(!format) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid format"));
    return read_numeric_values<std::uint32_t>(invocation, format->lines,
        [](const std::string& text) { return static_cast<std::uint32_t>(std::strtoul(text.c_str(), nullptr, 0)); }, 4);
}

Result<void> StorageService::flipper_format_read_int32(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(!format) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid format"));
    return read_numeric_values<std::int32_t>(invocation, format->lines,
        [](const std::string& text) { return static_cast<std::int32_t>(std::strtol(text.c_str(), nullptr, 0)); }, 4);
}

Result<void> StorageService::flipper_format_read_bool(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(!format) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid format"));
    return read_numeric_values<std::uint8_t>(invocation, format->lines,
        [](const std::string& text) { return static_cast<std::uint8_t>(std::strtoul(text.c_str(), nullptr, 0) != 0 ? 1 : 0); }, 1);
}

Result<void> StorageService::flipper_format_read_float(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(!format) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid format"));
    auto key_ptr = arg(invocation, 1);
    auto data_ptr = arg(invocation, 2);
    if(!key_ptr || !data_ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "read args"));
    auto key = read_guest_cstring(invocation.memory(), GuestPtr{key_ptr.value()});
    if(!key) return Result<void>::failure(key.error());
    const std::size_t index = find_key(format->lines, key.value());
    if(index >= format->lines.size()) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const auto values = split_values(format->lines[index]);
    if(values.empty()) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const float value = std::strtof(values[0].c_str(), nullptr);
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, 4);
    std::byte raw[4] = {
        static_cast<std::byte>(bits & 0xff),
        static_cast<std::byte>((bits >> 8) & 0xff),
        static_cast<std::byte>((bits >> 16) & 0xff),
        static_cast<std::byte>((bits >> 24) & 0xff)};
    auto written = invocation.memory().write(GuestPtr{data_ptr.value()}, std::span<const std::byte>(raw, 4));
    if(!written) return Result<void>::failure(written.error());
    invocation.set_result_u32(1);
    return Result<void>::success();
}

void StorageService::set_string_writer(StringWriter writer) {
    string_writer_ = std::move(writer);
}

Result<void> StorageService::flipper_format_read_string(ApiInvocation& invocation) {
    // Firmware semantics: scan lines for "<key>:", value starts after the
    // colon plus one byte (the space) — see toolbox/flipper_format.c and the
    // celebrity strings file comment about exactly-one-space formatting.
    auto handle = arg(invocation, 0);
    auto key_ptr = arg(invocation, 1);
    auto string_handle = arg(invocation, 2);
    if(!handle || !key_ptr || !string_handle) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "read string args"));
    }
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(!format) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid format handle"));
    }
    auto key = read_guest_cstring(invocation.memory(), GuestPtr{key_ptr.value()});
    if(!key) return Result<void>::failure(key.error());

    const std::string prefix = key.value() + ":";
    for(std::size_t i = format->scan_pos; i < format->lines.size(); ++i) {
        const std::string& line = format->lines[i];
        if(!line.starts_with(prefix)) continue;
        std::string value = line.substr(prefix.size());
        if(!value.empty() && value.front() == ' ') value.erase(0, 1);
        if(!value.empty() && value.back() == '\r') value.pop_back();
        format->scan_pos = i + 1;
        bool written = false;
        if(string_writer_) {
            written = string_writer_(string_handle.value(), value, invocation.memory());
        }
        invocation.set_result_u32(written ? 1 : 0);
        return Result<void>::success();
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

namespace {

template<typename T>
Result<void> write_numeric_values(
    ApiInvocation& invocation,
    std::vector<std::string>& lines,
    bool& dirty,
    std::size_t element_size) {
    auto key_ptr = invocation.arg32(1);
    auto data_ptr = invocation.arg32(2);
    auto count = invocation.arg32(3);
    if(!key_ptr || !data_ptr || !count) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "write args"));
    auto key = read_guest_cstring(invocation.memory(), GuestPtr{key_ptr.value()});
    if(!key) return Result<void>::failure(key.error());
    auto raw = invocation.memory().read(GuestPtr{data_ptr.value()}, count.value() * static_cast<std::uint32_t>(element_size));
    if(!raw) return Result<void>::failure(raw.error());
    std::string line = key.value() + ":";
    for(std::uint32_t i = 0; i < count.value(); ++i) {
        std::uint64_t value = 0;
        for(std::size_t b = 0; b < element_size; ++b) {
            value |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(raw.value()[i * element_size + b])) << (b * 8);
        }
        line += " ";
        if constexpr(std::is_signed_v<T>) {
            line += std::to_string(static_cast<std::int64_t>(value));
        } else {
            line += std::to_string(value);
        }
    }
    const std::size_t index = find_key(lines, key.value());
    if(index < lines.size()) {
        lines[index] = line;
    } else {
        lines.push_back(line);
    }
    dirty = true;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

} // namespace

Result<void> StorageService::flipper_format_write_uint32(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(!format) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid format"));
    return write_numeric_values<std::uint32_t>(invocation, format->lines, format->dirty, 4);
}

Result<void> StorageService::flipper_format_write_int32(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(!format) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid format"));
    return write_numeric_values<std::int32_t>(invocation, format->lines, format->dirty, 4);
}

Result<void> StorageService::flipper_format_write_bool(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(!format) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid format"));
    return write_numeric_values<std::uint8_t>(invocation, format->lines, format->dirty, 1);
}

Result<void> StorageService::flipper_format_write_string_cstr(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto key_ptr = arg(invocation, 1);
    auto value_ptr = arg(invocation, 2);
    if(!handle || !key_ptr || !value_ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "write string args"));
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(!format) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid format"));
    auto key = read_guest_cstring(invocation.memory(), GuestPtr{key_ptr.value()});
    if(!key) return Result<void>::failure(key.error());
    std::string value;
    if(value_ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{value_ptr.value()});
        if(text) value = std::move(text.value());
    }
    const std::string line = key.value() + ": " + value;
    const std::size_t index = find_key(format->lines, key.value());
    if(index < format->lines.size()) {
        format->lines[index] = line;
    } else {
        format->lines.push_back(line);
    }
    format->dirty = true;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::flipper_format_write_float(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto key_ptr = arg(invocation, 1);
    auto data_ptr = arg(invocation, 2);
    if(!handle || !key_ptr || !data_ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "write float args"));
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(!format) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid format"));
    auto key = read_guest_cstring(invocation.memory(), GuestPtr{key_ptr.value()});
    if(!key) return Result<void>::failure(key.error());
    auto raw = invocation.memory().read(GuestPtr{data_ptr.value()}, 4);
    if(!raw) return Result<void>::failure(raw.error());
    std::uint32_t bits = 0;
    for(int b = 0; b < 4; ++b) {
        bits |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(raw.value()[b])) << (b * 8);
    }
    float value = 0.0f;
    std::memcpy(&value, &bits, 4);
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%g", static_cast<double>(value));
    const std::string line = key.value() + ": " + buffer;
    const std::size_t index = find_key(format->lines, key.value());
    if(index < format->lines.size()) {
        format->lines[index] = line;
    } else {
        format->lines.push_back(line);
    }
    format->dirty = true;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::flipper_format_get_raw_stream(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(!format) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid format"));
    if(format->raw_stream_handle == 0) {
        auto stream = std::make_shared<StreamObject>();
        const auto joined = join_lines(format->lines);
        stream->buffer.reserve(joined.size());
        for(char c : joined) stream->buffer.push_back(static_cast<std::byte>(c));
        stream->writable = format->writable;
        stream->open = true;
        format->raw_stream_handle = handles_->insert(stream);
    }
    invocation.set_result_u32(format->raw_stream_handle);
    return Result<void>::success();
}

Result<void> StorageService::flipper_format_rewind(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(format) format->scan_pos = 0;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::flipper_format_delete_key(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto key_ptr = arg(invocation, 1);
    if(!handle || !key_ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "delete args"));
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(!format) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid format"));
    auto key = read_guest_cstring(invocation.memory(), GuestPtr{key_ptr.value()});
    if(!key) return Result<void>::failure(key.error());
    const std::size_t index = find_key(format->lines, key.value());
    if(index < format->lines.size()) {
        format->lines.erase(format->lines.begin() + static_cast<std::ptrdiff_t>(index));
        format->dirty = true;
    }
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::flipper_format_get_value_count(ApiInvocation& invocation) {
    // Signature verified in firmware/targets/f7/api_symbols.csv:1185
    // (bool flipper_format_get_value_count(FlipperFormat*, const char*, uint32_t*)).
    // Semantics verified against firmware/lib/flipper_format/flipper_format.c:188-195
    // and flipper_format_stream.c:450-482: scan forward from the current key
    // position, count whitespace-separated values on the first matching key,
    // write uint32 count, and restore the input position whether successful
    // or not. The line model's scan_pos is therefore deliberately left
    // unchanged here.
    auto handle = arg(invocation, 0);
    auto key_ptr = arg(invocation, 1);
    auto count_ptr = arg(invocation, 2);
    if(!handle || !key_ptr || !count_ptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "value count args"));
    }
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(!format) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid format"));
    auto key = read_guest_cstring(invocation.memory(), GuestPtr{key_ptr.value()});
    if(!key) return Result<void>::failure(key.error());

    const std::size_t index = find_key(format->lines, key.value(), format->scan_pos);
    if(index >= format->lines.size()) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }

    const auto values = split_values(format->lines[index]);
    const std::uint32_t count = static_cast<std::uint32_t>(values.size());
    auto written = invocation.memory().write_u32(GuestPtr{count_ptr.value()}, count);
    if(!written) return Result<void>::failure(written.error());
    invocation.set_result_u32(count != 0 ? 1 : 0);
    return Result<void>::success();
}

Result<void> StorageService::flipper_format_update_string(ApiInvocation& invocation) {
    return flipper_format_update_string_common(invocation, false);
}

Result<void> StorageService::flipper_format_update_string_cstr(ApiInvocation& invocation) {
    return flipper_format_update_string_common(invocation, true);
}

Result<void> StorageService::flipper_format_update_string_common(ApiInvocation& invocation, bool cstr) {
    // Signatures verified in firmware/targets/f7/api_symbols.csv:1217-1218.
    // Semantics verified against firmware/lib/flipper_format/flipper_format.c:440-468
    // and flipper_format_stream.c:487-530: update rewinds, finds the first
    // matching key, replaces that complete key line in place (preserving all
    // unrelated bytes around it), leaves the RW position after the inserted
    // data, and fails rather than appending when the key does not exist.
    // Narval's keyfile model is line-based, so replacing the indexed line is
    // the exact equivalent of firmware's delete-and-insert byte splice.
    auto handle = arg(invocation, 0);
    auto key_ptr = arg(invocation, 1);
    auto value_ptr = arg(invocation, 2);
    if(!handle || !key_ptr || !value_ptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "update string args"));
    }
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(!format) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid format"));
    auto key = read_guest_cstring(invocation.memory(), GuestPtr{key_ptr.value()});
    if(!key) return Result<void>::failure(key.error());

    std::string value;
    if(cstr) {
        if(value_ptr.value() != 0) {
            auto text = read_guest_cstring(invocation.memory(), GuestPtr{value_ptr.value()});
            if(!text) return Result<void>::failure(text.error());
            value = std::move(text.value());
        }
    } else {
        if(!string_reader_) {
            invocation.set_result_u32(0);
            return Result<void>::success();
        }
        value = string_reader_(value_ptr.value(), invocation.memory());
    }

    if(format->string_handle == 0 && !format->writable) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const std::size_t index = find_key(format->lines, key.value());
    if(index >= format->lines.size()) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    format->lines[index] = key.value() + ": " + value;
    format->scan_pos = index + 1;
    format->dirty = true;
    invocation.set_result_u32(1);
    return Result<void>::success();
}


Result<void> StorageService::simply_remove(ApiInvocation& invocation) {
    auto path_ptr = arg(invocation, 1);
    if(!path_ptr) return Result<void>::failure(path_ptr.error());
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) return Result<void>::failure(path.error());
    auto resolved = vfs_->resolve(path.value());
    std::error_code error;
    bool removed = false;
    if(resolved) removed = std::filesystem::remove_all(resolved.value(), error) > 0;
    invocation.set_result_u32(removed ? 1 : 0);
    return Result<void>::success();
}


Result<void> StorageService::file_sync(ApiInvocation& invocation) {
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::file_info_is_dir(ApiInvocation& invocation) {
    // FileInfo: flags byte at offset 0; bit 0x01 marks a directory.
    auto ptr = arg(invocation, 0);
    if(!ptr) return Result<void>::failure(ptr.error());
    auto raw = invocation.memory().read(GuestPtr{ptr.value()}, 1);
    if(!raw) return Result<void>::failure(raw.error());
    const bool is_dir = (static_cast<std::uint8_t>(raw.value()[0]) & 0x01) != 0;
    invocation.set_result_u32(is_dir ? 1 : 0);
    return Result<void>::success();
}

Result<void> StorageService::flipper_format_read_hex(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}


// ---- toolbox Stream API -------------------------------------------------

Result<std::shared_ptr<StorageService::StreamObject>> StorageService::stream_from(ApiInvocation& invocation, std::size_t index) {
    auto handle = arg(invocation, index);
    if(!handle) return Result<std::shared_ptr<StreamObject>>::failure(handle.error());
    auto object = handles_->get<StreamObject>(handle.value());
    if(object == nullptr) {
        return Result<std::shared_ptr<StreamObject>>::failure(Error::make(
            ErrorCode::InvalidArgument, "invalid stream handle"));
    }
    return Result<std::shared_ptr<StreamObject>>::success(object);
}

void StorageService::stream_flush(const std::shared_ptr<StreamObject>& stream) {
    if(!stream->dirty || !stream->writable || stream->backing_file.empty()) return;
    std::error_code error;
    std::filesystem::create_directories(stream->backing_file.parent_path(), error);
    std::ofstream out(stream->backing_file, std::ios::binary | std::ios::trunc);
    if(out) {
        out.write(reinterpret_cast<const char*>(stream->buffer.data()),
            static_cast<std::streamsize>(stream->buffer.size()));
    }
    stream->dirty = false;
}

Result<void> StorageService::stream_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto object = handles_->get<StreamObject>(handle.value());
    if(object) stream_flush(object);
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> StorageService::stream_clean(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    stream.value()->buffer.clear();
    stream.value()->position = 0;
    stream.value()->dirty = stream.value()->writable;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::stream_eof(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    invocation.set_result_u32(stream.value()->position >= stream.value()->buffer.size() ? 1 : 0);
    return Result<void>::success();
}

bool StorageService::stream_seek_object(StreamObject& stream, std::int32_t offset, std::uint32_t offset_type) {
    // Verified against firmware/lib/toolbox/stream/stream.h:14-18:
    // StreamOffsetFromCurrent=0, StreamOffsetFromStart=1,
    // StreamOffsetFromEnd=2. Both file_stream.c:87-119 and
    // string_stream.c:62-98 clamp failed negative seeks to 0 and failed
    // past-end seeks to size, returning false in either case.
    std::int64_t base = 0;
    if(offset_type == 0) base = static_cast<std::int64_t>(stream.position);
    else if(offset_type == 1) base = 0;
    else if(offset_type == 2) base = static_cast<std::int64_t>(stream.buffer.size());
    else {
        return false;
    }

    const std::int64_t target = base + static_cast<std::int64_t>(offset);
    if(target < 0) {
        stream.position = 0;
        return false;
    }
    if(target > static_cast<std::int64_t>(stream.buffer.size())) {
        stream.position = stream.buffer.size();
        return false;
    }
    stream.position = static_cast<std::size_t>(target);
    return true;
}

Result<void> StorageService::stream_seek(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    auto offset = arg(invocation, 1);
    auto type = arg(invocation, 2);
    if(!offset || !type) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "seek args"));
    const bool result = stream_seek_object(
        *stream.value(), static_cast<std::int32_t>(offset.value()), type.value());
    invocation.set_result_u32(result ? 1 : 0);
    return Result<void>::success();
}

Result<void> StorageService::stream_seek_to_char(ApiInvocation& invocation) {
    // Signature verified in firmware/targets/f7/api_symbols.csv:3453
    // (bool stream_seek_to_char(Stream*, char, StreamDirection)). Semantics
    // verified against firmware/lib/toolbox/stream/stream.h:20-22 and
    // stream.c:29-105. StreamDirectionForward=0 starts searching at the
    // SECOND character (it seeks +1 before reading); StreamDirectionBackward=1
    // searches only characters strictly before the input position. Failure
    // restores the original position.
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    auto c_arg = arg(invocation, 1);
    auto direction = arg(invocation, 2);
    if(!c_arg || !direction) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "seek to char args"));
    }

    auto* object = stream.value().get();
    const std::size_t old_position = object->position;
    const char needle = static_cast<char>(c_arg.value() & 0xff);
    bool found = false;

    if(direction.value() == 0) {
        if(stream_seek_object(*object, 1, 0)) {
            for(std::size_t i = object->position; i < object->buffer.size(); ++i) {
                if(static_cast<char>(object->buffer[i]) == needle) {
                    object->position = i;
                    found = true;
                    break;
                }
            }
        }
    } else if(direction.value() == 1) {
        if(object->position != 0 && object->position <= object->buffer.size()) {
            for(std::size_t i = object->position; i-- > 0;) {
                if(static_cast<char>(object->buffer[i]) == needle) {
                    object->position = i;
                    found = true;
                    break;
                }
            }
        }
    }

    if(!found) {
        object->position = old_position;
    }
    invocation.set_result_u32(found ? 1 : 0);
    return Result<void>::success();
}

Result<void> StorageService::stream_tell(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    invocation.set_result_u32(static_cast<std::uint32_t>(stream.value()->position));
    return Result<void>::success();
}

Result<void> StorageService::stream_size(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    invocation.set_result_u32(static_cast<std::uint32_t>(stream.value()->buffer.size()));
    return Result<void>::success();
}

Result<void> StorageService::stream_write(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    auto data_ptr = arg(invocation, 1);
    auto size = arg(invocation, 2);
    if(!data_ptr || !size) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "write args"));
    auto bytes = invocation.memory().read(GuestPtr{data_ptr.value()}, size.value());
    if(!bytes) return Result<void>::failure(bytes.error());
    auto* object = stream.value().get();
    const std::size_t end = object->position + bytes.value().size();
    if(end > object->buffer.size()) object->buffer.resize(end);
    std::copy(bytes.value().begin(), bytes.value().end(), object->buffer.begin() + static_cast<std::ptrdiff_t>(object->position));
    object->position = end;
    object->dirty = object->writable;
    invocation.set_result_u32(static_cast<std::uint32_t>(bytes.value().size()));
    return Result<void>::success();
}

Result<void> StorageService::stream_read(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    auto data_ptr = arg(invocation, 1);
    auto count = arg(invocation, 2);
    if(!data_ptr || !count) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "read args"));
    auto* object = stream.value().get();
    const std::size_t available = object->position < object->buffer.size()
        ? object->buffer.size() - object->position : 0;
    const std::size_t to_read = std::min<std::size_t>(count.value(), available);
    if(to_read > 0) {
        auto written = invocation.memory().write(
            GuestPtr{data_ptr.value()},
            std::span<const std::byte>(object->buffer.data() + object->position, to_read));
        if(!written) return Result<void>::failure(written.error());
    }
    object->position += to_read;
    invocation.set_result_u32(static_cast<std::uint32_t>(to_read));
    return Result<void>::success();
}

Result<void> StorageService::stream_read_line(ApiInvocation& invocation) {
    // Firmware reads through skipping \r and stops after consuming the \n
    // itself — the newline is included in the result string.
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    auto string_handle = arg(invocation, 1);
    if(!string_handle) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "read line args"));
    auto* object = stream.value().get();
    std::string line;
    bool hit_newline = false;
    while(object->position < object->buffer.size()) {
        const char c = static_cast<char>(object->buffer[object->position]);
        object->position += 1;
        if(c == '\r') continue;
        line.push_back(c);
        if(c == '\n') {
            hit_newline = true;
            break;
        }
    }
    if(line.empty() && !hit_newline) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    bool written = false;
    if(string_writer_) {
        written = string_writer_(string_handle.value(), line, invocation.memory());
    }
    invocation.set_result_u32(written ? 1 : 0);
    return Result<void>::success();
}

Result<void> StorageService::stream_rewind(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    stream.value()->position = 0;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::stream_write_char(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    auto c = arg(invocation, 1);
    if(!c) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "write char args"));
    auto* object = stream.value().get();
    const std::size_t end = object->position + 1;
    if(end > object->buffer.size()) object->buffer.resize(end);
    object->buffer[object->position] = static_cast<std::byte>(c.value() & 0xff);
    object->position = end;
    object->dirty = object->writable;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::stream_write_cstring(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    auto str_ptr = arg(invocation, 1);
    if(!str_ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "write cstring args"));
    auto text = read_guest_cstring(invocation.memory(), GuestPtr{str_ptr.value()});
    if(!text) return Result<void>::failure(text.error());
    auto* object = stream.value().get();
    const std::size_t end = object->position + text.value().size();
    if(end > object->buffer.size()) object->buffer.resize(end);
    for(std::size_t i = 0; i < text.value().size(); ++i) {
        object->buffer[object->position + i] = static_cast<std::byte>(text.value()[i]);
    }
    object->position = end;
    object->dirty = object->writable;
    invocation.set_result_u32(static_cast<std::uint32_t>(text.value().size()));
    return Result<void>::success();
}

Result<void> StorageService::stream_copy(ApiInvocation& invocation) {
    auto from = stream_from(invocation, 0);
    auto to = stream_from(invocation, 1);
    if(!from) return Result<void>::failure(from.error());
    if(!to) return Result<void>::failure(to.error());
    auto size = arg(invocation, 2);
    if(!size) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "copy args"));
    auto* source = from.value().get();
    auto* target = to.value().get();
    const std::size_t available = source->position < source->buffer.size()
        ? source->buffer.size() - source->position : 0;
    const std::size_t count = std::min<std::size_t>(size.value(), available);
    const std::size_t end = target->position + count;
    if(end > target->buffer.size()) target->buffer.resize(end);
    std::copy(source->buffer.begin() + static_cast<std::ptrdiff_t>(source->position),
        source->buffer.begin() + static_cast<std::ptrdiff_t>(source->position + count),
        target->buffer.begin() + static_cast<std::ptrdiff_t>(target->position));
    source->position += count;
    target->position = end;
    target->dirty = target->writable;
    invocation.set_result_u32(static_cast<std::uint32_t>(count));
    return Result<void>::success();
}

Result<void> StorageService::file_stream_alloc(ApiInvocation& invocation) {
    auto object = std::make_shared<StreamObject>();
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> StorageService::string_stream_alloc(ApiInvocation& invocation) {
    auto object = std::make_shared<StreamObject>();
    object->writable = true;
    object->open = true;
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> StorageService::file_stream_open(ApiInvocation& invocation) {
    auto stream = stream_from(invocation, 0);
    if(!stream) return Result<void>::failure(stream.error());
    auto path_ptr = arg(invocation, 1);
    auto access = arg(invocation, 2);
    auto open_mode = arg(invocation, 3);
    if(!path_ptr || !access || !open_mode) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "file stream open args"));
    }
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) return Result<void>::failure(path.error());
    auto resolved = vfs_->resolve(path.value());
    auto* object = stream.value().get();
    if(!resolved) {
        object->error = fse_invalid_parameter;
        invocation.set_result_u32(0);
        return Result<void>::success();
    }

    const bool want_write = (access.value() & fsam_write) != 0;
    const bool exists = std::filesystem::exists(resolved.value());
    // FSOM: 0 open existing, 2 open always, 4 append, 8 create new, 16 create always.
    bool load_content = exists;
    if(open_mode.value() == 16) load_content = false;               // create always truncates
    if(open_mode.value() == 8 && exists) {                          // create new must not exist
        object->error = fse_exist;
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    if(open_mode.value() == 0 && !exists) {                         // open existing must exist
        object->error = fse_not_exist;
        invocation.set_result_u32(0);
        return Result<void>::success();
    }

    object->buffer.clear();
    if(load_content) {
        std::ifstream in(resolved.value(), std::ios::binary);
        if(in) {
            in.seekg(0, std::ios::end);
            const auto length = in.tellg();
            in.seekg(0, std::ios::beg);
            object->buffer.resize(static_cast<std::size_t>(length));
            in.read(reinterpret_cast<char*>(object->buffer.data()), length);
        }
    }
    object->backing_file = resolved.value();
    object->writable = want_write;
    object->open = true;
    object->dirty = false;
    object->position = (open_mode.value() == 4) ? object->buffer.size() : 0;
    object->error = 0;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::file_stream_close(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    stream_flush(stream.value());
    stream.value()->open = false;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::file_stream_get_error(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    invocation.set_result_u32(stream.value()->error);
    return Result<void>::success();
}




// ---- saved_struct --------------------------------------------------------
// Firmware framing: u8 magic, u8 version, u8 flags, u8 padding, u32 unix
// timestamp, then the raw struct bytes. The format is self-consistent — apps
// only ever read back what they wrote themselves.

Result<void> StorageService::saved_struct_load(ApiInvocation& invocation) {
    auto path_ptr = arg(invocation, 0);
    auto data_ptr = arg(invocation, 1);
    auto size = arg(invocation, 2);
    auto magic = arg(invocation, 3);
    auto version = arg(invocation, 4);
    if(!path_ptr || !data_ptr || !size || !magic || !version) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "saved struct load args"));
    }
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) return Result<void>::failure(path.error());
    auto resolved = vfs_->resolve(path.value());
    bool ok = false;
    // is_regular_file, not exists: a resolved app-data directory satisfies
    // exists() and ifstream read on it throws basic_filebuf::underflow.
    if(resolved && std::filesystem::is_regular_file(resolved.value())) {
        std::ifstream in(resolved.value(), std::ios::binary);
        std::vector<char> content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const std::size_t header_size = 8;
        if(content.size() == header_size + size.value() &&
           static_cast<std::uint8_t>(content[0]) == (magic.value() & 0xff) &&
           static_cast<std::uint8_t>(content[1]) == (version.value() & 0xff)) {
            std::vector<std::byte> payload(size.value());
            for(std::size_t i = 0; i < size.value(); ++i) {
                payload[i] = static_cast<std::byte>(content[header_size + i]);
            }
            ok = invocation.memory().write(GuestPtr{data_ptr.value()}, std::span<const std::byte>(payload)).has_value();
        }
    }
    invocation.set_result_u32(ok ? 1 : 0);
    return Result<void>::success();
}

Result<void> StorageService::saved_struct_save(ApiInvocation& invocation) {
    auto path_ptr = arg(invocation, 0);
    auto data_ptr = arg(invocation, 1);
    auto size = arg(invocation, 2);
    auto magic = arg(invocation, 3);
    auto version = arg(invocation, 4);
    if(!path_ptr || !data_ptr || !size || !magic || !version) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "saved struct save args"));
    }
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) return Result<void>::failure(path.error());
    auto resolved = vfs_->resolve(path.value());
    if(!resolved) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto payload = invocation.memory().read(GuestPtr{data_ptr.value()}, size.value());
    if(!payload) return Result<void>::failure(payload.error());
    std::error_code error;
    std::filesystem::create_directories(resolved.value().parent_path(), error);
    std::ofstream out(resolved.value(), std::ios::binary | std::ios::trunc);
    if(out) {
        const char header[8] = {
            static_cast<char>(magic.value() & 0xff),
            static_cast<char>(version.value() & 0xff),
            0, 0, 0, 0, 0, 0,
        };
        out.write(header, sizeof(header));
        out.write(reinterpret_cast<const char*>(payload.value().data()),
            static_cast<std::streamsize>(payload.value().size()));
    }
    invocation.set_result_u32(out ? 1 : 0);
    return Result<void>::success();
}



Result<void> StorageService::flipper_format_write_comment_cstr(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto comment_ptr = arg(invocation, 1);
    if(!handle || !comment_ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "write comment args"));
    auto format = handles_->get<FlipperFormatObject>(handle.value());
    if(!format) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid format"));
    std::string comment;
    if(comment_ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{comment_ptr.value()});
        if(text) comment = std::move(text.value());
    }
    format->lines.push_back("# " + comment);
    format->dirty = true;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

// ---- dir_walk --------------------------------------------------------------

Result<void> StorageService::dir_walk_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<DirWalkObject>()));
    return Result<void>::success();
}

Result<void> StorageService::dir_walk_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> StorageService::dir_walk_close(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto walk = handles_->get<DirWalkObject>(handle.value());
    if(walk) {
        walk->entries.clear();
        walk->position = 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> StorageService::dir_walk_open(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto path_ptr = arg(invocation, 1);
    if(!handle || !path_ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "dir_walk_open args"));
    auto walk = handles_->get<DirWalkObject>(handle.value());
    if(!walk) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid dir walk"));
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) return Result<void>::failure(path.error());

    walk->entries.clear();
    walk->position = 0;
    walk->error = fse_ok;
    auto resolved = vfs_->resolve(path.value());
    const bool exists = resolved && std::filesystem::is_directory(resolved.value());
    if(exists) {
        std::error_code ec;
        // Snapshot the enumeration at open: firmware walks live, but apps
        // enumerate their own mostly-static data trees, so a consistent
        // snapshot is the more faithful behavior for them.
        std::function<void(const std::filesystem::path&, const std::string&)> collect =
            [&](const std::filesystem::path& host_dir, const std::string& guest_dir) {
                for(const auto& entry : std::filesystem::directory_iterator(host_dir, ec)) {
                    if(ec) break;
                    const std::string guest_path = guest_dir + "/" + entry.path().filename().string();
                    const bool is_dir = entry.is_directory(ec);
                    walk->entries.emplace_back(guest_path, is_dir);
                    if(is_dir && walk->recursive) collect(entry.path(), guest_path);
                }
            };
        collect(resolved.value(), path.value().empty() || path.value().back() == '/'
            ? std::string(path.value()).substr(0, path.value().size() - (path.value().empty() ? 0 : 1))
            : path.value());
        if(ec) walk->error = fse_internal;
    } else {
        walk->error = fse_not_exist;
    }
    invocation.set_result_u32(exists ? 1u : 0u);
    return Result<void>::success();
}

Result<void> StorageService::dir_walk_read(ApiInvocation& invocation) {
    // dir_walk_read(DirWalk*, FuriString* path_out, FileInfo* info_out)
    //   -> 0 ok / 1 error / 2 last
    auto handle = arg(invocation, 0);
    auto string_handle = arg(invocation, 1);
    auto info_ptr = arg(invocation, 2);
    if(!handle || !string_handle || !info_ptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "dir_walk_read args"));
    }
    auto walk = handles_->get<DirWalkObject>(handle.value());
    if(!walk) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid dir walk"));
    if(walk->error != fse_ok && walk->entries.empty()) {
        invocation.set_result_u32(1);
        return Result<void>::success();
    }
    if(walk->position >= walk->entries.size()) {
        invocation.set_result_u32(2);
        return Result<void>::success();
    }
    const auto& [guest_path, is_dir] = walk->entries[walk->position++];
    if(string_writer_) {
        string_writer_(string_handle.value(), guest_path, invocation.memory());
    }
    if(info_ptr.value() != 0) {
        // FileInfo: flags u8 @0 (bit0 directory), padding, size u64 @8.
        std::vector<std::byte> raw(16, std::byte{0});
        raw[0] = std::byte{static_cast<std::uint8_t>(is_dir ? 1 : 0)};
        std::uint64_t size = 0;
        if(!is_dir) {
            auto resolved = vfs_->resolve(guest_path);
            if(resolved) {
                std::error_code ec;
                size = std::filesystem::file_size(resolved.value(), ec);
                if(ec) size = 0;
            }
        }
        for(int i = 0; i < 8; ++i) {
            raw[8 + i] = std::byte{static_cast<std::uint8_t>((size >> (i * 8)) & 0xff)};
        }
        invocation.memory().write(GuestPtr{info_ptr.value()}, raw);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> StorageService::dir_walk_set_recursive(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto recursive = arg(invocation, 1);
    if(!handle) return Result<void>::failure(handle.error());
    auto walk = handles_->get<DirWalkObject>(handle.value());
    if(walk && recursive) walk->recursive = recursive.value() != 0;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> StorageService::dir_walk_set_filter_cb(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto cb = arg(invocation, 1);
    auto ctx = arg(invocation, 2);
    if(!handle) return Result<void>::failure(handle.error());
    auto walk = handles_->get<DirWalkObject>(handle.value());
    if(walk) {
        walk->filter_cb = cb ? cb.value() : 0;
        walk->filter_ctx = ctx ? ctx.value() : 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> StorageService::dir_walk_get_error(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto walk = handles_->get<DirWalkObject>(handle.value());
    invocation.set_result_u32(walk ? walk->error : fse_invalid_parameter);
    return Result<void>::success();
}

Result<void> StorageService::stream_write_format(ApiInvocation& invocation) {
    // stream_write_format(Stream*, format, ...) — printf-family variadic:
    // format lives at arg1, variadic payload starts at arg2.
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    auto format_ptr = invocation.arg32(1);
    if(!format_ptr) return Result<void>::failure(format_ptr.error());
    auto formatted = format_guest_printf(invocation, GuestPtr{format_ptr.value()}, 2);
    if(!formatted) return Result<void>::failure(formatted.error());
    auto* object = stream.value().get();
    const std::string& text = formatted.value();
    const std::size_t end = object->position + text.size();
    if(end > object->buffer.size()) object->buffer.resize(end);
    for(std::size_t i = 0; i < text.size(); ++i) {
        object->buffer[object->position + i] = static_cast<std::byte>(text[i]);
    }
    object->position = end;
    object->dirty = object->writable;
    invocation.set_result_u32(static_cast<std::uint32_t>(text.size()));
    return Result<void>::success();
}

// ---- keys_dict ---------------------------------------------------------------

namespace {
std::vector<std::uint8_t> keys_dict_parse_hex(const std::string& line) {
    std::vector<std::uint8_t> out;
    for(std::size_t i = 0; i + 1 < line.size(); i += 2) {
        auto nibble = [](char c) -> int {
            if(c >= '0' && c <= '9') return c - '0';
            if(c >= 'a' && c <= 'f') return c - 'a' + 10;
            if(c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        const int hi = nibble(line[i]);
        const int lo = nibble(line[i + 1]);
        if(hi < 0 || lo < 0) return {};
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return out;
}
} // namespace

Result<void> StorageService::keys_dict_alloc(ApiInvocation& invocation) {
    // keys_dict_alloc(path, mode, key_size) — mode 0 open-existing, 1 open-always.
    auto path_ptr = arg(invocation, 0);
    auto mode = arg(invocation, 1);
    auto key_size = arg(invocation, 2);
    if(!path_ptr || !mode || !key_size) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "keys_dict_alloc args"));
    }
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) return Result<void>::failure(path.error());
    auto object = std::make_shared<KeysDictObject>();
    object->path = path.value();
    object->key_size = key_size.value();
    auto resolved = vfs_->resolve(path.value());
    const bool exists = resolved && std::filesystem::exists(resolved.value());
    if(exists) {
        std::ifstream in(resolved.value());
        std::string line;
        while(std::getline(in, line)) {
            while(!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if(line.empty() || line.front() == '#') continue;
            auto key = keys_dict_parse_hex(line);
            if(key.size() == object->key_size) object->keys.push_back(std::move(key));
        }
    } else if(mode.value() == 0) {
        // Open-existing on a missing file: firmware fails the alloc.
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> StorageService::keys_dict_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto object = handles_->get<KeysDictObject>(handle.value());
    if(object && object->dirty) {
        if(auto resolved = vfs_->resolve(object->path)) {
            if(auto parent = resolved.value().parent_path(); !parent.empty()) {
                std::error_code ec;
                std::filesystem::create_directories(parent, ec);
            }
            std::ofstream out(resolved.value(), std::ios::trunc);
            static const char* digits = "0123456789ABCDEF";
            for(const auto& key : object->keys) {
                for(std::uint8_t byte : key) {
                    out << digits[byte >> 4] << digits[byte & 0xf];
                }
                out << '\n';
            }
        }
    }
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> StorageService::keys_dict_check_presence(ApiInvocation& invocation) {
    auto path_ptr = arg(invocation, 0);
    if(!path_ptr) return Result<void>::failure(path_ptr.error());
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) return Result<void>::failure(path.error());
    auto resolved = vfs_->resolve(path.value());
    invocation.set_result_u32(resolved && std::filesystem::exists(resolved.value()) ? 1u : 0u);
    return Result<void>::success();
}

Result<void> StorageService::keys_dict_add_key(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto key_ptr = arg(invocation, 1);
    auto key_size = arg(invocation, 2);
    if(!handle || !key_ptr || !key_size) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "keys_dict_add_key args"));
    }
    auto object = handles_->get<KeysDictObject>(handle.value());
    if(!object) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid keys dict"));
    auto bytes = invocation.memory().read(GuestPtr{key_ptr.value()}, key_size.value());
    if(!bytes) return Result<void>::failure(bytes.error());
    std::vector<std::uint8_t> key;
    key.reserve(bytes.value().size());
    for(std::byte b : bytes.value()) key.push_back(static_cast<std::uint8_t>(b));
    bool added = false;
    if(key.size() == object->key_size &&
       std::find(object->keys.begin(), object->keys.end(), key) == object->keys.end()) {
        object->keys.push_back(std::move(key));
        object->dirty = true;
        added = true;
    }
    invocation.set_result_u32(added ? 1u : 0u);
    return Result<void>::success();
}

Result<void> StorageService::keys_dict_delete_key(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto key_ptr = arg(invocation, 1);
    auto key_size = arg(invocation, 2);
    if(!handle || !key_ptr || !key_size) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "keys_dict_delete_key args"));
    }
    auto object = handles_->get<KeysDictObject>(handle.value());
    if(!object) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid keys dict"));
    auto bytes = invocation.memory().read(GuestPtr{key_ptr.value()}, key_size.value());
    if(!bytes) return Result<void>::failure(bytes.error());
    std::vector<std::uint8_t> key;
    key.reserve(bytes.value().size());
    for(std::byte b : bytes.value()) key.push_back(static_cast<std::uint8_t>(b));
    auto it = std::find(object->keys.begin(), object->keys.end(), key);
    const bool removed = it != object->keys.end();
    if(removed) {
        object->keys.erase(it);
        object->dirty = true;
    }
    invocation.set_result_u32(removed ? 1u : 0u);
    return Result<void>::success();
}

Result<void> StorageService::keys_dict_is_key_present(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto key_ptr = arg(invocation, 1);
    auto key_size = arg(invocation, 2);
    if(!handle || !key_ptr || !key_size) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "keys_dict_present args"));
    }
    auto object = handles_->get<KeysDictObject>(handle.value());
    if(!object) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid keys dict"));
    auto bytes = invocation.memory().read(GuestPtr{key_ptr.value()}, key_size.value());
    if(!bytes) return Result<void>::failure(bytes.error());
    std::vector<std::uint8_t> key;
    key.reserve(bytes.value().size());
    for(std::byte b : bytes.value()) key.push_back(static_cast<std::uint8_t>(b));
    invocation.set_result_u32(
        std::find(object->keys.begin(), object->keys.end(), key) != object->keys.end() ? 1u : 0u);
    return Result<void>::success();
}

Result<void> StorageService::keys_dict_get_next_key(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto key_ptr = arg(invocation, 1);
    auto key_size = arg(invocation, 2);
    if(!handle || !key_ptr || !key_size) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "keys_dict_next args"));
    }
    auto object = handles_->get<KeysDictObject>(handle.value());
    if(!object) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid keys dict"));
    if(object->position >= object->keys.size() || key_size.value() != object->key_size) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const auto& key = object->keys[object->position++];
    std::vector<std::byte> raw;
    raw.reserve(key.size());
    for(std::uint8_t b : key) raw.push_back(static_cast<std::byte>(b));
    invocation.memory().write(GuestPtr{key_ptr.value()}, raw);
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::keys_dict_get_total_keys(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto object = handles_->get<KeysDictObject>(handle.value());
    invocation.set_result_u32(object ? static_cast<std::uint32_t>(object->keys.size()) : 0u);
    return Result<void>::success();
}

Result<void> StorageService::keys_dict_rewind(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto object = handles_->get<KeysDictObject>(handle.value());
    if(object) object->position = 0;
    invocation.set_result_u32(object ? 1u : 0u);
    return Result<void>::success();
}

} // namespace narval
