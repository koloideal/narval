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

Result<void> StorageService::flipper_format_read_hex(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}


// ---- toolbox Stream API -------------------------------------------------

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
