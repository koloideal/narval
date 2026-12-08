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

Result<GuestPtr> resolve_fast_entry_symbol(
    const ElfFile& elf,
    const MemoryLayoutPlan& layout,
    const RelocationEntry& entry,
    const ExternalSymbolResolver& external_symbols) {
    if(entry.symbol_kind == RelocationSymbolKind::FastInternalSection) {
        const SectionPlacement* placement = find_placement(layout, entry.fast_section_index);
        if(placement == nullptr) {
            return Result<GuestPtr>::failure(relocation_apply_error(
                "fast relocation refers to a section that is not loaded"));
        }
        return Result<GuestPtr>::success(placement->address + entry.fast_section_value);
    }
    if(entry.symbol_kind == RelocationSymbolKind::FastApiHash) {
        for(const auto& import : elf.imports()) {
            if(import.hash != entry.fast_hash) continue;
            ElfSymbol synthetic;
            synthetic.name = import.name;
            synthetic.section_index = shn_undef;
            return external_symbols.resolve_external(synthetic);
        }
        return Result<GuestPtr>::failure(relocation_apply_error(
            "fast relocation API hash 0x" + std::to_string(entry.fast_hash) +
            " does not match any imported symbol"));
    }
    if(entry.symbol_index >= elf.symbols().size()) {
        return Result<GuestPtr>::failure(relocation_apply_error("symbol index is out of range"));
    }
    return resolve_symbol(layout, elf.symbols()[entry.symbol_index], external_symbols);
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


Result<void> apply_thumb_branch(
    GuestMemory& memory,
    GuestPtr place,
    GuestPtr symbol_address,
    std::uint32_t type) {
    auto upper_result = read_u16(memory, place);
    if(!upper_result) return Result<void>::failure(upper_result.error());
    auto lower_result = read_u16(memory, place + 2);
    if(!lower_result) return Result<void>::failure(lower_result.error());

    const std::uint16_t hi = upper_result.value();
    const std::uint16_t lo = lower_result.value();
    const std::uint32_t sign = (hi >> 10u) & 1u;
    const std::uint32_t j1_initial = (lo >> 13u) & 1u;
    const std::uint32_t j2_initial = (lo >> 11u) & 1u;
    const std::uint32_t i1_initial = (j1_initial ^ sign) ^ 1u;
    const std::uint32_t i2_initial = (j2_initial ^ sign) ^ 1u;
    const std::uint32_t imm10_initial = hi & 0x3ffu;
    const std::uint32_t imm11_initial = lo & 0x7ffu;

    std::int32_t encoded_offset = static_cast<std::int32_t>(
        (sign << 24u) |
        (i1_initial << 23u) |
        (i2_initial << 22u) |
        (imm10_initial << 12u) |
        (imm11_initial << 1u));
    if((encoded_offset & 0x01000000) != 0) encoded_offset -= 0x02000000;

    const bool to_thumb = (symbol_address.value & 1u) != 0;
    const bool is_call = type == 10; // R_ARM_THM_PC22 / R_ARM_THM_CALL
    std::uint32_t blx_bit = 1u << 12u;

    std::int64_t offset = static_cast<std::int64_t>(encoded_offset) +
        static_cast<std::int64_t>(symbol_address.value) -
        static_cast<std::int64_t>(place.value);
    if(!to_thumb && is_call) {
        blx_bit = 0;
        offset = (offset + 3) & ~std::int64_t{3};
    }

    if(!to_thumb || offset >= 0x1000000 || offset < -0x1000000) {
        return Result<void>::failure(Error::make(
            ErrorCode::Unimplemented,
            "relocation apply: Thumb branch requires a trampoline or ARM-mode target support"));
    }

    const std::uint32_t final_sign = (static_cast<std::uint32_t>(offset) >> 24u) & 1u;
    const std::uint32_t i1 = (static_cast<std::uint32_t>(offset) >> 23u) & 1u;
    const std::uint32_t i2 = (static_cast<std::uint32_t>(offset) >> 22u) & 1u;
    const std::uint32_t j1 = final_sign ^ (i1 ^ 1u);
    const std::uint32_t j2 = final_sign ^ (i2 ^ 1u);
    const std::uint32_t imm10 = (static_cast<std::uint32_t>(offset) >> 12u) & 0x3ffu;
    const std::uint32_t imm11 = (static_cast<std::uint32_t>(offset) >> 1u) & 0x7ffu;

    const auto new_hi = static_cast<std::uint16_t>(
        (hi & 0xf800u) | (final_sign << 10u) | imm10);
    const auto new_lo = static_cast<std::uint16_t>(
        (lo & 0xc000u) | (j1 << 13u) | blx_bit | (j2 << 11u) | imm11);

    auto upper_write = write_u16(memory, place, new_hi);
    if(!upper_write) return upper_write;
    return write_u16(memory, place + 2, new_lo);
}


struct VeneerPool {
    GuestPtr base{0};
    std::size_t capacity = 0;
    std::size_t cursor = 0;
    bool active = false;

    // Thumb-2 long jump veneer: ldr.w pc, [pc, #0] followed by the absolute
    // target literal with the Thumb bit preserved for interworking.
    Result<GuestPtr> allocate(GuestMemory& memory, GuestPtr target) {
        if(!active || cursor + 8 > capacity) {
            return Result<GuestPtr>::failure(Error::make(
                ErrorCode::Unimplemented,
                "veneer pool exhausted"));
        }
        const GuestPtr veneer{base.value + static_cast<std::uint32_t>(cursor)};
        cursor += 8;
        const std::uint16_t upper = 0xf8dfu;
        const std::uint16_t lower = 0xf000u;
        auto hi_write = write_u16(memory, veneer, upper);
        if(!hi_write) return Result<GuestPtr>::failure(hi_write.error());
        auto lo_write = write_u16(memory, veneer + 2, lower);
        if(!lo_write) return Result<GuestPtr>::failure(lo_write.error());
        const std::uint32_t literal = target.value | 1u;
        std::byte raw[4] = {
            static_cast<std::byte>(literal & 0xffu),
            static_cast<std::byte>((literal >> 8u) & 0xffu),
            static_cast<std::byte>((literal >> 16u) & 0xffu),
            static_cast<std::byte>((literal >> 24u) & 0xffu)};
        auto lit_write = memory.write(veneer + 4, std::span<const std::byte>(raw, 4));
        if(!lit_write) return Result<GuestPtr>::failure(lit_write.error());
        return Result<GuestPtr>::success(veneer);
    }
};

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
    VeneerPool veneers;
    std::uint32_t highest_end = 0;
    for(const auto& placement : layout.placements) {
        const std::uint64_t end = static_cast<std::uint64_t>(placement.address.value) + placement.size;
        if(end > highest_end) highest_end = static_cast<std::uint32_t>(end);
    }
    const std::uint32_t veneer_base = (highest_end + 4095u) & ~4095u;
    if(veneer_base != 0 && veneer_base < 0x20000000u) {
        constexpr std::size_t veneer_span = 16 * 1024;
        auto mapped = memory.map(
            GuestPtr{veneer_base},
            veneer_span,
            MemoryPermission::Read | MemoryPermission::Write | MemoryPermission::Execute,
            "veneer-pool");
        if(mapped) {
            veneers.base = GuestPtr{veneer_base};
            veneers.capacity = veneer_span;
            veneers.active = true;
        }
    }

    for(const auto& entry : plan.entries) {
        const SectionPlacement* placement = find_placement(layout, entry.target_section_index);
        if(placement == nullptr) {
            return Result<void>::failure(relocation_apply_error("target section is not loaded"));
        }
        if(static_cast<std::uint64_t>(entry.offset_in_target) + 4u > placement->size) {
            return Result<void>::failure(relocation_apply_error("relocation offset is outside target section"));
        }

        const GuestPtr place = placement->address + entry.offset_in_target;
        auto symbol_address = resolve_fast_entry_symbol(
            elf,
            layout,
            entry,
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
        case 42: // R_ARM_TLS_LDO32 — zero TLS base approximation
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
            applied = apply_thumb_branch(memory, place, symbol_address.value(), entry.type);
            if(!applied && veneers.active) {
                auto veneer = veneers.allocate(memory, symbol_address.value());
                if(veneer) {
                    applied = apply_thumb_branch(memory, place, GuestPtr{veneer.value().value | 1u}, entry.type);
                }
            }
            break;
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
