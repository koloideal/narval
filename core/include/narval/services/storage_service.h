#pragma once

#include <cstdint>
#include <fstream>
#include <narval/api/api_dispatcher.h>
#include <narval/memory/handle_table.h>
#include <narval/storage/virtual_filesystem.h>
#include <map>
#include <vector>

namespace narval {

// Flipper storage API on top of the jailed virtual filesystem. File and
// directory instances are opaque handle-table objects; file contents live
// in the host backing store under the namespace directories.
class StorageService {
public:
    StorageService(HandleTable& handles, VirtualFilesystem& vfs);

    Result<void> register_handlers(ApiDispatcher& dispatcher);
    VirtualFilesystem& vfs();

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
    Result<void> file_exists(ApiInvocation& invocation);
    Result<void> common_remove(ApiInvocation& invocation);
    Result<void> common_rename(ApiInvocation& invocation);
    Result<void> common_exists(ApiInvocation& invocation);
    Result<void> common_copy(ApiInvocation& invocation);
    Result<void> common_resolve_app_directory(ApiInvocation& invocation);
    Result<void> error_get_desc(ApiInvocation& invocation);

    HandleTable* handles_;
    VirtualFilesystem* vfs_;
    std::uint32_t next_file_handle_ = 1;
    std::map<std::uint32_t, std::shared_ptr<DirObject>> dir_entries_;
};

} // namespace narval
