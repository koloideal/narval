#pragma once

#include <filesystem>
#include <narval/domain/error.h>
#include <string>

namespace narval {

// Host-backed virtual filesystem for the Flipper storage namespaces.
// Every guest-visible path (/ext/..., /int/..., /data/...) is resolved into
// a jail inside the host backing root; escaping the namespace through "..",
// absolute paths or symlink tricks is rejected.
class VirtualFilesystem {
public:
    explicit VirtualFilesystem(std::filesystem::path host_root);

    // Maps a guest path into the host backing store. The result is guaranteed
    // to stay inside the namespace directory for the path prefix.
    Result<std::filesystem::path> resolve(const std::string& guest_path) const;

    const std::filesystem::path& host_root() const;

    // Firmware storage aliases (storage_processing.c): /assets/<x> resolves to
    // /ext/apps_assets/<appid>/<x> and /data/<x> to /ext/apps_data/<appid>/<x>,
    // keyed by the running thread's appid. Narval runs one app per host, so a
    // single appid is enough.
    void set_appid(std::string appid);

private:
    std::filesystem::path host_root_;
    std::string appid_;
};

} // namespace narval
