#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace narval {

struct ApiVersion {
    std::uint16_t major = 0;
    std::uint16_t minor = 0;
};

struct FapManifest {
    static constexpr std::uint32_t expected_magic = 0x52474448;
    static constexpr std::uint32_t supported_version = 1;
    static constexpr std::size_t serialized_size = 85;
    static constexpr std::size_t max_name_length = 32;
    static constexpr std::size_t max_icon_size = 32;

    std::uint32_t magic = 0;
    std::uint32_t manifest_version = 0;
    ApiVersion api_version;
    std::uint16_t hardware_target_id = 0;
    std::uint16_t stack_size = 0;
    std::uint32_t app_version = 0;
    std::string name;
    bool has_icon = false;
    std::array<std::uint8_t, max_icon_size> icon{};

    bool is_plugin() const {
        return stack_size == 0;
    }
};

} // namespace narval
