#include <narval/storage/virtual_filesystem.h>

namespace narval {
namespace {

Error vfs_error(ErrorCode code, std::string message) {
    return Error::make(code, "virtual filesystem: " + std::move(message));
}

} // namespace

VirtualFilesystem::VirtualFilesystem(std::filesystem::path host_root)
    : host_root_(std::move(host_root)) {
    std::error_code error;
    for(const char* ns : {"ext", "int", "any", "data", "assets"}) {
        std::filesystem::create_directories(host_root_ / ns, error);
    }
}

const std::filesystem::path& VirtualFilesystem::host_root() const {
    return host_root_;
}

Result<std::filesystem::path> VirtualFilesystem::resolve(const std::string& guest_path) const {
    if(guest_path.empty() || guest_path.front() != '/') {
        return Result<std::filesystem::path>::failure(vfs_error(
            ErrorCode::InvalidArgument, "guest path must be absolute: " + guest_path));
    }

    std::string ns;
    std::string remainder;
    for(const char* prefix : {"/ext", "/int", "/any", "/data", "/assets"}) {
        const std::string p{prefix};
        if(guest_path == p || guest_path.starts_with(p + "/")) {
            ns = p.substr(1);
            remainder = guest_path.size() == p.size() ? "" : guest_path.substr(p.size() + 1);
            break;
        }
    }
    if(ns.empty()) {
        return Result<std::filesystem::path>::failure(vfs_error(
            ErrorCode::InvalidArgument, "path is outside the storage namespaces: " + guest_path));
    }

    // Normalize manually: reject any component escaping the namespace.
    std::filesystem::path normalized;
    for(const auto& component : std::filesystem::path{remainder}) {
        const std::string part = component.string();
        if(part.empty() || part == ".") continue;
        if(part == "..") {
            if(normalized.empty()) {
                return Result<std::filesystem::path>::failure(vfs_error(
                    ErrorCode::PermissionDenied, "path escapes its namespace: " + guest_path));
            }
            normalized = normalized.parent_path();
            continue;
        }
        normalized /= part;
    }

    const std::filesystem::path ns_root = host_root_ / ns;
    const std::filesystem::path resolved = (ns_root / normalized).lexically_normal();
    const std::string resolved_str = resolved.string();
    const std::string ns_root_str = ns_root.lexically_normal().string();
    if(resolved_str != ns_root_str &&
       !resolved_str.starts_with(ns_root_str + std::string(1, std::filesystem::path::preferred_separator))) {
        return Result<std::filesystem::path>::failure(vfs_error(
            ErrorCode::PermissionDenied, "path escapes its namespace: " + guest_path));
    }
    return Result<std::filesystem::path>::success(resolved);
}

} // namespace narval
