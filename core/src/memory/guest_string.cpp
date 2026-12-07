#include <narval/memory/guest_string.h>

#include <algorithm>
#include <vector>

namespace narval {

Result<std::string> read_guest_cstring(
    const GuestMemory& memory,
    GuestPtr address,
    std::size_t max_length) {
    if(address.value == 0) {
        return Result<std::string>::failure(Error::make(ErrorCode::InvalidArgument, "guest string pointer is null"));
    }
    std::string output;
    for(std::size_t offset = 0; offset < max_length; ++offset) {
        auto byte = memory.read(address + static_cast<std::uint32_t>(offset), 1);
        if(!byte) return Result<std::string>::failure(byte.error());
        if(byte.value()[0] == std::byte{0}) {
            return Result<std::string>::success(std::move(output));
        }
        output.push_back(static_cast<char>(byte.value()[0]));
    }
    return Result<std::string>::failure(Error::make(ErrorCode::InvalidFormat, "guest string is not NUL-terminated within limit"));
}

Result<void> write_guest_cstring(
    GuestMemory& memory,
    GuestPtr address,
    const std::string& value,
    std::size_t capacity) {
    if(capacity == 0) return Result<void>::success();
    const std::size_t bytes_to_write = std::min(value.size(), capacity - 1);
    std::vector<std::byte> bytes(bytes_to_write + 1, std::byte{0});
    for(std::size_t i = 0; i < bytes_to_write; ++i) {
        bytes[i] = static_cast<std::byte>(value[i]);
    }
    return memory.write(address, bytes);
}

} // namespace narval
