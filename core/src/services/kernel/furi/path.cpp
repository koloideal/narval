#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <narval/services/kernel/furi_service.h>

#include <narval/memory/guest_string.h>
#include <narval/services/kernel/guest_printf.h>
#include <utility>
#include <vector>

/** Path module: furi string path composition and decomposition — the path.c seam. */
#include "furi_internal.h"

namespace narval {
Result<void> FuriService::path_extract_filename(ApiInvocation& invocation) {
    auto path_handle = arg(invocation, 0);
    if(!path_handle) return Result<void>::failure(path_handle.error());
    auto path = read_string_object(path_handle.value(), invocation.memory());
    if(!path) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const auto slash = path.value().rfind('/');
    const std::string filename = slash == std::string::npos ? path.value() : path.value().substr(slash + 1);
    auto out_handle = arg(invocation, 1);
    if(out_handle && out_handle.value() != 0) {
        return write_string_object(out_handle.value(), filename, invocation.memory());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::path_extract_dirname(ApiInvocation& invocation) {
    auto path_ptr = arg(invocation, 0);
    auto out_handle = arg(invocation, 1);
    if(!path_ptr || !out_handle) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "dirname args"));
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const auto slash = path.value().rfind('/');
    const std::string dirname = slash == std::string::npos ? "" : path.value().substr(0, slash);
    return write_string_object(out_handle.value(), dirname, invocation.memory());
}

Result<void> FuriService::path_extract_basename(ApiInvocation& invocation) {
    return path_extract_filename(invocation);
}

Result<void> FuriService::path_extract_extension(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::path_append(ApiInvocation& invocation) {
    // void path_append(FuriString* path, const char* suffix)
    auto string_handle = arg(invocation, 0);
    auto suffix_ptr = arg(invocation, 1);
    if(!string_handle || !suffix_ptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "path append args"));
    }
    auto path = read_string_object(string_handle.value(), invocation.memory());
    if(!path) return Result<void>::failure(path.error());
    std::string suffix;
    if(suffix_ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{suffix_ptr.value()});
        if(read) suffix = std::move(read.value());
    }
    std::string result = path.value();
    if(!result.empty() && result.back() != '/' &&
       (suffix.empty() || suffix.front() != '/')) {
        result += '/';
    }
    result += suffix;
    auto written = write_string_object(string_handle.value(), result, invocation.memory());
    if(!written) return written;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::path_concat(ApiInvocation& invocation) {
    // void path_concat(const char* path, const char* suffix, FuriString* out)
    auto path_ptr = arg(invocation, 0);
    auto suffix_ptr = arg(invocation, 1);
    auto out_handle = arg(invocation, 2);
    if(!path_ptr || !suffix_ptr || !out_handle) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "path concat args"));
    }
    std::string path;
    if(path_ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
        if(read) path = std::move(read.value());
    }
    std::string suffix;
    if(suffix_ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{suffix_ptr.value()});
        if(read) suffix = std::move(read.value());
    }
    if(!path.empty() && path.back() != '/' &&
       (suffix.empty() || suffix.front() != '/')) {
        path += '/';
    }
    path += suffix;
    auto written = write_string_object(out_handle.value(), path, invocation.memory());
    if(!written) return written;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
