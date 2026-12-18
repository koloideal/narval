#include <narval/services/hardware/input_hardware_service.h>

#include <array>
#include <cstdlib>
#include <string>

namespace narval {
namespace {

// Real STM32WB55 GPIO block layout (RM0434): banks sit on a 0x400 stride and
// the GpioPin struct carries the real port base, so inline guest dereferences
// of pin->port->IDR land in the peripheral MMIO model.
constexpr std::uint32_t gpioa_base = 0x48000000;
constexpr std::uint32_t gpiob_base = 0x48000400;
constexpr std::uint32_t gpioc_base = 0x48000800;
constexpr std::uint32_t gpiod_base = 0x48000C00;
constexpr std::uint32_t gpioe_base = 0x48001000;
constexpr std::uint32_t gpioh_base = 0x48001C00;

Result<void> write_u16(GuestMemory& memory, GuestPtr address, std::uint16_t value) {
    const std::array<std::byte, 2> bytes{
        static_cast<std::byte>(value & 0xffu),
        static_cast<std::byte>((value >> 8u) & 0xffu),
    };
    return memory.write(address, bytes);
}

std::uint32_t ext_bank_base(char bank_letter) {
    switch(bank_letter) {
    case 'a': return gpioa_base;
    case 'b': return gpiob_base;
    case 'c': return gpioc_base;
    case 'd': return gpiod_base;
    case 'e': return gpioe_base;
    case 'h': return gpioh_base;
    default: return 0;
    }
}

} // namespace

Result<void> InputHardwareService::prepare(
    GuestMemory& memory,
    const LoadedFapImage& image,
    PeripheralService& peripherals) {
    for(const auto& definition : definitions()) {
        // Released state: inverted (pull-up) pins read high, OK reads low.
        peripherals.set_input_pin(definition.port_base, definition.pin_mask, definition.inverted);

        for(const auto& placement : image.api_import_plan.placements) {
            if(placement.name == definition.symbol) {
                auto pin_written = write_gpio_pin(memory, placement.resolved_address, definition);
                if(!pin_written) return pin_written;
            }
        }
    }

    // External user pins: firmware inline helpers dereference GpioPin backing
    // directly and perform raw MMIO, so every imported gpio_ext_* variable
    // must carry a valid port pointer and pin mask.
    for(const auto& placement : image.api_import_plan.placements) {
        const std::string& name = placement.name;
        if(name.rfind("gpio_ext_p", 0) != 0 || name.size() < 12) continue;
        const char bank_letter = name[10];
        const std::uint32_t port_base = ext_bank_base(bank_letter);
        if(port_base == 0) continue;
        const int pin_number = std::atoi(name.c_str() + 11);
        if(pin_number < 0 || pin_number > 15) continue;
        ButtonDefinition external{
            InputKey::Ok,
            "",
            port_base,
            static_cast<std::uint16_t>(1u << pin_number),
            false,
        };
        auto pin_written = write_gpio_pin(memory, placement.resolved_address, external);
        if(!pin_written) return pin_written;
    }
    return Result<void>::success();
}

Result<void> InputHardwareService::set_button(
    PeripheralService& peripherals,
    InputKey key,
    bool pressed) const {
    const ButtonDefinition* definition = button_definition(key);
    if(definition == nullptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "unknown input key"));
    }
    const bool logical_pin_high = definition->inverted ? !pressed : pressed;
    peripherals.set_input_pin(definition->port_base, definition->pin_mask, logical_pin_high);
    return Result<void>::success();
}

const std::array<InputHardwareService::ButtonDefinition, 6>& InputHardwareService::definitions() {
    static const std::array<ButtonDefinition, 6> values{{
        {InputKey::Up, "gpio_button_up", gpiob_base, static_cast<std::uint16_t>(1u << 10u), true},
        {InputKey::Down, "gpio_button_down", gpioc_base, static_cast<std::uint16_t>(1u << 6u), true},
        {InputKey::Right, "gpio_button_right", gpiob_base, static_cast<std::uint16_t>(1u << 12u), true},
        {InputKey::Left, "gpio_button_left", gpiob_base, static_cast<std::uint16_t>(1u << 11u), true},
        {InputKey::Ok, "gpio_button_ok", gpioh_base, static_cast<std::uint16_t>(1u << 3u), false},
        {InputKey::Back, "gpio_button_back", gpioc_base, static_cast<std::uint16_t>(1u << 13u), true},
    }};
    return values;
}

const InputHardwareService::ButtonDefinition* InputHardwareService::button_definition(InputKey key) {
    for(const auto& definition : definitions()) {
        if(definition.key == key) return &definition;
    }
    return nullptr;
}

Result<void> InputHardwareService::write_gpio_pin(
    GuestMemory& memory,
    GuestPtr backing,
    const ButtonDefinition& definition) const {
    auto port_written = memory.write_u32(backing, definition.port_base);
    if(!port_written) return port_written;
    return write_u16(memory, backing + 4, definition.pin_mask);
}

} // namespace narval
