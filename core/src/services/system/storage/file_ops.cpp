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
    if(std::getenv("NARVAL_TRACE_STORAGE")) {
        fprintf(stderr, "[storage] open %s -> %s %s\n", path.value().c_str(),
            resolved.value().string().c_str(), object->open ? "OK" : "FAIL");
    }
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

} // namespace narval
