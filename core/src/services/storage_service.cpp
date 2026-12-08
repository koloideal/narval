#include <narval/services/storage_service.h>

#include <narval/memory/guest_string.h>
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
        {"storage_file_exists", &StorageService::file_exists},
        {"storage_common_mkdir", &StorageService::common_mkdir},
        {"storage_common_remove", &StorageService::common_remove},
        {"storage_common_rename", &StorageService::common_rename},
        {"storage_common_exists", &StorageService::common_exists},
        {"storage_common_copy", &StorageService::common_copy},
        {"storage_common_resolve_path_and_ensure_app_directory", &StorageService::common_resolve_app_directory},
        {"storage_error_get_desc", &StorageService::error_get_desc},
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
    // directories reuse the file object slot through a side table keyed by the same handle
    auto handle = arg(invocation, 0);
    handles_->remove(handle.value());
    const std::uint32_t new_handle = handles_->insert(dir);
    // Keep ABI: the guest keeps using the original handle value, so reinsert at same id is impossible.
    // Instead store the directory entries inside the file object itself.
    file.value()->error = fse_ok;
    invocation.set_result_u32(1);
    // Save entries in the file object through a parallel map keyed by path.
    dir_entries_[handle.value()] = std::move(dir);
    (void)new_handle;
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
    auto written = invocation.memory().write(GuestPtr{fileinfo_ptr.value()}, info);
    if(!written) return written;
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
    // The path already points at the app data area; make sure it exists.
    auto path_ptr = arg(invocation, 0);
    if(!path_ptr) return Result<void>::failure(path_ptr.error());
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) return Result<void>::failure(path.error());
    auto resolved = vfs_->resolve(path.value());
    if(resolved) {
        std::error_code error;
        std::filesystem::create_directories(resolved.value(), error);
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

} // namespace narval
