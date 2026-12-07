#pragma once

#include <cstddef>
#include <cstdint>
#include <narval/domain/error.h>
#include <span>
#include <string>

namespace narval::detail {

inline bool has_range(std::span<const std::byte> data, std::size_t offset, std::size_t size) {
    return offset <= data.size() && size <= data.size() - offset;
}

inline Result<std::uint16_t> read_le16(std::span<const std::byte> data, std::size_t offset) {
    if(!has_range(data, offset, 2)) {
        return Result<std::uint16_t>::failure(
            Error::make(ErrorCode::OutOfBounds, "u16 read outside input"));
    }
    const auto lo = static_cast<std::uint16_t>(data[offset]);
    const auto hi = static_cast<std::uint16_t>(data[offset + 1]);
    return Result<std::uint16_t>::success(static_cast<std::uint16_t>(lo | (hi << 8u)));
}

inline Result<std::uint32_t> read_le32(std::span<const std::byte> data, std::size_t offset) {
    if(!has_range(data, offset, 4)) {
        return Result<std::uint32_t>::failure(
            Error::make(ErrorCode::OutOfBounds, "u32 read outside input"));
    }
    std::uint32_t value = 0;
    for(std::size_t i = 0; i < 4; ++i) {
        value |= static_cast<std::uint32_t>(data[offset + i]) << (i * 8u);
    }
    return Result<std::uint32_t>::success(value);
}

inline Result<std::string> read_cstring(
    std::span<const std::byte> data,
    std::size_t offset,
    std::size_t max_length = 4096) {
    if(offset >= data.size()) {
        return Result<std::string>::failure(
            Error::make(ErrorCode::OutOfBounds, "cstring offset outside input"));
    }

    std::string result;
    for(std::size_t i = offset; i < data.size() && result.size() < max_length; ++i) {
        const char c = static_cast<char>(data[i]);
        if(c == '\0') {
            return Result<std::string>::success(result);
        }
        result.push_back(c);
    }

    return Result<std::string>::failure(
        Error::make(ErrorCode::InvalidFormat, "unterminated or overlong cstring"));
}

} // namespace narval::detail
