#pragma once

#include <array>
#include <cstdint>
#include <narval/application/fap_image_loader.h>
#include <narval/domain/error.h>
#include <narval/memory/guest_memory.h>

namespace narval {

enum class InputKey : std::uint32_t {
    Up = 0,
    Down = 1,
    Right = 2,
    Left = 3,
    Ok = 4,
    Back = 5,
};

class InputHardwareService {
public:
    static constexpr GuestPtr virtual_gpio_base{0x68000000};
    static constexpr std::size_t virtual_gpio_size = 4096;

    Result<void> prepare(GuestMemory& memory, const LoadedFapImage& image);
    Result<void> set_button(GuestMemory& memory, InputKey key, bool pressed) const;

private:
    struct ButtonDefinition {
        InputKey key;
        const char* symbol;
        std::uint32_t bank_offset;
        std::uint16_t pin_mask;
        bool inverted;
    };

    static const std::array<ButtonDefinition, 6>& definitions();
    static const ButtonDefinition* button_definition(InputKey key);
    Result<void> write_gpio_pin(
        GuestMemory& memory,
        GuestPtr backing,
        const ButtonDefinition& definition) const;
};

} // namespace narval
