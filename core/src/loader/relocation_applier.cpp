#include <narval/loader/relocation_applier.h>

#include <array>

namespace narval {
namespace {

constexpr std::uint16_t shn_undef = 0;
constexpr std::uint16_t shn_abs = 0xfff1;

Error relocation_apply_error(std::string message) {
    return Error::make(ErrorCode::InvalidFormat, "relocation apply: " + std::move(message));
}

const SectionPlacement* find_placement(const MemoryLayoutPlan& layout, std::size_t section_index) {
    for(const auto& placement : layout.placements) {
        if(placement.section_index == section_index) return &placement;
    }
    return nullptr;
}

Result<GuestPtr> resolve_symbol(
    const MemoryLayoutPlan& layout,
    const ElfSymbol& symbol,
    const ExternalSymbolResolver& external_symbols) {
    if(symbol.section_index == shn_undef) {
        return external_symbols.resolve_external(symbol);
    }
    if(symbol.section_index == shn_abs) {
        return Result<GuestPtr>::success(GuestPtr{symbol.value});
    }
    const SectionPlacement* placement = find_placement(layout, symbol.section_index);
    if(placement == nullptr) {
        return Result<GuestPtr>::failure(relocation_apply_error(
            "symbol '" + symbol.name + "' refers to a section that is not loaded"));
    }
    return Result<GuestPtr>::success(placement->address + symbol.value);
}

Result<std::uint16_t> read_u16(GuestMemory& memory, GuestPtr address) {
    auto bytes = memory.read(address, 2);
    if(!bytes) return Result<std::uint16_t>::failure(bytes.error());
    const auto value = static_cast<std::uint16_t>(bytes.value()[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes.value()[1]) << 8u);
    return Result<std::uint16_t>::success(value);
}

Result<void> write_u16(GuestMemory& memory, GuestPtr address, std::uint16_t value) {
    const std::array<std::byte, 2> bytes{
        static_cast<std::byte>(value & 0xffu),
        static_cast<std::byte>((value >> 8u) & 0xffu),
    };
    return memory.write(address, bytes);
}

Result<void> apply_abs32(GuestMemory& memory, GuestPtr place, GuestPtr symbol_address) {
    auto current = memory.read_u32(place);
    if(!current) return Result<void>::failure(current.error());
    return memory.write_u32(place, current.value() + symbol_address.value);
}

Result<void> apply_rel32(GuestMemory& memory, GuestPtr place, GuestPtr symbol_address) {
    auto current = memory.read_u32(place);
    if(!current) return Result<void>::failure(current.error());
    return memory.write_u32(place, current.value() + symbol_address.value - place.value);
}

Result<void> apply_movw_movt(
    GuestMemory& memory,
    GuestPtr place,
    GuestPtr symbol_address,
    std::uint32_t type) {
    auto upper_result = read_u16(memory, place);
    if(!upper_result) return Result<void>::failure(upper_result.error());
    auto lower_result = read_u16(memory, place + 2);
    if(!lower_result) return Result<void>::failure(lower_result.error());

    const std::uint16_t upper_insn = upper_result.value();
    const std::uint16_t lower_insn = lower_result.value();

    const std::uint32_t i = (upper_insn >> 10u) & 1u;
    const std::uint32_t imm4 = upper_insn & 0x000fu;
    const std::uint32_t imm3 = (lower_insn >> 12u) & 0x7u;
    const std::uint32_t imm8 = lower_insn & 0x00ffu;
    const std::uint32_t addend = (imm4 << 12u) | (i << 11u) | (imm3 << 8u) | imm8;

    std::uint32_t value = symbol_address.value + addend;
    if(type == 48) { // R_ARM_THM_MOVT_ABS
        value >>= 16u;
    } else {
        value &= 0x0000ffffu;
    }

    const std::uint16_t new_upper = static_cast<std::uint16_t>(
        (upper_insn & 0xfbf0u) | (((value >> 11u) & 1u) << 10u) | ((value >> 12u) & 0x000fu));
    const std::uint16_t new_lower = static_cast<std::uint16_t>(
        (lower_insn & 0x8f00u) | (((value >> 8u) & 0x7u) << 12u) | (value & 0x00ffu));

    auto upper_write = write_u16(memory, place, new_upper);
    if(!upper_write) return upper_write;
    return write_u16(memory, place + 2, new_lower);
}

} // namespace

void StaticExternalSymbolResolver::add(std::string name, GuestPtr address) {
    addresses_[std::move(name)] = address;
}

Result<GuestPtr> StaticExternalSymbolResolver::resolve_external(const ElfSymbol& symbol) const {
    const auto it = addresses_.find(symbol.name);
    if(it == addresses_.end()) {
        return Result<GuestPtr>::failure(Error::make(
            ErrorCode::NotFound,
            "external symbol is not resolved: " + symbol.name));
    }
    return Result<GuestPtr>::success(it->second);
}

Result<void> RelocationApplier::apply(
    const ElfFile& elf,
    const MemoryLayoutPlan& layout,
    const RelocationPlan& plan,
    GuestMemory& memory,
    const ExternalSymbolResolver& external_symbols) {
    for(const auto& entry : plan.entries) {
        if(entry.symbol_index >= elf.symbols().size()) {
            return Result<void>::failure(relocation_apply_error("symbol index is out of range"));
        }
        const SectionPlacement* placement = find_placement(layout, entry.target_section_index);
        if(placement == nullptr) {
            return Result<void>::failure(relocation_apply_error("target section is not loaded"));
        }
        if(static_cast<std::uint64_t>(entry.offset_in_target) + 4u > placement->size) {
            return Result<void>::failure(relocation_apply_error("relocation offset is outside target section"));
        }

        const GuestPtr place = placement->address + entry.offset_in_target;
        auto symbol_address = resolve_symbol(
            layout,
            elf.symbols()[entry.symbol_index],
            external_symbols);
        if(!symbol_address) {
            return Result<void>::failure(symbol_address.error());
        }

        Result<void> applied = Result<void>::failure(Error::make(ErrorCode::Unsupported, "unhandled relocation"));
        switch(entry.type) {
        case 0: // R_ARM_NONE
            applied = Result<void>::success();
            break;
        case 2: // R_ARM_ABS32
        case 38: // R_ARM_TARGET1
            applied = apply_abs32(memory, place, symbol_address.value());
            break;
        case 3: // R_ARM_REL32
            applied = apply_rel32(memory, place, symbol_address.value());
            break;
        case 47: // R_ARM_THM_MOVW_ABS_NC
        case 48: // R_ARM_THM_MOVT_ABS
            applied = apply_movw_movt(memory, place, symbol_address.value(), entry.type);
            break;
        case 10: // R_ARM_THM_PC22
        case 28: // R_ARM_CALL
        case 30: // R_ARM_THM_JUMP24
            return Result<void>::failure(Error::make(
                ErrorCode::Unimplemented,
                "relocation apply: Thumb/ARM branch relocations are parsed but not applied yet"));
        default:
            return Result<void>::failure(Error::make(
                ErrorCode::Unsupported,
                "relocation apply: unsupported relocation type " + std::to_string(entry.type)));
        }

        if(!applied) {
            return applied;
        }
    }

    return Result<void>::success();
}

} // namespace narval
