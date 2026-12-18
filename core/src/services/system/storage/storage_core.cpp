// Storage module — mechanical depth-aware split of the former
// monolithic storage_service.cpp; class unchanged, behavior identical.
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
#include "storage_internal.h"

namespace narval {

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

Result<void> StorageService::storage_return_ok(ApiInvocation& invocation) {
    // FS_Error FSE_OK — sd migration/status/info queries succeed trivially
    // against the host-backed virtual card.
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void StorageService::set_string_writer(StringWriter writer) {
    string_writer_ = std::move(writer);
}

} // namespace narval
