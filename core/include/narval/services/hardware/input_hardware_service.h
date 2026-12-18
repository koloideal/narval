#pragma once

#include <array>
#include <cstdint>
#include <narval/application/fap_image_loader.h>
#include <narval/domain/error.h>
#include <narval/memory/guest_memory.h>
#include <narval/domain/input_types.h>
#include <narval/services/hardware/peripheral_service.h>

namespace narval {

class InputHardwareService {
public:
    Result<void> prepare(
        GuestMemory& memory,
        const LoadedFapImage& image,
        PeripheralService& peripherals);
    Result<void> set_button(PeripheralService& peripherals, InputKey key, bool pressed) const;

private:
    struct ButtonDefinition {
        InputKey key;
        const char* symbol;
        std::uint32_t port_base;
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
