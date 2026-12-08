#include <narval/services/input_hardware_service.h>

#include <array>
#include <cstdlib>
#include <string>

namespace narval {
namespace {

constexpr std::uint32_t gpio_idr_offset = 0x10;
constexpr std::uint32_t bank_stride = 0x100;


Result<void> write_u16(GuestMemory& memory, GuestPtr address, std::uint16_t value) {
    const std::array<std::byte, 2> bytes{
        static_cast<std::byte>(value & 0xffu),
        static_cast<std::byte>((value >> 8u) & 0xffu),
    };
    return memory.write(address, bytes);
}

} // namespace

Result<void> InputHardwareService::prepare(GuestMemory& memory, const LoadedFapImage& image) {
    auto mapped = memory.map(
        virtual_gpio_base,
        virtual_gpio_size,
        MemoryPermission::Read | MemoryPermission::Write,
        "virtual-gpio-mmio");
    if(!mapped) return mapped;

    for(const auto& definition : definitions()) {
        auto idr = memory.read_u32(virtual_gpio_base + definition.bank_offset + gpio_idr_offset);
        if(!idr) return Result<void>::failure(idr.error());
        std::uint32_t value = idr.value();
        if(definition.inverted) {
            value |= definition.pin_mask;
        } else {
            value &= ~static_cast<std::uint32_t>(definition.pin_mask);
        }
        auto written = memory.write_u32(virtual_gpio_base + definition.bank_offset + gpio_idr_offset, value);
        if(!written) return written;

        for(const auto& placement : image.api_import_plan.placements) {
            if(placement.name == definition.symbol) {
                auto pin_written = write_gpio_pin(memory, placement.resolved_address, definition);
                if(!pin_written) return pin_written;
            }
        }
    }

    // External user pins: firmware inline helpers dereference GpioPin backing
    // directly and perform raw MMIO, so every imported gpio_ext_* variable
    // must carry a valid virtual port pointer and pin mask.
    for(const auto& placement : image.api_import_plan.placements) {
        const std::string& name = placement.name;
        if(name.rfind("gpio_ext_p", 0) != 0 || name.size() < 12) continue;
        const char bank_letter = name[10];
        if(bank_letter < 'a' || bank_letter > 'e') continue;
        const int pin_number = std::atoi(name.c_str() + 11);
        if(pin_number < 0 || pin_number > 15) continue;
        ButtonDefinition external{
            InputKey::Ok,
            "",
            static_cast<std::uint32_t>((bank_letter - 'a' + 1) * bank_stride),
            static_cast<std::uint16_t>(1u << pin_number),
            false,
        };
        auto pin_written = write_gpio_pin(memory, placement.resolved_address, external);
        if(!pin_written) return pin_written;
    }
    return Result<void>::success();
}

Result<void> InputHardwareService::set_button(GuestMemory& memory, InputKey key, bool pressed) const {
    const ButtonDefinition* definition = button_definition(key);
    if(definition == nullptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "unknown input key"));
    }
    auto current = memory.read_u32(virtual_gpio_base + definition->bank_offset + gpio_idr_offset);
    if(!current) return Result<void>::failure(current.error());

    const bool logical_pin_high = definition->inverted ? !pressed : pressed;
    std::uint32_t value = current.value();
    if(logical_pin_high) {
        value |= definition->pin_mask;
    } else {
        value &= ~static_cast<std::uint32_t>(definition->pin_mask);
    }
    return memory.write_u32(virtual_gpio_base + definition->bank_offset + gpio_idr_offset, value);
}

const std::array<InputHardwareService::ButtonDefinition, 6>& InputHardwareService::definitions() {
    static const std::array<ButtonDefinition, 6> values{{
        {InputKey::Up, "gpio_button_up", 1 * bank_stride, static_cast<std::uint16_t>(1u << 10u), true},
        {InputKey::Down, "gpio_button_down", 2 * bank_stride, static_cast<std::uint16_t>(1u << 6u), true},
        {InputKey::Right, "gpio_button_right", 1 * bank_stride, static_cast<std::uint16_t>(1u << 12u), true},
        {InputKey::Left, "gpio_button_left", 1 * bank_stride, static_cast<std::uint16_t>(1u << 11u), true},
        {InputKey::Ok, "gpio_button_ok", 3 * bank_stride, static_cast<std::uint16_t>(1u << 3u), false},
        {InputKey::Back, "gpio_button_back", 2 * bank_stride, static_cast<std::uint16_t>(1u << 13u), true},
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
    const std::uint32_t port = virtual_gpio_base.value + definition.bank_offset;
    auto port_written = memory.write_u32(backing, port);
    if(!port_written) return port_written;
    return write_u16(memory, backing + 4, definition.pin_mask);
}

} // namespace narval
