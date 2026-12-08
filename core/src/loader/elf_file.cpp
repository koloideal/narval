#include <narval/loader/elf_file.h>

#include <narval/domain/binary_reader.h>
#include <narval/domain/symbol_hash.h>

#include <unordered_set>

namespace narval {
namespace {

constexpr std::size_t elf32_header_size = 52;
constexpr std::size_t elf32_section_header_size = 40;
constexpr std::size_t elf32_symbol_size = 16;
constexpr std::uint16_t elf_machine_arm = 40;
constexpr std::uint32_t sht_symtab = 2;
constexpr std::uint32_t sht_rela = 4;
constexpr std::uint32_t sht_nobits = 8;
constexpr std::uint32_t sht_rel = 9;

Error elf_error(std::string message) {
    return Error::make(ErrorCode::InvalidFormat, "ELF: " + std::move(message));
}

template<typename T>
Result<T> require_field(Result<T> result, const char* field) {
    if(!result) {
        return Result<T>::failure(Error::make(
            result.error().code,
            std::string("ELF: failed to read ") + field + ": " + result.error().message));
    }
    return result;
}

bool range_in_file(std::size_t file_size, std::uint32_t offset, std::uint32_t size) {
    const std::uint64_t end = static_cast<std::uint64_t>(offset) + size;
    return end <= file_size;
}

} // namespace

Result<ElfFile> ElfFile::parse(std::span<const std::byte> bytes) {
    if(bytes.size() < elf32_header_size) {
        return Result<ElfFile>::failure(elf_error("file is smaller than ELF32 header"));
    }

    if(static_cast<char>(bytes[0]) != 0x7f || static_cast<char>(bytes[1]) != 'E' ||
       static_cast<char>(bytes[2]) != 'L' || static_cast<char>(bytes[3]) != 'F') {
        return Result<ElfFile>::failure(elf_error("bad magic"));
    }

    if(static_cast<std::uint8_t>(bytes[4]) != 1) {
        return Result<ElfFile>::failure(Error::make(ErrorCode::Unsupported, "ELF: only ELF32 is supported"));
    }
    if(static_cast<std::uint8_t>(bytes[5]) != 1) {
        return Result<ElfFile>::failure(Error::make(ErrorCode::Unsupported, "ELF: only little-endian files are supported"));
    }

    ElfFile elf;
    elf.image_.assign(bytes.begin(), bytes.end());

    auto type = require_field(detail::read_le16(bytes, 16), "e_type");
    if(!type) return Result<ElfFile>::failure(type.error());
    elf.type_ = type.value();

    auto machine = require_field(detail::read_le16(bytes, 18), "e_machine");
    if(!machine) return Result<ElfFile>::failure(machine.error());
    elf.machine_ = machine.value();

    auto entry = require_field(detail::read_le32(bytes, 24), "e_entry");
    if(!entry) return Result<ElfFile>::failure(entry.error());
    elf.entry_offset_ = entry.value();

    auto section_table_offset = require_field(detail::read_le32(bytes, 32), "e_shoff");
    if(!section_table_offset) return Result<ElfFile>::failure(section_table_offset.error());

    auto flags = require_field(detail::read_le32(bytes, 36), "e_flags");
    if(!flags) return Result<ElfFile>::failure(flags.error());
    elf.flags_ = flags.value();

    auto section_header_size_result = require_field(detail::read_le16(bytes, 46), "e_shentsize");
    if(!section_header_size_result) return Result<ElfFile>::failure(section_header_size_result.error());
    const std::uint16_t section_header_size = section_header_size_result.value();

    auto section_count_result = require_field(detail::read_le16(bytes, 48), "e_shnum");
    if(!section_count_result) return Result<ElfFile>::failure(section_count_result.error());
    const std::uint16_t section_count = section_count_result.value();

    auto section_names_index_result = require_field(detail::read_le16(bytes, 50), "e_shstrndx");
    if(!section_names_index_result) return Result<ElfFile>::failure(section_names_index_result.error());
    const std::uint16_t section_names_index = section_names_index_result.value();

    if(section_count == 0) {
        return Result<ElfFile>::failure(Error::make(ErrorCode::Unsupported, "ELF: extended section numbering is not supported"));
    }
    if(section_header_size < elf32_section_header_size) {
        return Result<ElfFile>::failure(elf_error("section header entry is too small"));
    }
    if(section_names_index >= section_count) {
        return Result<ElfFile>::failure(elf_error("section-name string table index is out of range"));
    }

    const std::uint64_t table_end = static_cast<std::uint64_t>(section_table_offset.value()) +
        static_cast<std::uint64_t>(section_header_size) * section_count;
    if(table_end > bytes.size()) {
        return Result<ElfFile>::failure(elf_error("section header table extends beyond end of file"));
    }

    struct RawSectionName {
        std::uint32_t offset;
    };
    std::vector<RawSectionName> raw_names;
    raw_names.reserve(section_count);
    elf.sections_.reserve(section_count);

    for(std::size_t index = 0; index < section_count; ++index) {
        const std::size_t base = section_table_offset.value() + index * section_header_size;
        auto name_offset = require_field(detail::read_le32(bytes, base + 0), "sh_name");
        auto type_field = require_field(detail::read_le32(bytes, base + 4), "sh_type");
        auto flags_field = require_field(detail::read_le32(bytes, base + 8), "sh_flags");
        auto address = require_field(detail::read_le32(bytes, base + 12), "sh_addr");
        auto offset = require_field(detail::read_le32(bytes, base + 16), "sh_offset");
        auto size = require_field(detail::read_le32(bytes, base + 20), "sh_size");
        auto link = require_field(detail::read_le32(bytes, base + 24), "sh_link");
        auto info = require_field(detail::read_le32(bytes, base + 28), "sh_info");
        auto alignment = require_field(detail::read_le32(bytes, base + 32), "sh_addralign");
        auto entry_size = require_field(detail::read_le32(bytes, base + 36), "sh_entsize");

        const char* fields[] = {"sh_name", "sh_type", "sh_flags", "sh_addr", "sh_offset", "sh_size", "sh_link", "sh_info", "sh_addralign", "sh_entsize"};
        const bool ok[] = {name_offset.has_value(), type_field.has_value(), flags_field.has_value(), address.has_value(), offset.has_value(), size.has_value(), link.has_value(), info.has_value(), alignment.has_value(), entry_size.has_value()};
        for(std::size_t field_index = 0; field_index < 10; ++field_index) {
            if(!ok[field_index]) {
                return Result<ElfFile>::failure(elf_error(std::string("failed to read ") + fields[field_index]));
            }
        }

        if(type_field.value() != sht_nobits && size.value() != 0 &&
           !range_in_file(bytes.size(), offset.value(), size.value())) {
            return Result<ElfFile>::failure(elf_error("section data extends beyond end of file at index " + std::to_string(index)));
        }

        raw_names.push_back(RawSectionName{name_offset.value()});
        elf.sections_.push_back(ElfSection{
            index,
            {},
            type_field.value(),
            flags_field.value(),
            address.value(),
            offset.value(),
            size.value(),
            link.value(),
            info.value(),
            alignment.value(),
            entry_size.value(),
        });
    }

    const ElfSection& names_section = elf.sections_[section_names_index];
    if(names_section.type != 3) {
        return Result<ElfFile>::failure(elf_error("section-name table is not SHT_STRTAB"));
    }
    if(!range_in_file(bytes.size(), names_section.offset, names_section.size)) {
        return Result<ElfFile>::failure(elf_error("section-name string table extends beyond end of file"));
    }
    const std::span<const std::byte> names_data(
        bytes.data() + names_section.offset,
        names_section.size);

    for(std::size_t index = 0; index < elf.sections_.size(); ++index) {
        const std::uint32_t name_offset = raw_names[index].offset;
        auto name = detail::read_cstring(names_data, name_offset);
        if(!name) {
            return Result<ElfFile>::failure(elf_error("invalid section name at index " + std::to_string(index)));
        }
        elf.sections_[index].name = std::move(name.value());
        if(elf.sections_[index].name.starts_with(".fast.rel")) {
            elf.has_fast_relocations_ = true;
        }
    }

    for(const auto& section : elf.sections_) {
        if(!section.name.starts_with(".fast.rel")) continue;
        elf.fast_relocation_sections_.push_back(FastRelocationSectionInfo{
            section.index,
            section.name,
            section.name.substr(std::string(".fast.rel").size()),
        });
    }

    for(const auto& section : elf.sections_) {
        if(section.type != sht_symtab) continue;
        if(section.link >= elf.sections_.size()) {
            return Result<ElfFile>::failure(elf_error("symbol table string link is out of range"));
        }
        const ElfSection& strings = elf.sections_[section.link];
        if(strings.type != 3) {
            return Result<ElfFile>::failure(elf_error("symbol string table is not SHT_STRTAB"));
        }
        if(!range_in_file(bytes.size(), strings.offset, strings.size)) {
            return Result<ElfFile>::failure(elf_error("symbol string table extends beyond end of file"));
        }

        const std::size_t entry_size = section.entry_size == 0 ? elf32_symbol_size : section.entry_size;
        if(entry_size < elf32_symbol_size) {
            return Result<ElfFile>::failure(elf_error("symbol table entry is too small"));
        }
        const std::size_t count = section.size / entry_size;
        const std::span<const std::byte> symbol_data(bytes.data() + section.offset, section.size);
        const std::span<const std::byte> string_data(bytes.data() + strings.offset, strings.size);

        for(std::size_t symbol_index = 0; symbol_index < count; ++symbol_index) {
            const std::size_t base = symbol_index * entry_size;
            auto name_offset = require_field(detail::read_le32(symbol_data, base + 0), "st_name");
            auto value = require_field(detail::read_le32(symbol_data, base + 4), "st_value");
            auto size = require_field(detail::read_le32(symbol_data, base + 8), "st_size");
            auto section_index = require_field(detail::read_le16(symbol_data, base + 14), "st_shndx");
            if(!name_offset || !value || !size || !section_index) {
                return Result<ElfFile>::failure(elf_error("failed to parse symbol table entry"));
            }

            std::string symbol_name;
            if(name_offset.value() != 0) {
                auto parsed_name = detail::read_cstring(string_data, name_offset.value());
                if(!parsed_name) {
                    return Result<ElfFile>::failure(elf_error("invalid symbol name"));
                }
                symbol_name = std::move(parsed_name.value());
            }

            elf.symbols_.push_back(ElfSymbol{
                std::move(symbol_name),
                value.value(),
                size.value(),
                static_cast<std::uint8_t>(symbol_data[base + 12]),
                static_cast<std::uint8_t>(symbol_data[base + 13]),
                section_index.value(),
            });
        }
    }

    std::unordered_set<std::string> seen_imports;
    for(const auto& symbol : elf.symbols_) {
        if(symbol.is_undefined() && !symbol.name.empty() && seen_imports.insert(symbol.name).second) {
            elf.imports_.push_back(ImportSymbol{symbol.name, elf_symbol_hash(symbol.name), symbol.type()});
        }
    }

    for(const auto& section : elf.sections_) {
        if(section.type != sht_rel && section.type != sht_rela) continue;
        const bool is_rela = section.type == sht_rela;
        const std::size_t minimum_entry_size = is_rela ? 12u : 8u;
        const std::size_t entry_size = section.entry_size == 0 ? minimum_entry_size : section.entry_size;
        if(entry_size < minimum_entry_size) {
            return Result<ElfFile>::failure(elf_error("relocation entry is too small"));
        }
        elf.relocation_sections_.push_back(RelocationSectionInfo{
            section.index,
            section.name,
            is_rela ? RelocationSectionKind::Rela : RelocationSectionKind::Rel,
            section.info,
            section.size / entry_size,
        });
    }

    if(elf.machine_ != elf_machine_arm) {
        return Result<ElfFile>::failure(Error::make(ErrorCode::Unsupported, "ELF: only ARM machine files are supported"));
    }

    return Result<ElfFile>::success(std::move(elf));
}

const ElfSection* ElfFile::find_section(std::string_view name) const {
    for(const auto& section : sections_) {
        if(section.name == name) return &section;
    }
    return nullptr;
}

Result<std::span<const std::byte>> ElfFile::section_data(const ElfSection& section) const {
    if(section.size == 0) {
        return Result<std::span<const std::byte>>::success({});
    }
    if(section.type == sht_nobits) {
        return Result<std::span<const std::byte>>::failure(Error::make(
            ErrorCode::InvalidArgument,
            "section has no file bytes because it is SHT_NOBITS"));
    }
    if(!range_in_file(image_.size(), section.offset, section.size)) {
        return Result<std::span<const std::byte>>::failure(Error::make(
            ErrorCode::OutOfBounds,
            "section extends beyond end of file"));
    }
    return Result<std::span<const std::byte>>::success(
        std::span<const std::byte>(image_.data() + section.offset, section.size));
}

} // namespace narval
