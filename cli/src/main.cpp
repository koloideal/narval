#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <narval/application/fap_image_loader.h>
#include <narval/application/fap_inspector.h>
#include <narval/domain/symbol_hash.h>
#include <narval/loader/memory_layout.h>
#include <narval/loader/relocation_plan.h>
#include <narval/memory/segmented_guest_memory.h>
#include <sstream>
#include <string>
#include <vector>

namespace {

using narval::ApiCatalog;
using narval::ApiResolutionMode;
using narval::ApiResolutionState;
using narval::ApiProfile;
using narval::CompatibilityReport;
using narval::FapInspectionReport;
using narval::FapInspector;
using narval::FapLoadOptions;

std::string hex32(std::uint32_t value) {
    std::ostringstream out;
    out << "0x" << std::hex << std::setfill('0') << std::setw(8) << value;
    return out.str();
}

std::string hex16(std::uint16_t value) {
    std::ostringstream out;
    out << "0x" << std::hex << std::setfill('0') << std::setw(4) << value;
    return out.str();
}

void print_usage() {
    std::cout << "Narval CLI\n"
              << "\n"
              << "Usage:\n"
              << "  narval info <file.fap>   Inspect ELF, manifest, imports, relocations\n"
              << "  narval load <file.fap> [--lenient|--compatibility|--strict]\n"
              << "                         Validate full memory/relocation loading path\n"
              << "  narval hash <symbol>     Print Flipper firmware API symbol hash\n"
              << "  narval help              Show this help\n";
}

std::vector<std::byte> read_file(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if(!input) {
        throw std::runtime_error("cannot open file: " + path);
    }
    input.seekg(0, std::ios::end);
    const std::streamoff size = input.tellg();
    if(size < 0) {
        throw std::runtime_error("cannot determine file size: " + path);
    }
    input.seekg(0, std::ios::beg);

    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    if(size != 0) {
        input.read(reinterpret_cast<char*>(bytes.data()), size);
        if(!input) {
            throw std::runtime_error("cannot read file: " + path);
        }
    }
    return bytes;
}

void print_manifest(const FapInspectionReport& report) {
    const auto& manifest = report.package.manifest;
    std::cout << "Manifest\n"
              << "  name:            " << manifest.name << '\n'
              << "  api:             " << manifest.api_version.major << '.' << manifest.api_version.minor << '\n'
              << "  target:          " << manifest.hardware_target_id << '\n'
              << "  stack size:      " << manifest.stack_size << '\n'
              << "  app version:     " << manifest.app_version << '\n'
              << "  kind:            " << (manifest.is_plugin() ? "plugin" : "standalone app") << '\n'
              << "  icon:            " << (manifest.has_icon ? "yes" : "no") << '\n';
}

void print_elf(const FapInspectionReport& report) {
    const auto& elf = report.package.elf;
    std::cout << "ELF\n"
              << "  type:            " << elf.type() << '\n'
              << "  machine:         " << elf.machine() << '\n'
              << "  entry offset:    " << hex32(elf.entry_offset()) << '\n'
              << "  flags:           " << hex32(elf.flags()) << '\n'
              << "  sections:        " << elf.sections().size() << '\n'
              << "  fast relocations: " << (elf.has_fast_relocations() ? "present" : "none") << '\n';

    if(elf.find_section(".fapassets") != nullptr) {
        std::cout << "  assets section:  present\n";
    }
}

void print_sections(const FapInspectionReport& report) {
    std::cout << "\nSections\n";
    for(const auto& section : report.package.elf.sections()) {
        if(section.index == 0) continue;
        std::cout << "  [" << section.index << "] " << section.name
                  << " type=" << section.type
                  << " flags=" << hex32(section.flags)
                  << " size=" << section.size;
        if(section.entry_size != 0) {
            std::cout << " entsize=" << section.entry_size;
        }
        std::cout << '\n';
    }
}


void print_memory_layout(const FapInspectionReport& report) {
    auto layout_result = narval::MemoryLayoutPlanner::plan(report.package.elf, narval::GuestPtr{0x10000000});
    if(!layout_result) {
        std::cout << "\nMemory layout\n  error: " << layout_result.error().message << '\n';
        return;
    }

    const auto& layout = layout_result.value();
    std::cout << "\nMemory layout\n"
              << "  loadable sections: " << layout.placements.size() << '\n'
              << "  span:              " << layout.span_size << " bytes\n";
    for(const auto& placement : layout.placements) {
        std::cout << "  " << placement.name
                  << " at=" << hex32(placement.address.value)
                  << " size=" << placement.size
                  << " source=" << narval::to_string(placement.source)
                  << '\n';
    }
}

void print_imports(const FapInspectionReport& report) {
    const auto& imports = report.package.elf.imports();
    std::cout << "\nImports (" << imports.size() << ")\n";
    for(const auto& import : imports) {
        std::cout << "  " << import.name << " hash=" << hex32(import.hash) << '\n';
    }
}

void print_relocations(const FapInspectionReport& report) {
    const auto& relocations = report.package.elf.relocation_sections();
    std::cout << "\nRelocation sections (" << relocations.size() << ")\n";
    for(const auto& relocation : relocations) {
        std::cout << "  " << relocation.name
                  << " target_section=" << relocation.target_section_index
                  << " count=" << relocation.relocation_count
                  << " kind=" << (relocation.kind == narval::RelocationSectionKind::Rel ? "REL" : "RELA")
                  << '\n';
    }

    auto plan_result = narval::RelocationPlanner::build(report.package.elf);
    if(!plan_result) {
        std::cout << "  relocation plan error: " << plan_result.error().message << '\n';
        return;
    }

    const auto& plan = plan_result.value();
    std::map<std::uint32_t, std::size_t> type_counts;
    for(const auto& entry : plan.entries) {
        ++type_counts[entry.type];
    }

    std::cout << "  entries:           " << plan.entries.size() << '\n'
              << "  unsupported:       " << plan.unsupported_count() << '\n';
    if(!type_counts.empty()) {
        std::cout << "  types:\n";
        for(const auto& [type, count] : type_counts) {
            std::cout << "    " << narval::arm_relocation_name(type)
                      << " (" << type << "): " << count << '\n';
        }
    }

    const auto error_count = plan.error_count();
    if(error_count != 0) {
        std::cout << "  diagnostics errors: " << error_count << '\n';
    }
}

void print_compatibility(const CompatibilityReport& report) {
    std::cout << "\nCompatibility\n"
              << "  level:           " << narval::to_string(report.level) << '\n'
              << "  implemented:     " << report.implemented_count() << '\n'
              << "  stubbed:         " << report.stubbed_count() << '\n'
              << "  missing:         " << report.missing_count() << '\n';

    if(report.missing_count() != 0) {
        std::cout << "  missing symbols:\n";
        for(const auto& import : report.imports) {
            if(import.state == narval::ApiResolutionState::Missing) {
                std::cout << "    " << import.name << '\n';
            }
        }
    }
}

int command_info(const std::string& path) {
    try {
        const auto bytes = read_file(path);
        ApiCatalog catalog{ApiProfile{"empty-bootstrap", 0, 0}};
        FapInspector inspector{catalog};
        auto report = inspector.inspect(std::span<const std::byte>(bytes.data(), bytes.size()));
        if(!report) {
            std::cerr << "error: " << report.error().message << '\n';
            return 3;
        }

        std::cout << "Narval FAP inspection: " << path << "\n\n";
        print_manifest(report.value());
        std::cout << '\n';
        print_elf(report.value());
        print_sections(report.value());
        print_memory_layout(report.value());
        print_imports(report.value());
        print_relocations(report.value());
        print_compatibility(report.value().compatibility);
        return 0;
    } catch(const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 2;
    }
}


std::size_t count_api_state(const narval::ApiImportLayoutPlan& plan, ApiResolutionState state) {
    std::size_t count = 0;
    for(const auto& placement : plan.placements) {
        if(placement.state == state) ++count;
    }
    return count;
}

int command_load(const std::string& path, ApiResolutionMode mode) {
    try {
        const auto bytes = read_file(path);
        ApiCatalog catalog{ApiProfile{"empty-bootstrap", 0, 0}};
        narval::SegmentedGuestMemory memory;
        FapLoadOptions options;
        options.resolution_mode = mode;

        auto image = narval::FapImageLoader::load(
            std::span<const std::byte>(bytes.data(), bytes.size()),
            memory,
            catalog,
            options);
        if(!image) {
            std::cerr << "load error: " << image.error().message << '\n';
            return 4;
        }

        const auto& loaded = image.value();
        std::cout << "Narval FAP load validation: " << path << "\n\n"
                  << "  status:            loaded\n"
                  << "  mode:              " << narval::to_string(mode) << '\n'
                  << "  entry:             " << hex32(loaded.entry_point.value) << '\n'
                  << "  sections:          " << loaded.memory_layout.placements.size() << '\n'
                  << "  relocation fixups: " << loaded.relocation_plan.entries.size() << '\n'
                  << "  api placements:    " << loaded.api_import_plan.placements.size() << '\n'
                  << "    implemented:     " << count_api_state(loaded.api_import_plan, ApiResolutionState::Implemented) << '\n'
                  << "    stubbed:         " << count_api_state(loaded.api_import_plan, ApiResolutionState::Stubbed) << '\n'
                  << "    missing/lenient: " << count_api_state(loaded.api_import_plan, ApiResolutionState::Missing) << '\n';

        if(count_api_state(loaded.api_import_plan, ApiResolutionState::Missing) != 0) {
            std::cout << "\n  note: empty bootstrap catalog was used; unresolved symbols are only\n"
                      << "        structural placeholders in lenient mode, not runnable API behavior.\n";
        }
        return 0;
    } catch(const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 2;
    }
}

} // namespace

int main(int argc, char** argv) {
    if(argc < 2) {
        print_usage();
        return 2;
    }

    const std::string command = argv[1];
    if(command == "help" || command == "--help" || command == "-h") {
        print_usage();
        return 0;
    }
    if(command == "hash") {
        if(argc != 3) {
            std::cerr << "error: hash requires exactly one symbol\n";
            return 2;
        }
        std::cout << hex32(narval::elf_symbol_hash(argv[2])) << '\n';
        return 0;
    }
    if(command == "load") {
        if(argc < 3 || argc > 4) {
            std::cerr << "error: load requires a FAP path and optional resolution mode\n";
            return 2;
        }
        ApiResolutionMode mode = ApiResolutionMode::Compatibility;
        if(argc == 4) {
            const std::string mode_name = argv[3];
            if(mode_name == "--strict") {
                mode = ApiResolutionMode::Strict;
            } else if(mode_name == "--compatibility") {
                mode = ApiResolutionMode::Compatibility;
            } else if(mode_name == "--lenient") {
                mode = ApiResolutionMode::Lenient;
            } else {
                std::cerr << "error: unknown resolution mode '" << mode_name << "'\n";
                return 2;
            }
        }
        return command_load(argv[2], mode);
    }
    if(command == "info") {
        if(argc != 3) {
            std::cerr << "error: info requires exactly one FAP path\n";
            return 2;
        }
        return command_info(argv[2]);
    }

    std::cerr << "error: unknown command '" << command << "'\n";
    print_usage();
    return 2;
}
