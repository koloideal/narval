#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <iomanip>
#include <iostream>
#include <narval/application/fap_image_loader.h>
#include <narval/application/fap_inspector.h>
#include <narval/domain/symbol_hash.h>
#include <narval/loader/memory_layout.h>
#include <narval/loader/relocation_plan.h>
#include <narval/memory/segmented_guest_memory.h>
#include <narval/runtime/runtime_session.h>
#include <narval/services/kernel/furi_service.h>
#include <narval/services/gui/gui_service.h>
#include <narval/application/runtime_catalog.h>
#include <narval/application/runtime_host.h>
#include <narval/services/hardware/bt_service.h>
#include <narval/runtime/guest_work_queue.h>
#include <narval/services/kernel/libc_service.h>
#include <narval/memory/handle_table.h>
#ifdef NARVAL_WITH_UNICORN
#include <narval/cpu/unicorn_cpu_engine.h>
#endif
#include <string>
#include <vector>

namespace {

// Mock BLE central for headless serial-bridge verification: captures what the
// guest transmits (send_indication is the observable TX path) and accepts
// scripted injections through the host notify_* surface.
class CliBleMockBridge : public narval::BtService::BleSerialBridge {
public:
    void start_advertising() override { std::cout << "ble: advertising started\n"; }
    void stop_advertising() override { std::cout << "ble: advertising stopped\n"; }
    bool send_indication(const std::vector<std::uint8_t>& chunk) override {
        std::cout << "ble: indication tx " << chunk.size() << " bytes:";
        for(std::uint8_t b : chunk) std::printf(" %02x", b);
        std::printf("\n");
        tx_chunks += 1;
        return true;
    }
    void update_flow_credit(std::uint32_t bytes) override {
        std::cout << "ble: flow credit " << bytes << "\n";
    }
    void set_rpc_active(bool active) override {
        std::cout << "ble: rpc active " << (active ? 1 : 0) << "\n";
    }
    void disconnect() override { std::cout << "ble: disconnect\n"; }
    void gatt_reset() override { std::cout << "ble: gatt reset\n"; }
    void gatt_add_service(
        const std::vector<std::uint8_t>& uuid, std::uint16_t svc_handle) override {
        std::cout << "ble: gatt svc handle=" << svc_handle << " uuid=";
        for(std::uint8_t b : uuid) std::printf("%02x", b);
        std::printf("\n");
    }
    void gatt_add_characteristic(
        std::uint16_t svc_handle,
        std::uint16_t char_handle,
        const std::vector<std::uint8_t>& uuid,
        std::uint8_t properties,
        bool notify_capable,
        const std::vector<std::uint8_t>& initial_value) override {
        (void)initial_value;
        std::cout << "ble: gatt char svc=" << svc_handle << " handle=" << char_handle
                  << " uuid=";
        for(std::uint8_t b : uuid) std::printf("%02x", b);
        std::printf(" props=%02x notify=%d\n", properties, notify_capable ? 1 : 0);
    }
    void gatt_update_characteristic(
        std::uint16_t char_handle, const std::vector<std::uint8_t>& value) override {
        std::cout << "ble: gatt update char=" << char_handle << " len=" << value.size() << ":";
        for(std::uint8_t b : value) std::printf(" %02x", b);
        std::printf("\n");
    }
    std::size_t tx_chunks = 0;
};

int env_int(const char* name, int fallback) {
    if(const char* v = std::getenv(name)) return std::max(0, std::atoi(v));
    return fallback;
}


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
              << "  narval hash <symbol>     Print Flipper firmware API symbol hash\n  narval bench <file.fap> [seconds]\n                         Wall-clock throughput measurement for perf work\n"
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

int command_info(const std::string& path, bool json_output) {
    try {
        const auto bytes = read_file(path);
        auto catalog_result = narval::build_runtime_catalog();
        if(!catalog_result) {
            std::cerr << "error: " << catalog_result.error().message << '\n';
            return 3;
        }
        ApiCatalog catalog = std::move(catalog_result.value());
        FapInspector inspector{std::move(catalog)};
        auto report = inspector.inspect(std::span<const std::byte>(bytes.data(), bytes.size()));
        if(!report) {
            std::cerr << "error: " << report.error().message << '\n';
            return 3;
        }

        if(json_output) {
            const auto& compat = report.value().compatibility;
            std::cout << "{\"level\":\"" << narval::to_string(compat.level)
                      << "\",\"implemented\":" << compat.implemented_count()
                      << ",\"stubbed\":" << compat.stubbed_count()
                      << ",\"missing\":" << compat.missing_count()
                      << ",\"missing_symbols\":[";
            bool first = true;
            for(const auto& import : compat.imports) {
                if(import.state != narval::ApiResolutionState::Missing) continue;
                if(!first) std::cout << ',';
                first = false;
                std::cout << "\"" << import.name << "\"";
            }
            std::cout << "],\"total_imports\":" << compat.imports.size() << "}\n";
            return 0;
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
        const bool has_type = static_cast<bool>(std::getline(parts, type_text, ':'));
        auto key = keys.find(key_text);
        if(key == keys.end()) continue;
        if(!has_type) {
            // A typeless token is a realistic quick tap: the press edge now,
            // the release edge two slices later. The runtime press model then
            // synthesizes the firmware Short event exactly like hardware.
            events.push_back(ScriptedInput{std::stoi(slice_text), key->second, narval::InputType::Press});
            events.push_back(ScriptedInput{std::stoi(slice_text) + 2, key->second, narval::InputType::Release});
            continue;
        }
        auto type = types.find(type_text);
        if(type == types.end()) continue;
        events.push_back(ScriptedInput{std::stoi(slice_text), key->second, type->second});
    }
    return events;
}

// FNV-1a over the visible framebuffer for cheap frame-diff telemetry.
std::uint64_t fb_hash(const narval::MonoFramebuffer& framebuffer) {
    std::uint64_t hash = 14695981039346656037ull;
    for(int y = 0; y < 64; ++y) {
        for(int x = 0; x < 128; ++x) {
            hash ^= framebuffer.pixel(x, y) ? 1u : 0u;
            hash *= 1099511628211ull;
        }
    }
    return hash;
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
// Wall-clock throughput harness: the scanner's per-slice printing makes cli
// runs useless as perf measurements, so perf work lives here — tight pump
// loop, same virtual-time semantics as interactive runs, no output inside
// the loop. Perf decisions in this project are measurement-driven; this is
// the measuring stick.
int command_bench(const std::string& path, double seconds) {
    try {
        const auto bytes = read_file(path);
        narval::RuntimeHostOptions host_options;
        if(const char* storage_env = std::getenv("NARVAL_STORAGE_ROOT")) {
            host_options.storage_root = storage_env;
        }
        auto host_result = narval::RuntimeHost::create(host_options);
        if(!host_result) {
            std::cerr << "cpu error: " << host_result.error().message << '\n';
            return 5;
        }
        auto host = std::move(host_result.value());

        narval::FapLoadOptions load_options;
        load_options.resolution_mode = narval::ApiResolutionMode::Lenient;
        {
            const std::string filename = std::filesystem::path(path).filename().string();
            const auto dot = filename.rfind('.');
            load_options.appid = dot == std::string::npos ? filename : filename.substr(0, dot);
        }
        auto loaded = host->load_fap(
            std::span<const std::byte>(bytes.data(), bytes.size()),
            load_options);
        if(!loaded) {
            std::cerr << "load error: " << loaded.error().message << '\n';
            return 4;
        }

        // Input-instrumented reality: NARVAL_INPUT_SCRIPT applies with pump
        // indices standing in for scanner slices — menu-bound renderers only
        // reach their hot paths after navigation, so a keyless bench measures
        // the wrong workload.
        const auto input_script = parse_input_script(std::getenv("NARVAL_INPUT_SCRIPT"));

        const auto start = std::chrono::steady_clock::now();
        std::uint64_t total_instructions = 0;
        std::uint64_t pumps = 0;
        std::uint64_t idle_pumps = 0;
        int virtual_ms = 0;
        while(true) {
            const auto now = std::chrono::steady_clock::now();
            if(std::chrono::duration<double>(now - start).count() >= seconds) break;
            for(const auto& event : input_script) {
                if(static_cast<std::uint64_t>(event.slice) == pumps) {
                    (void)host->inject_input(event.key, event.type);
                }
            }
            auto run = host->pump_once(20000);
            if(!run) {
                std::cerr << "runtime error: " << run.error().message << '\n';
                return 6;
            }
            total_instructions += run.value().instructions_executed;
            ++pumps;
            if(run.value().instructions_executed == 0) ++idle_pumps;
            host->advance_time(10);
            virtual_ms += 10;
        }
        const auto end = std::chrono::steady_clock::now();
        const double wall = std::chrono::duration<double>(end - start).count();
        std::cout << "bench: wall=" << wall << "s instructions=" << total_instructions
                  << " pumps=" << pumps << " idle_pumps=" << idle_pumps << '\n';
        std::cout << "bench: " << static_cast<double>(total_instructions) / wall / 1e6
                  << "M insn/s, " << pumps / wall << " pumps/s\n";
        return 0;
    } catch(const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
}

int command_run(const std::string& path, bool trace) {
    try {
        const auto bytes = read_file(path);
        narval::RuntimeHostOptions host_options;
        // NARVAL_STORAGE_ROOT seeds the vfs backing (e.g. a corpus apps_data
        // tree) so asset-dependent apps find their files in headless runs.
        if(const char* storage_env = std::getenv("NARVAL_STORAGE_ROOT")) {
            host_options.storage_root = storage_env;
        }
        auto host_result = narval::RuntimeHost::create(host_options);
        if(!host_result) {
            std::cerr << "cpu error: " << host_result.error().message << '\n';
            return 5;
        }
        auto host = std::move(host_result.value());

        narval::FapLoadOptions load_options;
        load_options.resolution_mode = narval::ApiResolutionMode::Lenient;
        {
            // Firmware derives the appid from the fap filename without extension.
            const std::string filename = std::filesystem::path(path).filename().string();
            const auto dot = filename.rfind('.');
            load_options.appid = dot == std::string::npos ? filename : filename.substr(0, dot);
        }
        auto loaded = host->load_fap(
            std::span<const std::byte>(bytes.data(), bytes.size()),
            load_options);
        if(!loaded) {
            std::cerr << "load error: " << loaded.error().message << '\n';
            return 4;
        }
        if(trace) {
            std::cout << "note: api trace is not wired through RuntimeHost yet\n";
        }

        std::cout << "Narval headless run: " << path << '\n';
        const auto input_script = parse_input_script(std::getenv("NARVAL_INPUT_SCRIPT"));
        // NARVAL_INJECT_NFC_AT=<slice> presents a test iso14443-3a card at the
        // given slice: uid 04DEADBEEF, atqa 0x0004, sak 0x08 — the shape of a
        // common mifare-family tag, for end-to-end bridge verification.
        int nfc_inject_slice = -1;
        if(const char* inject_env = std::getenv("NARVAL_INJECT_NFC_AT")) {
            nfc_inject_slice = std::atoi(inject_env);
        }
        bool nfc_injected = false;
        bool isodep_bridge_installed = false;
        bool ble_bridge_installed = false;
        std::shared_ptr<CliBleMockBridge> ble_mock;
        std::uint64_t total_instructions = 0;
        // NARVAL_SLICES=<n> extends the run past the default 60 slices
        // (10 ms of virtual time each) for apps whose interesting state
        // takes seconds to reach.
        int slice_budget = 60;
        if(const char* slices_env = std::getenv("NARVAL_SLICES")) slice_budget = std::max(1, std::atoi(slices_env));
        for(int slice = 0; slice < slice_budget; ++slice) {
            for(const auto& event : input_script) {
                if(event.slice != slice) continue;
                auto injected = host->inject_input(event.key, event.type);
                if(injected && injected.value()) {
                    std::cout << "input: slice " << slice << " key=" << static_cast<std::uint32_t>(event.key)
                              << " type=" << static_cast<std::uint32_t>(event.type) << '\n';
                }
            }
            if(!isodep_bridge_installed && std::getenv("NARVAL_NFC_MOCK_ISODEP") != nullptr) {
                isodep_bridge_installed = true;
                // Mock T=CL card: answers every apdu with a fixed success
                // shaped like real silicon answers (0x90 0x00 status word)
                // preceded by echo payload — enough to drive guest protocol
                // logic through the live path without hardware.
                host->set_nfc_iso_dep_bridge([](const std::vector<std::uint8_t>& tx) {
                    std::vector<std::uint8_t> response = tx;
                    response.push_back(0x90);
                    response.push_back(0x00);
                    return response;
                });
                std::cout << "nfc: mock iso-dep bridge installed\n";
            }
            if(!ble_bridge_installed && std::getenv("NARVAL_BLE_MOCK") != nullptr) {
                ble_bridge_installed = true;
                ble_mock = std::make_shared<CliBleMockBridge>();
                host->set_ble_bridge(ble_mock);
                std::cout << "ble: mock bridge installed\n";
            }
            if(ble_mock) {
                const int connect_at = env_int("NARVAL_BLE_CONNECT_AT", -1);
                if(connect_at >= 0 && slice == connect_at) {
                    host->ble_central_connected(512);
                    std::cout << "ble: central connected mtu=512\n";
                }
                const int rx_at = env_int("NARVAL_BLE_RX_AT", -1);
                if(rx_at >= 0 && slice == rx_at) {
                    // Default payload exercises the DataReceived callback chain;
                    // NARVAL_BLE_RX_HEX overrides for protocol-shaped probes.
                    std::vector<std::uint8_t> payload{0x01, 0x02, 0x03, 0x04};
                    if(const char* hex = std::getenv("NARVAL_BLE_RX_HEX")) {
                        payload.clear();
                        for(std::string hexs{hex}; hexs.size() >= 2; hexs.erase(0, 2)) {
                            payload.push_back(static_cast<std::uint8_t>(std::stoul(hexs.substr(0, 2), nullptr, 16)));
                        }
                    }
                    host->ble_serial_rx(payload);
                    std::cout << "ble: injected rx " << payload.size() << " bytes\n";
                }
                if(ble_mock->tx_chunks > 0 && std::getenv("NARVAL_BLE_AUTOCONFIRM") != nullptr) {
                    host->ble_tx_confirmed();
                }
            }
            if(!nfc_injected && nfc_inject_slice >= 0 && slice >= nfc_inject_slice) {
                nfc_injected = true;
                // Synthetic NTAG image for headless txrx verification: page 0-1
                // carry the uid + internal bytes as real silicon lays them out,
                // user pages hold an incrementing pattern.
                std::vector<std::uint8_t> memory;
                const std::uint8_t uid[] = {0x04, 0xde, 0xad, 0xbe, 0xef, 0x42, 0x80};
                memory.push_back(uid[0]); memory.push_back(uid[1]); memory.push_back(uid[2]);
                memory.push_back(0x48); // bcc0
                memory.push_back(uid[3]); memory.push_back(uid[4]);
                memory.push_back(uid[5]); memory.push_back(uid[6]);
                for(int page = 2; page < 45; ++page) {
                    for(int byte = 0; byte < 4; ++byte) {
                        memory.push_back(static_cast<std::uint8_t>((page * 4 + byte) & 0xff));
                    }
                }
                // NTAG213 version answer as genuine silicon returns it
                // (storage byte 0x0f maps to NTAG213 in firmware's table)
                // plus a fixed stand-in signature — shape correct, content
                // not a real chip's, which matters only to auth flows.
                const std::vector<std::uint8_t> version = {0x00, 0x04, 0x04, 0x02, 0x01, 0x00, 0x0f, 0x03};
                std::vector<std::uint8_t> signature(32);
                for(std::size_t i = 0; i < signature.size(); ++i) {
                    signature[i] = static_cast<std::uint8_t>(0xa5 ^ i);
                }
                if(std::getenv("NARVAL_NFC_CLASSIC") != nullptr) {
                    // Mifare Classic 1k-shaped inject: sak 0x08 earns the
                    // enriched scanner report, auth frames flow through the
                    // raw type-A transceive path.
                    host->notify_nfc_card(
                        {0},
                        {0x04, 0xde, 0xad, 0xbe},
                        0x0004,
                        0x08,
                        {}, {}, {});
                    if(std::getenv("NARVAL_NFC_MOCK_CLASSIC") != nullptr) {
                        // Operation-level mock card for the classic sync
                        // chain: factory keys accept for both key types,
                        // memory serves a deterministic pattern, writes
                        // persist in the shared state — faithful at the
                        // abstraction the android MifareClassic stack itself
                        // exposes, which is exactly what the bridge mirrors.
                        auto card_state = std::make_shared<std::vector<std::uint8_t>>();
                        for(int block = 0; block < 64; ++block) {
                            for(int byte = 0; byte < 16; ++byte) {
                                card_state->push_back(static_cast<std::uint8_t>((block * 16 + byte) & 0xff));
                            }
                        }
                        narval::NfcService::MfClassicBridge mock;
                        mock.auth = [](std::uint8_t, std::uint8_t, const std::vector<std::uint8_t>& key) {
                            static const std::vector<std::uint8_t> factory(6, 0xff);
                            return key == factory;
                        };
                        mock.read = [card_state](std::uint8_t block) {
                            std::vector<std::uint8_t> out;
                            if(static_cast<std::size_t>(block) * 16 + 16 > card_state->size()) return out;
                            for(int i = 0; i < 16; ++i) out.push_back(card_state->at(block * 16 + i));
                            return out;
                        };
                        mock.write = [card_state](std::uint8_t block, const std::vector<std::uint8_t>& data) {
                            if(data.size() < 16) return false;
                            if(static_cast<std::size_t>(block) * 16 + 16 > card_state->size()) return false;
                            for(int i = 0; i < 16; ++i) card_state->at(block * 16 + i) = data[i];
                            return true;
                        };
                        host->set_nfc_mf_classic_bridge(std::move(mock));
                        std::cout << "nfc: mock mf-classic operation bridge installed\n";
                    }
                } else if(std::getenv("NARVAL_NFC_ISO4A") != nullptr) {
                    // T=CL test card: sak bit 0x20 set, no ultralight image —
                    // the iso14443-4a chain carries it instead.
                    host->notify_nfc_card(
                        {0},
                        {0x04, 0xde, 0xad, 0xbe},
                        0x0004,
                        0x20,
                        {}, {}, {},
                        {0x80, 0x77, 0xf1});
                } else {
                    host->notify_nfc_card(
                        {0},
                        {0x04, 0xde, 0xad, 0xbe, 0xef, 0x42, 0x80},
                        0x0044,
                        0x00,
                        memory, version, signature);
                }
                std::cout << "nfc: injected test card at slice " << slice << '\n';
            }

            auto run = host->pump_once(20000);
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

            host->advance_time(10);

            if(std::getenv("NARVAL_FB_HASH")) {
                std::cout << "fbhash: slice " << slice << " hash=" << std::hex << fb_hash(host->framebuffer()) << std::dec << '\n';
            }
            if(const char* stream_path = std::getenv("NARVAL_FB_STREAM")) {
                // Per-slice raw frame capture for tear analysis: 1024 packed
                // bytes per record, exactly what a concurrent consumer would
                // sample between pumps.
                std::ofstream stream(stream_path, std::ios::binary | std::ios::app);
                stream.write(reinterpret_cast<const char*>(host->framebuffer().bytes().data()), 1024);
            }

            while(auto effect = host->poll_notification_effect()) {
                std::cout << "effect: slice " << slice
                          << " vibro_pulses=" << effect->vibro_pulses.size()
                          << " notes=" << effect->notes.size();
                if(!effect->notes.empty()) {
                    std::cout << " first_hz=" << effect->notes.front().frequency;
                }
                std::cout << '\n';
            }

            while(auto transmission = host->poll_ir_transmission()) {
                std::uint64_t total_us = 0;
                for(std::uint32_t d : transmission->durations) total_us += d;
                std::cout << "ir-tx: freq=" << transmission->frequency
                          << " edges=" << transmission->durations.size()
                          << " total_us=" << total_us
                          << " start=" << (transmission->start_from_mark ? "mark" : "space");
                if(!transmission->durations.empty()) {
                    std::cout << " first=";
                    for(std::size_t i = 0; i < std::min<std::size_t>(transmission->durations.size(), 6); ++i) {
                        std::cout << transmission->durations[i] << " ";
                    }
                }
                std::cout << '\n';
            }

            if(host->finished()) {
                std::cout << "finished, total instructions=" << total_instructions << '\n';
                if(const char* framebuffer_out = std::getenv("NARVAL_FB_OUT")) {
                    write_pbm(host->framebuffer(), framebuffer_out);
                }
                return 0;
            }
        }
        if(const char* framebuffer_out = std::getenv("NARVAL_FB_OUT")) {
            write_pbm(host->framebuffer(), framebuffer_out);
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
    }
    if(command == "bench") {
        if(argc < 3 || argc > 4) {
            std::cerr << "error: bench requires a FAP path and optional seconds\n";
            return 2;
        }
        double seconds = 5.0;
        if(argc == 4) seconds = std::atof(argv[3]);
        if(seconds <= 0) seconds = 5.0;
        return command_bench(argv[2], seconds);
#else
        std::cerr << "error: run requires NARVAL_WITH_UNICORN=ON\n";
        return 2;
#endif
    }
    if(command == "info") {
        if(argc < 3 || argc > 4) {
            std::cerr << "error: info requires a FAP path and optional --json\n";
            return 2;
        }
        const bool json_output = argc > 3 && std::string(argv[3]) == "--json";
        return command_info(argv[2], json_output);
    }

    std::cerr << "error: unknown command '" << command << "'\n";
    print_usage();
    return 2;
}
