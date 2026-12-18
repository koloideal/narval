#pragma once

// Storage-module internals shared across the per-domain translation units.
// Original file order preserved; anonymous-namespace linkage per module.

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
} // namespace narval
