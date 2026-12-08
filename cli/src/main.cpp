#include <cstddef>
#include <cstdint>
#include <fstream>
#include <map>
#include <sstream>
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
#include <narval/runtime/runtime_session.h>
#include <narval/services/furi_service.h>
#include <narval/services/gui_service.h>
#include <narval/services/input_hardware_service.h>
#include <narval/runtime/guest_work_queue.h>
#include <narval/services/libc_service.h>
#include <narval/memory/handle_table.h>
#ifdef NARVAL_WITH_UNICORN
#include <narval/cpu/unicorn_cpu_engine.h>
#endif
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



struct ScriptedInput {
    int slice = 0;
    narval::InputKey key = narval::InputKey::Ok;
    narval::InputType type = narval::InputType::Press;
};

std::vector<ScriptedInput> parse_input_script(const char* script) {
    std::vector<ScriptedInput> events;
    if(script == nullptr) return events;
    const std::map<std::string, narval::InputKey> keys = {
        {"up", narval::InputKey::Up}, {"down", narval::InputKey::Down},
        {"right", narval::InputKey::Right}, {"left", narval::InputKey::Left},
        {"ok", narval::InputKey::Ok}, {"back", narval::InputKey::Back},
    };
    const std::map<std::string, narval::InputType> types = {
        {"press", narval::InputType::Press}, {"release", narval::InputType::Release},
        {"short", narval::InputType::Short}, {"long", narval::InputType::Long},
        {"repeat", narval::InputType::Repeat},
    };
    std::istringstream tokens(script);
    std::string token;
    while(std::getline(tokens, token, ',')) {
        std::istringstream parts(token);
        std::string slice_text, key_text, type_text;
        if(!std::getline(parts, slice_text, ':')) continue;
        if(!std::getline(parts, key_text, ':')) continue;
        if(!std::getline(parts, type_text, ':')) continue;
        auto key = keys.find(key_text);
        auto type = types.find(type_text);
        if(key == keys.end() || type == types.end()) continue;
        events.push_back(ScriptedInput{std::stoi(slice_text), key->second, type->second});
    }
    return events;
}

void write_pbm(const narval::MonoFramebuffer& framebuffer, const std::string& path) {
    std::ofstream out(path, std::ios::binary);
    out << "P4\n128 64\n";
    for(std::uint32_t y = 0; y < narval::MonoFramebuffer::height; ++y) {
        for(std::uint32_t byte_x = 0; byte_x < 16; ++byte_x) {
            std::uint8_t packed = 0;
            for(std::uint32_t bit = 0; bit < 8; ++bit) {
                const std::uint32_t x = byte_x * 8 + bit;
                if(framebuffer.pixel(x, y)) packed |= static_cast<std::uint8_t>(0x80u >> bit);
            }
            out.put(static_cast<char>(packed));
        }
    }
}

#ifdef NARVAL_WITH_UNICORN
int command_run(const std::string& path, bool trace) {
    try {
        const auto bytes = read_file(path);
        auto engine_result = narval::UnicornCpuEngine::create();
        if(!engine_result) {
            std::cerr << "cpu error: " << engine_result.error().message << '\n';
            return 5;
        }
        auto engine = std::move(engine_result.value());

        ApiCatalog catalog{ApiProfile{"empty-bootstrap", 0, 0}};
        for(const char* gpio_name : {"gpio_button_up", "gpio_button_down", "gpio_button_right", "gpio_button_left", "gpio_button_ok", "gpio_button_back"}) {
            narval::ApiSymbolDescription gpio;
            gpio.name = gpio_name;
            gpio.kind = narval::ApiSymbolKind::Variable;
            gpio.availability = narval::ApiSymbolAvailability::Implemented;
            gpio.backing_size = 8;
            gpio.backing_alignment = 4;
            (void)catalog.register_symbol(gpio);
        }
        narval::ApiDispatcher dispatcher;
        dispatcher.set_fallback_handler([](narval::ApiInvocation& invocation) {
            invocation.set_result_u32(0);
            return narval::Result<void>::success();
        });
        if(trace) {
            dispatcher.set_trace_sink([](const narval::ApiTraceEvent& event) {
                std::cout << "api " << event.name
                          << " r0=0x" << std::hex << event.register_args[0]
                          << " r1=0x" << std::hex << event.register_args[1]
                          << " r2=0x" << std::hex << event.register_args[2]
                          << " r3=0x" << std::hex << event.register_args[3] << std::dec << '\n';
            });
        }

        narval::FapLoadOptions load_options;
        load_options.resolution_mode = ApiResolutionMode::Lenient;
        auto session_result = narval::RuntimeSession::create(
            std::span<const std::byte>(bytes.data(), bytes.size()),
            *engine,
            engine->memory(),
            catalog,
            dispatcher,
            load_options);
        if(!session_result) {
            std::cerr << "load error: " << session_result.error().message << '\n';
            return 4;
        }
        auto session = std::move(session_result.value());

        narval::LibcService libc{session->heap()};
        auto registered = libc.register_handlers(dispatcher);
        if(!registered) {
            std::cerr << "service error: " << registered.error().message << '\n';
            return 5;
        }

        narval::HandleTable handles;
        narval::FuriService furi{handles};
        registered = furi.register_handlers(dispatcher);
        if(!registered) {
            std::cerr << "service error: " << registered.error().message << '\n';
            return 5;
        }

        narval::GuestWorkQueue guest_work;
        narval::GuiService gui{handles, guest_work};
        registered = gui.register_handlers(dispatcher);
        if(!registered) {
            std::cerr << "service error: " << registered.error().message << '\n';
            return 5;
        }
        session->set_guest_work_queue(guest_work);

        narval::InputHardwareService input_hardware;
        auto hardware_prepared = input_hardware.prepare(engine->memory(), session->image());
        if(!hardware_prepared) {
            std::cerr << "hardware error: " << hardware_prepared.error().message << '\n';
            return 5;
        }

        std::cout << "Narval headless run: " << path << '\n';
        const auto input_script = parse_input_script(std::getenv("NARVAL_INPUT_SCRIPT"));
        std::uint64_t total_instructions = 0;
        for(int slice = 0; slice < 60; ++slice) {
            for(const auto& event : input_script) {
                if(event.slice != slice) continue;
                (void)input_hardware.set_button(
                    engine->memory(),
                    event.key,
                    event.type == narval::InputType::Press ||
                        event.type == narval::InputType::Long ||
                        event.type == narval::InputType::Repeat);
                auto injected = gui.inject_input(event.key, event.type);
                if(injected && injected.value()) {
                    std::cout << "input: slice " << slice << " key=" << static_cast<std::uint32_t>(event.key)
                              << " type=" << static_cast<std::uint32_t>(event.type) << '\n';
                }
            }
            auto run = session->run_slice(20000);
            if(!run) {
                std::cerr << "runtime error: " << run.error().message << '\n';
                return 6;
            }
            total_instructions += run.value().instructions_executed;
            std::cout << "slice " << slice
                      << ": status=" << static_cast<int>(run.value().status)
                      << " instructions=" << run.value().instructions_executed;
            if(run.value().return_value) std::cout << " return=" << *run.value().return_value;
            std::cout << '\n';

            if(run.value().status == narval::RuntimeSliceStatus::Finished) {
                std::cout << "finished, total instructions=" << total_instructions << '\n';
                if(const char* framebuffer_out = std::getenv("NARVAL_FB_OUT")) {
                    write_pbm(gui.framebuffer(), framebuffer_out);
                }
                return 0;
            }
            if(run.value().status == narval::RuntimeSliceStatus::Blocked) {
                std::cout << "blocked after total instructions=" << total_instructions << '\n';
                return 0;
            }

            for(int work_index = 0; work_index < 8; ++work_index) {
                auto pumped = session->pump_guest_work(50000);
                if(!pumped) {
                    std::cerr << "callback error: " << pumped.error().message << '\n';
                    return 7;
                }
                if(!pumped.value()) break;
            }

            furi.advance_ticks(10);
            for(const auto& expired : furi.collect_expired_timers()) {
                narval::GuestWorkItem item;
                item.function = narval::GuestPtr{expired.callback};
                item.args = {expired.context, 0, 0, 0};
                item.arg_count = 1;
                item.debug_name = "furi-timer";
                guest_work.push(std::move(item));
            }
        }
        if(const char* framebuffer_out = std::getenv("NARVAL_FB_OUT")) {
            write_pbm(gui.framebuffer(), framebuffer_out);
            std::cout << "framebuffer written to " << framebuffer_out << '\n';
        }
        std::cout << "slice budget exhausted, total instructions=" << total_instructions << '\n';
        return 0;
    } catch(const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 2;
    }
}
#endif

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
    if(command == "run") {
#ifdef NARVAL_WITH_UNICORN
        if(argc < 3 || argc > 4) {
            std::cerr << "error: run requires a FAP path and optional --trace\n";
            return 2;
        }
        const bool trace = argc == 4 && std::string(argv[3]) == "--trace";
        if(argc == 4 && !trace) {
            std::cerr << "error: unknown run option '" << argv[3] << "'\n";
            return 2;
        }
        return command_run(argv[2], trace);
#else
        std::cerr << "error: run requires NARVAL_WITH_UNICORN=ON\n";
        return 2;
#endif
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
