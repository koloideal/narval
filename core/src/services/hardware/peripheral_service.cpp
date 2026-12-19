#include <narval/services/hardware/peripheral_service.h>

#include <array>
#include <cstring>
#include <map>
#include <narval/application/fap_image_loader.h>
#include <optional>

namespace narval {
namespace {

// STM32WB55 peripheral bases (RM0434).
constexpr std::uint32_t tim_bases[] = {0x40000000, 0x40012C00, 0x40014400, 0x40014800};
constexpr std::uint32_t tim1_base = 0x40012C00;
constexpr std::uint32_t tim16_base = 0x40014400;
constexpr std::uint32_t tim17_base = 0x40014800;
constexpr std::uint32_t tim2_base = 0x40000000;
constexpr std::uint32_t usart_bases[] = {0x40013800, 0x40008000};
constexpr std::uint32_t spi_bases[] = {0x40013000, 0x40003800};
constexpr std::uint32_t i2c_bases[] = {0x40005400, 0x40005800};
constexpr std::uint32_t gpio_bases[] = {
    0x48000000, 0x48000400, 0x48000800, 0x48000C00, 0x48001000, 0x48001C00};

constexpr std::uint32_t peripheral_window_base = 0x40000000;
constexpr std::uint32_t peripheral_window_size = 0x20000000;
constexpr std::uint32_t ppb_window_base = 0xE0000000;
constexpr std::uint32_t ppb_window_size = 0x01000000;

// TIM register offsets.
constexpr std::uint32_t tim_cr1 = 0x00;
constexpr std::uint32_t tim_dier = 0x0C;
constexpr std::uint32_t tim_sr = 0x10;
constexpr std::uint32_t tim_egr = 0x14;
constexpr std::uint32_t tim_cnt = 0x24;
constexpr std::uint32_t tim_psc = 0x28;
constexpr std::uint32_t tim_arr = 0x2C;
constexpr std::uint32_t tim_rcc_ccr_first = 0x34;

// GPIO register offsets.
constexpr std::uint32_t gpio_idr = 0x10;
constexpr std::uint32_t gpio_odr = 0x14;
constexpr std::uint32_t gpio_bsrr = 0x18;
constexpr std::uint32_t gpio_brr = 0x28;

// furi_hal_interrupt ids matching targets/f7/furi_hal/furi_hal_interrupt.h.
constexpr std::uint32_t interrupt_tim1_trg_com_tim17 = 0;
constexpr std::uint32_t interrupt_tim1_cc = 1;
constexpr std::uint32_t interrupt_tim1_up_tim16 = 2;
constexpr std::uint32_t interrupt_tim2 = 3;

// Timer tick source: the WB55 runs its APB timer domains at 64 MHz.
constexpr double timer_clock_hz = 64000000.0;

Result<std::uint32_t> arg(ApiInvocation& invocation, std::size_t index) {
    return invocation.arg32(index);
}

bool in_range(std::uint32_t address, std::uint32_t base, std::uint32_t size) {
    return address >= base && address < base + size;
}

} // namespace

PeripheralService::PeripheralService(HandleTable& handles, GuestHeap& heap, GuestWorkQueue& work_queue)
    : handles_(&handles), heap_(&heap), work_queue_(&work_queue) {
    peripheral_window_.service = this;
    peripheral_window_.base = peripheral_window_base;
    ppb_window_.service = this;
    ppb_window_.base = ppb_window_base;
}

Result<void> PeripheralService::attach(CpuEngine& engine) {
    auto first = engine.map_mmio(
        GuestPtr{peripheral_window_base}, peripheral_window_size, peripheral_window_);
    if(!first) return first;
    return engine.map_mmio(GuestPtr{ppb_window_base}, ppb_window_size, ppb_window_);
}

std::uint32_t PeripheralService::reg_read(std::uint32_t address) {
    const auto it = regs_.find(address & ~3u);
    std::uint32_t value = it == regs_.end() ? 0 : it->second;
    const unsigned shift = (address & 3u) * 8u;
    return shift == 0 ? value : (value >> shift);
}

void PeripheralService::reg_write(std::uint32_t address, std::uint32_t value, unsigned size) {
    const std::uint32_t aligned = address & ~3u;
    if(size >= 4) {
        regs_[aligned] = value;
        return;
    }
    std::uint32_t current = regs_.contains(aligned) ? regs_[aligned] : 0;
    const unsigned shift = (address & 3u) * 8u;
    const std::uint32_t mask = size == 2 ? 0xffffu : 0xffu;
    current = (current & ~(mask << shift)) | ((value & mask) << shift);
    regs_[aligned] = current;
}

bool PeripheralService::is_timer_base(std::uint32_t address) const {
    for(const std::uint32_t base : tim_bases) {
        if(in_range(address, base, 0x400)) return true;
    }
    return false;
}

std::uint32_t PeripheralService::timer_cnt(std::uint32_t base) {
    timer_update(base);
    return regs_[base + tim_cnt] & (base == tim2_base ? 0xffffffffu : 0xffffu);
}

void PeripheralService::timer_update(std::uint32_t base) {
    auto& state = timers_[base];
    if(state.last_ms == 0) {
        state.last_ms = time_ms_;
        return;
    }
    if(time_ms_ <= state.last_ms) return;
    regs_[base + tim_cnt] &= ~0u; // ensure entry exists
    const bool enabled = (regs_[base + tim_cr1] & 1u) != 0;
    if(!enabled) {
        state.last_ms = time_ms_;
        return;
    }
    const std::uint32_t psc = regs_[base + tim_psc] & 0xffffu;
    const std::uint32_t arr = regs_[base + tim_arr];
    const double ticks = (static_cast<double>(time_ms_ - state.last_ms) * (timer_clock_hz / 1000.0)) /
        (static_cast<double>(psc) + 1.0) + state.accum_ticks;
    const std::uint64_t whole = static_cast<std::uint64_t>(ticks);
    state.accum_ticks = ticks - static_cast<double>(whole);
    state.last_ms = time_ms_;
    if(whole == 0) return;
    const std::uint64_t wrap = static_cast<std::uint64_t>(arr) + 1;
    const std::uint64_t cnt = regs_[base + tim_cnt] + whole;
    if(cnt >= wrap) {
        regs_[base + tim_sr] |= 1u; // UIF
        regs_[base + tim_cnt] = static_cast<std::uint32_t>(cnt % wrap);
        const bool update_irq_enabled = (regs_[base + tim_dier] & 1u) != 0;
        auto id = interrupt_id_for_timer(base);
        if(update_irq_enabled && id) {
            fire_interrupt(*id);
        }
    } else {
        regs_[base + tim_cnt] = static_cast<std::uint32_t>(cnt);
    }
}

std::optional<std::uint32_t> PeripheralService::interrupt_id_for_timer(std::uint32_t base) const {
    switch(base) {
    case tim2_base: return interrupt_tim2;
    case tim1_base: return interrupt_tim1_up_tim16;
    case tim16_base: return interrupt_tim1_up_tim16;
    case tim17_base: return interrupt_tim1_trg_com_tim17;
    default: return std::nullopt;
    }
}

void PeripheralService::fire_interrupt(std::uint32_t interrupt_id) {
    if(interrupt_id >= interrupts_.size()) return;
    const auto& line = interrupts_[interrupt_id];
    if(line.isr == 0 || !line.enabled) return;
    GuestWorkItem item;
    item.function = GuestPtr{line.isr};
    item.args = {line.context, 0, 0, 0};
    item.arg_count = 1;
    item.debug_name = "hw-interrupt";
    work_queue_->push(std::move(item));
}

std::uint64_t PeripheralService::mmio_read(std::uint64_t address, unsigned /*size*/) {
    const std::uint32_t addr = static_cast<std::uint32_t>(address);
    switch(addr) {
    case 0xE000ED00: return 0x410FC241; // CPUID: Cortex-M4 r1p1
    case 0xE0042000: return 0x20049530; // DBGMCU_IDCODE (WB55)
    case 0xE0001004: return static_cast<std::uint64_t>(time_ms_) * 64000; // DWT_CYCCNT
    case 0xE000E018: return 0; // SysTick CVR
    default: break;
    }
    if(is_timer_base(addr)) {
        const std::uint32_t offset = addr - (addr & ~0xfffu);
        if(offset == tim_cnt) return timer_cnt(addr & ~0xfffu);
    }
    for(const std::uint32_t base : usart_bases) {
        if(addr == base + 0x1C) return reg_read(addr) | 0x40C0u; // TXE|TC|TEACK
    }
    for(const std::uint32_t base : spi_bases) {
        if(addr == base + 0x08) return reg_read(addr) | 0x02u; // TXE
    }
    for(const std::uint32_t base : i2c_bases) {
        if(addr == base + 0x18) return reg_read(addr) | 0x41u; // TXE|TC
    }
    return reg_read(addr);
}

void PeripheralService::mmio_write(std::uint64_t address, unsigned size, std::uint64_t value) {
    const std::uint32_t addr = static_cast<std::uint32_t>(address);
    for(const std::uint32_t base : gpio_bases) {
        const std::uint32_t offset = addr - base;
        if(offset == gpio_bsrr) {
            std::uint32_t odr = regs_[base + gpio_odr];
            odr = (odr & ~(value >> 16u)) | (value & 0xffffu);
            regs_[base + gpio_odr] = odr;
            return;
        }
        if(offset == gpio_brr) {
            regs_[base + gpio_odr] &= ~static_cast<std::uint32_t>(value);
            return;
        }
        if(offset == gpio_odr && size >= 4) {
            // Raw ODR write: mirror into IDR is intentional — loopback isn't
            // modelled, ODR stays the output latch.
            reg_write(addr, value, size);
            return;
        }
    }
    if(is_timer_base(addr)) {
        const std::uint32_t offset = addr - (addr & ~0xfffu);
        if(offset == tim_egr && (value & 1u)) {
            regs_[(addr & ~0xfffu) + tim_cnt] = 0;
            regs_[(addr & ~0xfffu) + tim_sr] = 0;
            return;
        }
    }
    reg_write(addr, static_cast<std::uint32_t>(value), size);
}

void PeripheralService::advance_time(std::uint32_t time_ms) {
    time_ms_ = time_ms;
    for(const std::uint32_t base : tim_bases) {
        timer_update(base);
    }
}

void PeripheralService::set_input_pin(std::uint32_t port_base, std::uint16_t pin_mask, bool high) {
    std::uint32_t idr = regs_[port_base + gpio_idr];
    if(high) {
        idr |= pin_mask;
    } else {
        idr &= ~static_cast<std::uint32_t>(pin_mask);
    }
    regs_[port_base + gpio_idr] = idr;
}

std::uint32_t PeripheralService::gpio_read(GuestMemory& memory, std::uint32_t pin_address) {
    auto port = memory.read_u32(GuestPtr{pin_address});
    auto pin = memory.read_u32(GuestPtr{pin_address + 4});
    if(!port || !pin) return 0;
    const std::uint32_t mask = pin.value() & 0xffffu;
    return (reg_read(port.value() + gpio_idr) & mask) != 0 ? 1 : 0;
}

void PeripheralService::gpio_write(GuestMemory& memory, std::uint32_t pin_address, bool level) {
    auto port = memory.read_u32(GuestPtr{pin_address});
    auto pin = memory.read_u32(GuestPtr{pin_address + 4});
    if(!port || !pin) return;
    const std::uint32_t mask = pin.value() & 0xffffu;
    std::uint32_t odr = regs_[port.value() + gpio_odr];
    if(level) {
        odr |= mask;
    } else {
        odr &= ~mask;
    }
    regs_[port.value() + gpio_odr] = odr;
}

GuestPtr PeripheralService::guest_cstring(GuestMemory& memory, const char* text) {
    const std::string value(text);
    const std::uint32_t key = static_cast<std::uint32_t>(
        std::hash<std::string>{}(value));
    const auto cached = cached_strings_.find(key);
    if(cached != cached_strings_.end()) return cached->second;
    auto allocation = heap_->allocate(value.size() + 1, 4);
    if(!allocation) return GuestPtr{0};
    std::vector<std::byte> bytes(value.size() + 1, std::byte{0});
    std::memcpy(bytes.data(), value.data(), value.size());
    (void)memory.write(allocation.value(), bytes);
    cached_strings_[key] = allocation.value();
    return allocation.value();
}

Result<void> PeripheralService::return_zero(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> PeripheralService::return_one(ApiInvocation& invocation) {
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> PeripheralService::generic_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<OpaqueObject>()));
    return Result<void>::success();
}

Result<void> PeripheralService::generic_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> PeripheralService::default_subghz_frequency(ApiInvocation& invocation) {
    // Sub-GHz correct-empty backend: the CC1101 ships with a 433.92 MHz
    // default region preset.
    invocation.set_result_u32(433920000);
    return Result<void>::success();
}

static void materialize_subghz_preset(
    GuestHeap* heap,
    GuestMemory& memory,
    std::uint32_t& ptr_out,
    std::uint32_t& size_out) {
    if(ptr_out != 0) return;
    // CC1101 register pairs (addr,value) + 0,0 terminator + 8 PA-table bytes —
    // the firmware preset_data wire format apps index into directly.
    static const std::uint8_t preset[] = {
        0x00, 0x29, 0x02, 0x0e, 0x03, 0x47, 0x08, 0x32,
        0x0b, 0x06, 0x0c, 0x1d, 0x0d, 0x1c, 0x0e, 0x47,
        0x10, 0xb0, 0x11, 0x32, 0x12, 0x14, 0x13, 0x22,
        0x14, 0xe9, 0x15, 0xca, 0x18, 0x18, 0x19, 0x16,
        0x1b, 0x43, 0x1c, 0x40, 0x1d, 0x91, 0x21, 0x56,
        0x22, 0x11, 0x23, 0xe9, 0x24, 0x2a, 0x25, 0x00,
        0x26, 0x1f, 0x29, 0x59, 0x2a, 0x81, 0x2b, 0x35,
        0x2c, 0x09, 0x2d, 0x51, 0x2e, 0x31, 0x2f, 0x41,
        0x30, 0x04, 0x00, 0x00,
        0x00, 0x12, 0x35, 0x67, 0x8c, 0x50, 0xc0, 0xc0,
    };
    auto allocation = heap->allocate(sizeof(preset), 4);
    if(!allocation) return;
    std::vector<std::byte> bytes(sizeof(preset));
    for(std::size_t i = 0; i < sizeof(preset); ++i) {
        bytes[i] = static_cast<std::byte>(preset[i]);
    }
    (void)memory.write(allocation.value(), bytes);
    ptr_out = allocation.value().value;
    size_out = sizeof(preset);
}

Result<void> PeripheralService::subghz_preset_data(ApiInvocation& invocation) {
    materialize_subghz_preset(heap_, invocation.memory(), subghz_preset_ptr_, subghz_preset_size_);
    invocation.set_result_u32(subghz_preset_ptr_);
    return Result<void>::success();
}

Result<void> PeripheralService::subghz_preset_data_size(ApiInvocation& invocation) {
    materialize_subghz_preset(heap_, invocation.memory(), subghz_preset_ptr_, subghz_preset_size_);
    invocation.set_result_u32(subghz_preset_size_);
    return Result<void>::success();
}

Result<void> PeripheralService::subghz_preset_name(ApiInvocation& invocation) {
    invocation.set_result_u32(guest_cstring(invocation.memory(), "AM650").value);
    return Result<void>::success();
}

Result<void> PeripheralService::subghz_preset_count(ApiInvocation& invocation) {
    invocation.set_result_u32(4);
    return Result<void>::success();
}

Result<void> PeripheralService::subghz_frequency_count(ApiInvocation& invocation) {
    invocation.set_result_u32(8);
    return Result<void>::success();
}

Result<void> PeripheralService::subghz_frequency_at(ApiInvocation& invocation) {
    static const std::uint32_t frequencies[8] = {
        300000000, 315000000, 348000000, 390000000,
        418000000, 433920000, 868350000, 915000000,
    };
    auto index = arg(invocation, 1);
    const std::uint32_t idx = index ? index.value() % 8 : 0;
    invocation.set_result_u32(frequencies[idx]);
    return Result<void>::success();
}

Result<void> PeripheralService::populate_variables(const LoadedFapImage& image, GuestMemory& memory) {
    const auto w32 = [&memory](GuestPtr at, std::uint32_t value) {
        std::vector<std::byte> bytes(4);
        for(int i = 0; i < 4; ++i) bytes[i] = static_cast<std::byte>((value >> (8u * i)) & 0xffu);
        return memory.write(at, bytes);
    };
    const auto alloc_struct = [this, &memory](std::uint32_t size) -> std::uint32_t {
        auto allocation = heap_->allocate(size, 4);
        if(!allocation) return 0;
        std::vector<std::byte> zeros(size, std::byte{0});
        (void)memory.write(allocation.value(), zeros);
        return allocation.value().value;
    };
    // Unique pin backing cache so repeated handles share GpioPin structs.
    std::map<std::pair<std::uint32_t, std::uint16_t>, std::uint32_t> pins;
    const auto pin = [&alloc_struct, &w32, &pins, &memory](
                         std::uint32_t port, std::uint16_t mask) -> std::uint32_t {
        const auto key = std::make_pair(port, mask);
        const auto cached = pins.find(key);
        if(cached != pins.end()) return cached->second;
        const std::uint32_t at = alloc_struct(8);
        if(at == 0) return 0;
        (void)w32(GuestPtr{at}, port);
        const std::vector<std::byte> pin_bytes{
            static_cast<std::byte>(mask & 0xffu), static_cast<std::byte>((mask >> 8u) & 0xffu),
            std::byte{0}, std::byte{0}};
        (void)memory.write(GuestPtr{at + 4}, pin_bytes);
        pins[key] = at;
        return at;
    };
    constexpr std::uint32_t gpioa = 0x48000000;
    constexpr std::uint32_t gpiob = 0x48000400;
    constexpr std::uint32_t spi1 = 0x40013000; // STM32WB55 SPI1 (bus_r)
    constexpr std::uint32_t spi2 = 0x40003800; // SPI2 (bus_d)
    constexpr std::uint32_t i2c1 = 0x40005400; // internal power bus
    constexpr std::uint32_t i2c3 = 0x40005C00; // external bus
    for(const auto& placement : image.api_import_plan.placements) {
        if(placement.kind != ApiSymbolKind::Variable) continue;
        const GuestPtr at = placement.resolved_address;
        if(at.value == 0) continue;
        const std::string& name = placement.name;
        if(name == "furi_hal_spi_bus_r" || name == "furi_hal_spi_bus_d") {
            if(placement.backing_size < 12) continue;
            // FuriHalSpiBus { spi, callback, current_handle }
            (void)w32(at, name == "furi_hal_spi_bus_r" ? spi1 : spi2);
        } else if(name.rfind("furi_hal_spi_bus_handle_", 0) == 0) {
            if(getenv("NARVAL_TRACE_STUBS") != nullptr) {
                fprintf(stderr, "[probe] spi-handle %s at=%08x backing=%zu\n",
                    name.c_str(), at.value, placement.backing_size);
            }
            if(placement.backing_size < 24) continue;
            const bool bus_d =
                name.find("display") != std::string::npos ||
                name.find("sd_") != std::string::npos;
            // FuriHalSpiBus { spi, callback, current_handle }
            const std::uint32_t bus = alloc_struct(12);
            if(bus != 0) (void)w32(GuestPtr{bus}, bus_d ? spi2 : spi1);
            // External connector: miso pa6, mosi pa7, sck pb3, cs pa4.
            const std::uint32_t miso = pin(gpioa, 1u << 6u);
            const std::uint32_t mosi = pin(gpioa, 1u << 7u);
            const std::uint32_t sck = pin(gpiob, 1u << 3u);
            const std::uint32_t cs = pin(gpioa, 1u << 4u);
            // FuriHalSpiBusHandle { bus, callback, miso, mosi, sck, cs }
            (void)w32(at, bus);
            (void)w32(at + 4, 0);
            (void)w32(at + 8, miso);
            (void)w32(at + 12, mosi);
            (void)w32(at + 16, sck);
            (void)w32(at + 20, cs);
            if(getenv("NARVAL_TRACE_STUBS") != nullptr) {
                fprintf(stderr, "[probe] spi-handle-wrote bus=%08x miso=%08x sck=%08x cs=%08x\n",
                    bus, miso, sck, cs);
            }
        } else if(name == "furi_hal_i2c_handle_external" || name == "furi_hal_i2c_handle_power") {
            if(placement.backing_size < 8) continue;
            const std::uint32_t bus = alloc_struct(12);
            if(bus != 0) {
                (void)w32(GuestPtr{bus}, name == "furi_hal_i2c_handle_power" ? i2c1 : i2c3);
            }
            (void)w32(at, bus);
            (void)w32(at + 4, 0);
        } else if(name == "furi_hal_i2c_bus_external" || name == "furi_hal_i2c_bus_power") {
            if(placement.backing_size < 12) continue;
            (void)w32(at, name == "furi_hal_i2c_bus_power" ? i2c1 : i2c3);
        } else if(name == "usb_hid" || name == "usb_cdc" || name == "usb_serial" ||
                  name == "usb_cdc_single" || name == "usb_cdc_dual") {
            // Firmware exports these as FuriHalUsbInterface structs. Apps
            // clone them into their own interface and patch descriptor bytes
            // (dev_descr/cfg_descr/str_*_descr pointers at +0x10..+0x20), so
            // each must point at a real writable buffer; callback slots at
            // +0..+0xc get the noop thunk in case an app passes the stock
            // interface itself to furi_hal_usb_set_config.
            if(placement.backing_size < 0x2c) continue;
            (void)w32(at, usbd_noop_thunk_);
            (void)w32(at + 4, usbd_noop_thunk_);
            (void)w32(at + 8, usbd_noop_thunk_);
            (void)w32(at + 0xc, usbd_noop_thunk_);
            (void)w32(at + 0x10, alloc_struct(0x20)); // dev_descr
            (void)w32(at + 0x14, alloc_struct(0x40)); // cfg_descr
            (void)w32(at + 0x18, alloc_struct(0x20)); // str_man_descr
            (void)w32(at + 0x1c, alloc_struct(0x20)); // str_prod_descr
            (void)w32(at + 0x20, alloc_struct(0x20)); // str_serial_descr
        } else if(name.rfind("usbd_", 0) == 0) {
            // usbd_devfs etc. are struct usbd_driver vtables — every slot a
            // function pointer the guest tail-calls.
            if(usbd_noop_thunk_ == 0) continue;
            for(std::uint32_t off = 0; off + 4 <= placement.backing_size; off += 4) {
                (void)w32(at + off, usbd_noop_thunk_);
            }
        } else if(name == "gpio_pins" || name == "input_pins") {
            // Firmware resource tables apps iterate directly (12/16-byte
            // records). GpioPinRecord {pin, name, channel u8, pwm u8, number
            // u8, debug u8}; InputPin {pin, key u32, inverted u8, name}.
            const auto name_ptr = [&alloc_struct, &memory](const char* text) -> std::uint32_t {
                const std::size_t len = std::strlen(text) + 1;
                const std::uint32_t at2 = alloc_struct(static_cast<std::uint32_t>(len));
                if(at2 == 0) return 0;
                std::vector<std::byte> bytes(len);
                for(std::size_t i = 0; i < len; ++i) {
                    bytes[i] = static_cast<std::byte>(static_cast<unsigned char>(text[i]));
                }
                (void)memory.write(GuestPtr{at2}, bytes);
                return at2;
            };
            if(name == "gpio_pins") {
                constexpr std::uint32_t gpioc = 0x48000800;
                struct Record { std::uint32_t port; std::uint16_t mask; const char* text; std::uint8_t channel; std::uint8_t pwm; std::uint8_t number; std::uint8_t debug; };
                static const Record records[] = {
                    {gpioa, 1u << 7, "PA7", 12, 1, 2, 0},
                    {gpioa, 1u << 6, "PA6", 11, 0, 3, 0},
                    {gpioa, 1u << 4, "PA4", 9, 2, 4, 0},
                    {gpiob, 1u << 3, "PB3", 0, 0, 5, 0},
                    {gpiob, 1u << 2, "PB2", 0, 0, 6, 0},
                    {gpioc, 1u << 3, "PC3", 4, 0, 7, 0},
                    {gpioa, 1u << 14, "PA14", 0, 0, 10, 1},
                    {gpioa, 1u << 13, "PA13", 0, 0, 12, 1},
                    {gpiob, 1u << 6, "PB6", 0, 0, 13, 1},
                    {gpiob, 1u << 7, "PB7", 0, 0, 14, 1},
                    {gpioc, 1u << 1, "PC1", 2, 0, 15, 0},
                    {gpioc, 1u << 0, "PC0", 1, 0, 16, 0},
                    {gpiob, 1u << 14, "PB14", 0, 0, 17, 1},
                    {gpiob, 1u << 8, "PB8", 0, 0, 0, 1},
                    {gpiob, 1u << 9, "PB9", 0, 0, 0, 1},
                };
                constexpr std::size_t record_size = 12;
                constexpr std::size_t count = sizeof(records) / sizeof(records[0]);
                if(placement.backing_size < count * record_size) continue;
                std::vector<std::byte> table(count * record_size, std::byte{0});
                for(std::size_t i = 0; i < count; ++i) {
                    const Record& rec = records[i];
                    const std::uint32_t off = static_cast<std::uint32_t>(i * record_size);
                    const std::uint32_t pin_ptr = pin(rec.port, rec.mask);
                    const std::uint32_t text_ptr = name_ptr(rec.text);
                    for(int b = 0; b < 4; ++b) {
                        table[off + b] = static_cast<std::byte>((pin_ptr >> (8u * b)) & 0xffu);
                        table[off + 4 + b] = static_cast<std::byte>((text_ptr >> (8u * b)) & 0xffu);
                    }
                    table[off + 8] = static_cast<std::byte>(rec.channel);
                    table[off + 9] = static_cast<std::byte>(rec.pwm);
                    table[off + 10] = static_cast<std::byte>(rec.number);
                    table[off + 11] = static_cast<std::byte>(rec.debug);
                }
                (void)memory.write(at, table);
            } else {
                constexpr std::uint32_t gpioc = 0x48000800;
                constexpr std::uint32_t gpioh = 0x48001c00;
                struct Record { std::uint32_t port; std::uint16_t mask; std::uint32_t key; std::uint8_t inverted; const char* text; };
                static const Record records[] = {
                    {gpiob, 1u << 10, 0, 1, "Up"},
                    {gpioc, 1u << 6, 1, 1, "Down"},
                    {gpiob, 1u << 12, 2, 1, "Right"},
                    {gpiob, 1u << 11, 3, 1, "Left"},
                    {gpioh, 1u << 3, 4, 0, "OK"},
                    {gpioc, 1u << 13, 5, 1, "Back"},
                };
                constexpr std::size_t record_size = 16;
                constexpr std::size_t count = sizeof(records) / sizeof(records[0]);
                if(placement.backing_size < count * record_size) continue;
                std::vector<std::byte> table(count * record_size, std::byte{0});
                for(std::size_t i = 0; i < count; ++i) {
                    const Record& rec = records[i];
                    const std::size_t off = i * record_size;
                    const std::uint32_t pin_ptr = pin(rec.port, rec.mask);
                    const std::uint32_t text_ptr = name_ptr(rec.text);
                    for(int b = 0; b < 4; ++b) {
                        table[off + b] = static_cast<std::byte>((pin_ptr >> (8u * b)) & 0xffu);
                        table[off + 4 + b] = static_cast<std::byte>((rec.key >> (8u * b)) & 0xffu);
                        table[off + 12 + b] = static_cast<std::byte>((text_ptr >> (8u * b)) & 0xffu);
                    }
                    table[off + 8] = static_cast<std::byte>(rec.inverted);
                }
                (void)memory.write(at, table);
            }
        } else if(name == "gpio_pins_count" || name == "input_pins_count") {
            if(placement.backing_size < 4) continue;
            (void)w32(at, name == "gpio_pins_count" ? 15u : 6u);
        } else if(name.size() > 6 &&
                  name.rfind("FLIPPER_", 0) == 0 &&
                  name.compare(name.size() - 6, 6, "_COUNT") == 0) {
            // Firmware app-registry counts. Apps iterate `i <= count - 1` —
            // with a real zero count that loops 4G times and reads past the
            // table backing. One zeroed sentinel entry satisfies both
            // `i < count` and `i <= count-1` iteration shapes.
            if(placement.backing_size < 4) continue;
            (void)w32(at, 1u);
        } else if(name.rfind("gpio_", 0) == 0 && placement.backing_size >= 8) {
            // Imported GpioPin objects — firmware {GPIO_TypeDef* port, u16 pin}
            // written inline into the variable backing. Apps bit-bang through
            // pin->port->BSRR (+0x18) etc, so port must be the real STM32 base
            // for the MMIO model to absorb the write.
            constexpr std::uint32_t gpiod = 0x48000C00;
            constexpr std::uint32_t gpioe = 0x48001000;
            constexpr std::uint32_t gpioh = 0x48001C00;
            constexpr std::uint32_t gpioc = 0x48000800;
            static const std::pair<const char*, std::pair<std::uint32_t, std::uint16_t>> table[] = {
                {"gpio_button_up", {gpiob, 1u << 10}}, {"gpio_button_down", {gpioc, 1u << 6}},
                {"gpio_button_right", {gpiob, 1u << 12}}, {"gpio_button_left", {gpiob, 1u << 11}},
                {"gpio_button_ok", {gpioh, 1u << 3}}, {"gpio_button_back", {gpioc, 1u << 13}},
                {"gpio_swdio", {gpioa, 1u << 13}}, {"gpio_swclk", {gpioa, 1u << 14}},
                {"gpio_vibro", {gpioa, 1u << 8}}, {"gpio_ibutton", {gpiob, 1u << 14}},
                {"gpio_cc1101_g0", {gpioa, 1u << 1}}, {"gpio_rf_sw_0", {gpioc, 1u << 4}},
                {"gpio_subghz_cs", {gpiod, 1u << 0}},
                {"gpio_display_cs", {gpioc, 1u << 11}}, {"gpio_display_rst_n", {gpiob, 1u << 0}},
                {"gpio_display_di", {gpiob, 1u << 1}},
                {"gpio_sdcard_cs", {gpioc, 1u << 12}}, {"gpio_sdcard_cd", {gpioc, 1u << 10}},
                {"gpio_nfc_cs", {gpioe, 1u << 4}},
                {"gpio_spi_d_miso", {gpioc, 1u << 2}}, {"gpio_spi_d_mosi", {gpiob, 1u << 15}},
                {"gpio_spi_d_sck", {gpiod, 1u << 1}},
                {"gpio_spi_r_miso", {gpiob, 1u << 4}}, {"gpio_spi_r_mosi", {gpiob, 1u << 5}},
                {"gpio_spi_r_sck", {gpioa, 1u << 5}},
                {"gpio_nfc_irq_rfid_pull", {gpioa, 1u << 2}}, {"gpio_rfid_carrier_out", {gpiob, 1u << 13}},
                {"gpio_rfid_data_in", {gpioc, 1u << 5}}, {"gpio_rfid_carrier", {gpioa, 1u << 15}},
                {"gpio_infrared_rx", {gpioa, 1u << 0}}, {"gpio_infrared_tx", {gpiob, 1u << 9}},
                {"gpio_usart_tx", {gpiob, 1u << 6}}, {"gpio_usart_rx", {gpiob, 1u << 7}},
                {"gpio_i2c_power_sda", {gpioa, 1u << 10}}, {"gpio_i2c_power_scl", {gpioa, 1u << 9}},
                {"gpio_speaker", {gpiob, 1u << 8}}, {"gpio_periph_power", {gpioa, 1u << 3}},
                {"gpio_usb_dm", {gpioa, 1u << 11}}, {"gpio_usb_dp", {gpioa, 1u << 12}},
                {"gpio_ext_pa4", {gpioa, 1u << 4}}, {"gpio_ext_pa6", {gpioa, 1u << 6}},
                {"gpio_ext_pa7", {gpioa, 1u << 7}},
                {"gpio_ext_pb2", {gpiob, 1u << 2}}, {"gpio_ext_pb3", {gpiob, 1u << 3}},
                {"gpio_ext_pb7", {gpiob, 1u << 7}}, {"gpio_ext_pb13", {gpiob, 1u << 13}},
                {"gpio_ext_pb14", {gpiob, 1u << 14}},
                {"gpio_ext_pc0", {gpioc, 1u << 0}}, {"gpio_ext_pc1", {gpioc, 1u << 1}},
                {"gpio_ext_pc3", {gpioc, 1u << 3}}, {"gpio_ext_pc4", {gpioc, 1u << 4}},
                {"gpio_ext_pc5", {gpioc, 1u << 5}},
            };
            for(const auto& [pin_name, spec] : table) {
                if(name == pin_name) {
                    (void)w32(at, spec.first);
                    const std::vector<std::byte> pin_bytes{
                        static_cast<std::byte>(spec.second & 0xffu),
                        static_cast<std::byte>((spec.second >> 8u) & 0xffu),
                        std::byte{0}, std::byte{0}};
                    (void)memory.write(GuestPtr{at.value + 4}, pin_bytes);
                    break;
                }
            }
        }
    }
    return Result<void>::success();
}

Result<void> PeripheralService::interrupt_set_isr(ApiInvocation& invocation) {
    auto index = arg(invocation, 0);
    auto isr = arg(invocation, 1);
    auto context = arg(invocation, 2);
    if(!index || !isr || !context) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "interrupt set_isr args"));
    }
    if(index.value() < interrupts_.size()) {
        interrupts_[index.value()] = InterruptLine{isr.value(), context.value(), isr.value() != 0};
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> PeripheralService::interrupt_set_isr_ex(ApiInvocation& invocation) {
    auto index = arg(invocation, 0);
    auto isr = arg(invocation, 2);
    auto context = arg(invocation, 3);
    if(!index || !isr || !context) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "interrupt set_isr_ex args"));
    }
    if(index.value() < interrupts_.size()) {
        interrupts_[index.value()] = InterruptLine{isr.value(), context.value(), isr.value() != 0};
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> PeripheralService::interrupt_enable(ApiInvocation& invocation) {
    auto index = arg(invocation, 0);
    if(index && index.value() < interrupts_.size()) interrupts_[index.value()].enabled = true;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> PeripheralService::interrupt_disable(ApiInvocation& invocation) {
    auto index = arg(invocation, 0);
    if(index && index.value() < interrupts_.size()) interrupts_[index.value()].enabled = false;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> PeripheralService::interrupt_pending(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> PeripheralService::ll_tim_init(ApiInvocation& invocation) {
    auto tim = arg(invocation, 0);
    auto init = arg(invocation, 1);
    if(!tim || !init) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "LL_TIM_Init args"));
    }
    // LL_TIM_InitTypeDef: u16 Prescaler; u32 CounterMode; u32 Autoreload;
    // u32 ClockDivision; u32 RepetitionCounter.
    auto prescaler = invocation.memory().read_u32(GuestPtr{init.value()});
    auto autoreload = invocation.memory().read_u32(GuestPtr{init.value() + 8});
    auto repetition = invocation.memory().read_u32(GuestPtr{init.value() + 16});
    const std::uint32_t base = tim.value();
    regs_[base + tim_psc] = prescaler ? prescaler.value() & 0xffffu : 0;
    regs_[base + tim_arr] = autoreload ? autoreload.value() : 0xffffu;
    regs_[base + 0x30] = repetition ? repetition.value() : 0; // RCR
    regs_[base + tim_cnt] = 0;
    regs_[base + tim_sr] = 0;
    timers_[base] = TimerState{};
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> PeripheralService::ll_tim_oc_init(ApiInvocation& invocation) {
    auto tim = arg(invocation, 0);
    auto init = arg(invocation, 1);
    if(!tim || !init) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "LL_TIM_OC_Init args"));
    }
    auto channel = invocation.memory().read_u32(GuestPtr{init.value()});
    auto compare = invocation.memory().read_u32(GuestPtr{init.value() + 4});
    // LL_TIM_CHANNEL_CHx = x<<4
    const std::uint32_t channel_index = (channel ? channel.value() : 0) >> 4u;
    if(channel_index <= 3) {
        regs_[tim.value() + tim_rcc_ccr_first + channel_index * 4] = compare ? compare.value() : 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> PeripheralService::power_get_info(ApiInvocation& invocation) {
    auto out = arg(invocation, 0);
    auto power = arg(invocation, 1);
    if(!out || !power) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "power_get_info args"));
    }
    // PowerInfo layout: 4 bools, 6 floats, 2 u32, 2 floats, 2 u8 (48 bytes).
    // NullHardware: healthy charged battery, not charging, no OTG.
    auto& memory = invocation.memory();
    std::array<std::byte, 4> flag_bytes{
        std::byte{1}, std::byte{0}, std::byte{0}, std::byte{0}};
    (void)memory.write(GuestPtr{power.value()}, flag_bytes);
    const float floats[] = {0.0f, 0.0f, 4.2f, 0.0f, 3.9f, 0.0f};
    for(std::size_t i = 0; i < 6; ++i) {
        std::uint32_t raw = 0;
        static_assert(sizeof(float) == 4);
        std::memcpy(&raw, &floats[i], 4);
        (void)memory.write_u32(GuestPtr{power.value() + 4 + static_cast<std::uint32_t>(i * 4)}, raw);
    }
    (void)memory.write_u32(GuestPtr{power.value() + 28}, 2100);
    (void)memory.write_u32(GuestPtr{power.value() + 32}, 2100);
    std::uint32_t raw = 0;
    float temp = 25.0f;
    std::memcpy(&raw, &temp, 4);
    (void)memory.write_u32(GuestPtr{power.value() + 36}, raw);
    (void)memory.write_u32(GuestPtr{power.value() + 40}, raw);
    (void)memory.write(GuestPtr{power.value() + 44}, std::array<std::byte, 2>{std::byte{100}, std::byte{100}});
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> PeripheralService::version_uid(ApiInvocation& invocation) {
    // Firmware truth: returns `const uint8_t*` to the chip-unique 96-bit id —
    // callers memcpy straight from the result, so it must be a real backing
    // pointer, not an out-param write (dstar_hotspot null-deref crash).
    if(version_uid_ptr_.value == 0) {
        auto allocation = heap_->allocate(12, 4);
        if(!allocation) {
            invocation.set_result_u32(0);
            return Result<void>::success();
        }
        version_uid_ptr_ = allocation.value();
        // WB55 UID is 96 bits; a stable synthetic id is enough for display apps.
        const std::array<std::byte, 12> uid{
            std::byte{0x4E}, std::byte{0x41}, std::byte{0x52}, std::byte{0x56},
            std::byte{0x41}, std::byte{0x4C}, std::byte{0x00}, std::byte{0x01},
            std::byte{0x02}, std::byte{0x03}, std::byte{0x04}, std::byte{0x05}};
        (void)invocation.memory().write(version_uid_ptr_, uid);
    }
    invocation.set_result_u32(version_uid_ptr_.value);
    return Result<void>::success();
}

Result<void> PeripheralService::version_uid_size(ApiInvocation& invocation) {
    // WB55 chip-unique id is 96 bits.
    invocation.set_result_u32(12);
    return Result<void>::success();
}

Result<void> PeripheralService::version_get_ble_mac(ApiInvocation& invocation) {
    // Returns `const uint8_t*` to the device BLE MAC on newer firmware —
    // callers dereference the result directly.
    if(ble_mac_ptr_.value == 0) {
        auto allocation = heap_->allocate(8, 4);
        if(!allocation) {
            invocation.set_result_u32(0);
            return Result<void>::success();
        }
        ble_mac_ptr_ = allocation.value();
        const std::array<std::byte, 6> mac{
            std::byte{0x80}, std::byte{0xE1}, std::byte{0x26},
            std::byte{0xAA}, std::byte{0xBB}, std::byte{0xCC}};
        (void)invocation.memory().write(ble_mac_ptr_, mac);
    }
    invocation.set_result_u32(ble_mac_ptr_.value);
    return Result<void>::success();
}

Result<void> PeripheralService::ble_glue_get_c2_info(ApiInvocation& invocation) {
    // Firmware returns const BleGlueC2Info* — callers read stack/FUS version
    // fields off it directly. Layout (ble_glue.h): 10 u8 version/memory
    // fields, u8 StackType, char StackTypeString[20], 6 u8 FUS fields.
    if(ble_c2_info_ptr_.value == 0) {
        auto allocation = heap_->allocate(0x30, 4);
        if(!allocation) {
            invocation.set_result_u32(0);
            return Result<void>::success();
        }
        ble_c2_info_ptr_ = allocation.value();
        std::vector<std::byte> body(0x30, std::byte{0});
        body[0] = std::byte{1}; // VersionMajor
        body[1] = std::byte{4}; // VersionMinor
        const char* stack = "Narval BLE";
        for(std::size_t i = 0; i < 10; ++i) {
            body[11 + i] = static_cast<std::byte>(stack[i]);
        }
        (void)invocation.memory().write(ble_c2_info_ptr_, body);
    }
    invocation.set_result_u32(ble_c2_info_ptr_.value);
    return Result<void>::success();
}

Result<void> PeripheralService::version_get_device_name(ApiInvocation& invocation) {
    const char* name = "Narval";
    if(std::strstr(invocation.placement().name.c_str(), "model_name")) name = "Flipper Zero";
    invocation.set_result_u32(guest_cstring(invocation.memory(), name).value);
    return Result<void>::success();
}

Result<void> PeripheralService::cortex_timer_is_expired(ApiInvocation& invocation) {
    // Firmware passes FuriHalCortexTimer {start, value} BY VALUE: start in
    // r0, value in r1 per AAPCS. Expired when the cycle counter elapsed past
    // the timeout window — wrap-safe unsigned compare exactly like firmware.
    auto start = arg(invocation, 0);
    auto period = arg(invocation, 1);
    if(!start || !period) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "cortex timer args"));
    }
    const std::uint32_t now = static_cast<std::uint32_t>(static_cast<std::uint64_t>(time_ms_) * 64000);
    const bool expired = !((now - start.value()) < period.value());
    invocation.set_result_u32(expired ? 1 : 0);
    return Result<void>::success();
}

Result<void> PeripheralService::cortex_timer_get(ApiInvocation& invocation) {
    // Returns the timer struct BY VALUE in r0:r1 — start cycle count low,
    // timeout window high, matching the AAPCS small-struct convention.
    auto timeout_us = arg(invocation, 0);
    if(!timeout_us) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "cortex timer get args"));
    }
    const std::uint32_t now = static_cast<std::uint32_t>(static_cast<std::uint64_t>(time_ms_) * 64000);
    const std::uint64_t value = static_cast<std::uint64_t>(timeout_us.value()) * 64u;
    invocation.set_result_u64(now | (value << 32u));
    return Result<void>::success();
}

Result<void> PeripheralService::serial_dma_rx(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> PeripheralService::cdc_receive(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> PeripheralService::region_get(ApiInvocation& invocation) {
    // Materialized firmware-shaped FuriHalRegion (EU/RU constants verbatim
    // from furi_hal_region.c): country_code[4] @0, bands_count u16 @4,
    // bands[] @8 with 12-byte stride {start u32, end u32, power_limit i8,
    // duty_cycle u8, pad2}. Provisioned-hardware semantics: a real device
    // always has region data, so guests never see the NULL error path.
    if(region_backing_.value == 0) {
        auto allocation = heap_->allocate(8 + 24, 4);
        if(!allocation) {
            invocation.set_result_u32(0);
            return Result<void>::success();
        }
        std::vector<std::byte> bytes(8 + 24, std::byte{0});
        auto put32 = [&](std::size_t off, std::uint32_t value) {
            for(int b = 0; b < 4; ++b) {
                bytes[off + b] = static_cast<std::byte>((value >> (b * 8)) & 0xff);
            }
        };
        bytes[0] = std::byte{'E'};
        bytes[1] = std::byte{'U'};
        bytes[4] = std::byte{2}; // bands_count u16
        put32(8, 433050000);
        put32(12, 434790000);
        bytes[16] = std::byte{12};
        bytes[17] = std::byte{50};
        put32(20, 868150000);
        put32(24, 868550000);
        bytes[28] = std::byte{12};
        bytes[29] = std::byte{50};
        (void)invocation.memory().write(allocation.value(), bytes);
        region_backing_ = allocation.value();
    }
    invocation.set_result_u32(region_backing_.value);
    return Result<void>::success();
}

Result<void> PeripheralService::region_get_band(ApiInvocation& invocation) {
    auto index = arg(invocation, 0);
    if(region_backing_.value == 0) {
        // Force materialization through the same path.
        ApiInvocation probe = invocation;
        (void)region_get(probe);
    }
    if(region_backing_.value == 0 || !index || index.value() >= 2) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    invocation.set_result_u32(region_backing_.value + 8 + index.value() * 12);
    return Result<void>::success();
}

Result<void> PeripheralService::nfc_wait_event(ApiInvocation& invocation) {
    // Empty-air contract: no rf events ever fire, so the wait always runs to
    // its timeout and reports FuriHalNfcEventTimeout (1U << 11). The block is
    // a real virtual-time suspension — polling loops keep hardware pacing
    // instead of spinning hot.
    auto timeout = arg(invocation, 0);
    if(!timeout) return Result<void>::failure(timeout.error());
    if(timeout.value() == 0) {
        invocation.set_result_u32(1u << 11);
        return Result<void>::success();
    }
    WaitDescriptor wait;
    wait.reason = WaitReason::Delay;
    wait.wake_tick = time_ms_ + timeout.value();
    invocation.request_block(wait, 1u << 11);
    return Result<void>::success();
}

Result<void> PeripheralService::hid_state(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> PeripheralService::adc_convert_to_voltage(ApiInvocation& invocation) {
    auto raw = arg(invocation, 1);
    const float volts = ((raw ? raw.value() : 0) / 4095.0f) * 4.2f;
    std::uint32_t bits = 0;
    std::memcpy(&bits, &volts, 4);
    invocation.set_result_u32(bits);
    return Result<void>::success();
}

Result<void> PeripheralService::resources_ext_pin_number(ApiInvocation& invocation) {
    auto pin = arg(invocation, 0);
    if(!pin || pin.value() == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto port = invocation.memory().read_u32(GuestPtr{pin.value()});
    auto mask = invocation.memory().read_u32(GuestPtr{pin.value() + 4});
    if(!port || !mask) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    unsigned number = 0;
    for(std::uint32_t m = mask.value(); m > 1; m >>= 1) ++number;
    invocation.set_result_u32(static_cast<std::uint32_t>(number));
    return Result<void>::success();
}

Result<void> PeripheralService::cortex_instructions_per_microsecond(ApiInvocation& invocation) {
    // SystemCoreClock / 1000000 on the STM32WB55 at full speed: 64 cycles.
    invocation.set_result_u32(64);
    return Result<void>::success();
}

Result<void> PeripheralService::power_float_result(ApiInvocation& invocation) {
    // furi_hal_power_get_usb_voltage / battery_voltage / current: report a
    // charged battery, no usb power drawn.
    const char* name = invocation.placement().name.c_str();
    float value = 3.9f;
    if(std::strstr(name, "usb")) value = 0.0f;
    else if(std::strstr(name, "current")) value = 0.0f;
    else if(std::strstr(name, "temperature")) value = 25.0f;
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, 4);
    invocation.set_result_u32(bits);
    return Result<void>::success();
}

Result<void> PeripheralService::register_handlers(ApiDispatcher& dispatcher) {
    const std::pair<const char*, Handler> handlers[] = {
        {"furi_hal_interrupt_init", &PeripheralService::return_zero},
        {"furi_hal_interrupt_set_isr", &PeripheralService::interrupt_set_isr},
        {"furi_hal_interrupt_set_isr_ex", &PeripheralService::interrupt_set_isr_ex},
        {"furi_hal_interrupt_enable", &PeripheralService::interrupt_enable},
        {"furi_hal_interrupt_disable", &PeripheralService::interrupt_disable},
        {"furi_hal_interrupt_clear_pending", &PeripheralService::interrupt_pending},
        {"furi_hal_interrupt_get_pending", &PeripheralService::interrupt_pending},
        {"furi_hal_interrupt_set_pending", &PeripheralService::interrupt_pending},
        {"LL_TIM_Init", &PeripheralService::ll_tim_init},
        {"LL_TIM_OC_Init", &PeripheralService::ll_tim_oc_init},
        {"LL_TIM_DeInit", &PeripheralService::return_zero},
        {"LL_DMA_Init", &PeripheralService::return_zero},
        {"LL_DMA_DeInit", &PeripheralService::return_zero},
        {"LL_GPIO_Init", &PeripheralService::return_zero},
        {"LL_USART_Init", &PeripheralService::return_zero},
        {"LL_SPI_Init", &PeripheralService::return_zero},
        {"furi_hal_i2c_acquire", &PeripheralService::return_one},
        {"furi_hal_i2c_release", &PeripheralService::return_zero},
        {"furi_hal_i2c_is_device_ready", &PeripheralService::return_one},
        {"furi_hal_i2c_tx", &PeripheralService::return_zero},
        {"furi_hal_i2c_rx", &PeripheralService::return_zero},
        {"furi_hal_i2c_trx", &PeripheralService::return_zero},
        {"furi_hal_i2c_tx_ext", &PeripheralService::return_zero},
        {"furi_hal_i2c_rx_ext", &PeripheralService::return_zero},
        {"furi_hal_i2c_read_reg_8", &PeripheralService::return_zero},
        {"furi_hal_i2c_write_reg_8", &PeripheralService::return_zero},
        {"furi_hal_i2c_read_reg_16", &PeripheralService::return_zero},
        {"furi_hal_i2c_write_reg_16", &PeripheralService::return_zero},
        {"furi_hal_i2c_read_mem", &PeripheralService::return_zero},
        {"furi_hal_i2c_write_mem", &PeripheralService::return_zero},
        {"furi_hal_i2c_handle_external", &PeripheralService::return_zero},
        {"furi_hal_i2c_handle_power", &PeripheralService::return_zero},
        {"furi_hal_spi_bus_handle_init", &PeripheralService::return_zero},
        {"furi_hal_spi_bus_handle_deinit", &PeripheralService::return_zero},
        {"furi_hal_spi_bus_init", &PeripheralService::return_zero},
        {"furi_hal_spi_bus_deinit", &PeripheralService::return_zero},
        {"furi_hal_spi_bus_tx", &PeripheralService::return_one},
        {"furi_hal_spi_bus_rx", &PeripheralService::return_zero},
        {"furi_hal_spi_bus_trx", &PeripheralService::return_one},
        {"furi_hal_spi_bus_r", &PeripheralService::return_zero},
        {"furi_hal_spi_bus_trx_dma", &PeripheralService::return_zero},
        {"furi_hal_bus_is_enabled", &PeripheralService::return_zero},
        {"furi_hal_bus_reset", &PeripheralService::return_zero},
        {"furi_hal_serial_enable_direction", &PeripheralService::return_zero},
        {"furi_hal_serial_disable_direction", &PeripheralService::return_zero},
        {"furi_hal_serial_control_is_busy", &PeripheralService::return_zero},
        {"furi_hal_serial_set_br", &PeripheralService::return_zero},
        {"furi_hal_serial_is_baud_rate_supported", &PeripheralService::return_one},
        {"furi_hal_serial_configure_framing", &PeripheralService::return_zero},
        {"furi_hal_serial_async_rx_available", &PeripheralService::return_zero},
        {"furi_hal_serial_dma_rx_start", &PeripheralService::return_zero},
        {"furi_hal_serial_dma_rx", &PeripheralService::serial_dma_rx},
        {"furi_hal_serial_dma_rx_stop", &PeripheralService::return_zero},
        {"furi_hal_serial_suspend", &PeripheralService::return_zero},
        {"furi_hal_serial_resume", &PeripheralService::return_zero},
        {"furi_hal_serial_rx", &PeripheralService::return_zero},
        {"furi_hal_serial_rx_wait_complete", &PeripheralService::return_zero},
        {"furi_hal_gpio_init_ex", &PeripheralService::return_zero},
        {"furi_hal_gpio_add_int_callback", &PeripheralService::return_zero},
        {"furi_hal_gpio_enable_int_callback", &PeripheralService::return_zero},
        {"furi_hal_gpio_disable_int_callback", &PeripheralService::return_zero},
        {"furi_hal_gpio_remove_int_callback", &PeripheralService::return_zero},
        {"furi_hal_power_enable_external_3_3v", &PeripheralService::return_zero},
        {"furi_hal_power_disable_external_3_3v", &PeripheralService::return_zero},
        {"furi_hal_power_is_charging", &PeripheralService::return_zero},
        {"furi_hal_power_is_charging_done", &PeripheralService::return_zero},
        {"furi_hal_power_get_pct", &PeripheralService::return_one},
        {"furi_hal_power_get_battery_voltage", &PeripheralService::power_float_result},
        {"furi_hal_power_get_battery_current", &PeripheralService::power_float_result},
        {"furi_hal_power_get_battery_temperature", &PeripheralService::power_float_result},
        {"furi_hal_power_get_usb_voltage", &PeripheralService::power_float_result},
        {"furi_hal_power_get_battery_remaining_capacity", &PeripheralService::return_one},
        {"furi_hal_power_get_battery_full_capacity", &PeripheralService::return_one},
        {"furi_hal_power_check_otg_fault", &PeripheralService::return_zero},
        {"furi_hal_power_check_otg_status", &PeripheralService::return_zero},
        {"furi_hal_power_insomnia_enter", &PeripheralService::return_zero},
        {"furi_hal_power_insomnia_exit", &PeripheralService::return_zero},
        {"furi_hal_power_off", &PeripheralService::return_zero},
        {"furi_hal_power_reset", &PeripheralService::return_zero},
        {"power_get_info", &PeripheralService::power_get_info},
        {"power_enable_otg", &PeripheralService::return_zero},
        {"power_disable_otg", &PeripheralService::return_zero},
        {"power_is_otg_enabled", &PeripheralService::return_zero},
        {"power_is_battery_healthy", &PeripheralService::return_one},
        {"power_enable_low_battery_level_notification", &PeripheralService::return_zero},
        {"power_debug_get", &PeripheralService::return_zero},
        {"power_off", &PeripheralService::return_zero},
        {"power_reboot", &PeripheralService::return_zero},
        {"power_shutdown", &PeripheralService::return_zero},
        {"power_get_battery_voltage", &PeripheralService::power_float_result},
        {"power_get_battery_current", &PeripheralService::power_float_result},
        {"power_get_battery_temperature", &PeripheralService::power_float_result},
        {"furi_hal_adc_acquire", &PeripheralService::return_zero},
        {"furi_hal_adc_release", &PeripheralService::return_zero},
        {"furi_hal_adc_init", &PeripheralService::return_zero},
        {"furi_hal_adc_configure", &PeripheralService::return_zero},
        {"furi_hal_adc_configure_ex", &PeripheralService::return_zero},
        {"furi_hal_adc_read", &PeripheralService::return_one},
        {"furi_hal_adc_read_ex", &PeripheralService::return_one},
        {"furi_hal_adc_convert_to_voltage", &PeripheralService::adc_convert_to_voltage},
        {"furi_hal_adc_convert_temp", &PeripheralService::power_float_result},
        {"furi_hal_pwm_start", &PeripheralService::return_zero},
        {"furi_hal_pwm_stop", &PeripheralService::return_zero},
        {"furi_hal_pwm_set_params", &PeripheralService::return_zero},
        {"furi_hal_pwm_is_running", &PeripheralService::return_one},
        {"furi_hal_random_init", &PeripheralService::return_zero},
        {"furi_hal_version_get_ble_mac", &PeripheralService::version_get_ble_mac},
        {"ble_glue_get_c2_info", &PeripheralService::ble_glue_get_c2_info},
        {"ble_glue_get_c2_status", &PeripheralService::return_zero},
        {"ble_glue_get_hardfault_info", &PeripheralService::return_zero},
        {"ble_glue_wait_for_c2_start", &PeripheralService::return_one},
        {"furi_hal_version_get_ble_local_device_name_ptr", &PeripheralService::version_get_device_name},
        {"furi_hal_version_get_device_name_ptr", &PeripheralService::version_get_device_name},
        {"furi_hal_version_uid", &PeripheralService::version_uid},
        {"furi_hal_version_uid_size", &PeripheralService::version_uid_size},
        {"furi_hal_version_get_hw_color", &PeripheralService::return_zero},
        {"furi_hal_version_get_hw_target", &PeripheralService::return_one},
        {"furi_hal_version_get_hw_version", &PeripheralService::return_one},
        {"furi_hal_version_get_hw_body", &PeripheralService::return_one},
        {"furi_hal_version_get_hw_connect", &PeripheralService::return_one},
        {"furi_hal_version_get_hw_region", &PeripheralService::return_one},
        {"furi_hal_version_get_hw_display", &PeripheralService::return_one},
        {"furi_hal_version_get_hw_timestamp", &PeripheralService::return_zero},
        {"furi_hal_version_get_model_name", &PeripheralService::version_get_device_name},
        {"furi_hal_version_get_model_code", &PeripheralService::version_get_device_name},
        {"furi_hal_version_get_hw_region_name", &PeripheralService::version_get_device_name},
        {"furi_hal_version_get_mic_id", &PeripheralService::version_get_device_name},
        {"furi_hal_version_get_ncc_id", &PeripheralService::version_get_device_name},
        {"furi_hal_version_get_fcc_id", &PeripheralService::version_get_device_name},
        {"furi_hal_version_get_ic_id", &PeripheralService::version_get_device_name},
        {"furi_hal_version_get_srrc_id", &PeripheralService::version_get_device_name},
        {"furi_hal_cortex_instructions_per_microsecond", &PeripheralService::cortex_instructions_per_microsecond},
        {"furi_hal_cortex_timer_get", &PeripheralService::cortex_timer_get},
        {"furi_hal_cortex_timer_wait", &PeripheralService::return_zero},
        {"furi_hal_cortex_timer_is_expired", &PeripheralService::cortex_timer_is_expired},
        {"furi_hal_cortex_delay_us", &PeripheralService::return_zero},
        {"furi_hal_region_is_frequency_allowed", &PeripheralService::return_one},
        {"furi_hal_region_get", &PeripheralService::region_get},
        {"furi_hal_region_is_provisioned", &PeripheralService::return_one},
        {"furi_hal_region_get_band", &PeripheralService::region_get_band},
        {"furi_hal_region_set", &PeripheralService::return_zero},
        {"furi_hal_region_get_name", &PeripheralService::region_get},
        {"furi_hal_crypto_enclave_load_key", &PeripheralService::return_zero},
        {"furi_hal_crypto_enclave_unload_key", &PeripheralService::return_zero},
        {"furi_hal_crypto_enclave_ensure_key", &PeripheralService::return_zero},
        {"furi_hal_crypto_enclave_verify", &PeripheralService::return_zero},
        {"furi_hal_crypto_load_key", &PeripheralService::return_zero},
        {"furi_hal_crypto_unload_key", &PeripheralService::return_zero},
        {"furi_hal_crypto_encrypt", &PeripheralService::return_zero},
        {"furi_hal_crypto_decrypt", &PeripheralService::return_zero},
        {"furi_hal_crypto_gcm_encrypt_and_tag", &PeripheralService::return_zero},
        {"furi_hal_crypto_gcm_decrypt_and_verify", &PeripheralService::return_zero},
        {"furi_hal_sd_init", &PeripheralService::return_zero},
        {"furi_hal_sd_is_present", &PeripheralService::return_one},
        {"furi_hal_sd_info", &PeripheralService::return_zero},
        {"furi_hal_sd_read_blocks", &PeripheralService::return_zero},
        {"furi_hal_sd_write_blocks", &PeripheralService::return_zero},
        {"furi_hal_sd_presence_init", &PeripheralService::return_zero},
        {"furi_hal_rfid_tim_read_start", &PeripheralService::return_zero},
        {"furi_hal_rfid_tim_read_stop", &PeripheralService::return_zero},
        {"furi_hal_rfid_tim_read_capture_start", &PeripheralService::return_zero},
        {"furi_hal_rfid_tim_read_capture_stop", &PeripheralService::return_zero},
        {"furi_hal_rfid_tim_read_pause", &PeripheralService::return_zero},
        {"furi_hal_rfid_tim_read_continue", &PeripheralService::return_zero},
        {"furi_hal_rfid_tim_emulate_dma_start", &PeripheralService::return_zero},
        {"furi_hal_rfid_tim_emulate_dma_stop", &PeripheralService::return_zero},
        {"furi_hal_rfid_pins_reset", &PeripheralService::return_zero},
        {"furi_hal_rfid_field_detect_start", &PeripheralService::return_zero},
        {"furi_hal_rfid_field_detect_stop", &PeripheralService::return_zero},
        {"furi_hal_rfid_field_is_present", &PeripheralService::return_zero},
        {"furi_hal_nfc_acquire", &PeripheralService::return_zero},
        {"furi_hal_nfc_release", &PeripheralService::return_zero},
        {"furi_hal_nfc_field_detect_start", &PeripheralService::return_zero},
        {"furi_hal_nfc_field_detect_stop", &PeripheralService::return_zero},
        {"furi_hal_nfc_field_is_present", &PeripheralService::return_zero},
        {"furi_hal_nfc_is_hal_ready", &PeripheralService::return_zero},
        {"furi_hal_nfc_low_power_mode_start", &PeripheralService::return_zero},
        {"furi_hal_nfc_low_power_mode_stop", &PeripheralService::return_zero},
        {"furi_hal_nfc_abort", &PeripheralService::return_zero},
        {"furi_hal_nfc_reset_mode", &PeripheralService::return_zero},
        {"furi_hal_nfc_poller_field_on", &PeripheralService::return_zero},
        // Firmware error-enum contract: 0 == FuriHalNfcErrorNone means success.
        // Hardware-present-idle backend: chip operations succeed, no card/field
        // events ever occur. (Inverted returns here show up as deliberate
        // app-side error screens, e.g. nfc "Error: NFC Chip Failed".)
        {"furi_hal_nfc_event_start", &PeripheralService::return_zero},
        {"furi_hal_nfc_event_stop", &PeripheralService::return_zero},
        {"furi_hal_nfc_felica_listener_set_sensf_res_data", &PeripheralService::return_zero},
        {"furi_hal_nfc_init", &PeripheralService::return_zero},
        {"furi_hal_nfc_iso14443a_listener_set_col_res_data", &PeripheralService::return_zero},
        {"furi_hal_nfc_iso14443a_listener_tx_custom_parity", &PeripheralService::return_zero},
        {"furi_hal_nfc_iso14443a_poller_trx_short_frame", &PeripheralService::return_zero},
        {"furi_hal_nfc_iso14443a_poller_tx_custom_parity", &PeripheralService::return_zero},
        {"furi_hal_nfc_iso14443a_rx_sdd_frame", &PeripheralService::return_zero},
        {"furi_hal_nfc_iso14443a_tx_sdd_frame", &PeripheralService::return_zero},
        {"furi_hal_nfc_iso15693_listener_tx_sof", &PeripheralService::return_zero},
        {"furi_hal_nfc_listener_enable_rx", &PeripheralService::return_zero},
        {"furi_hal_nfc_listener_idle", &PeripheralService::return_zero},
        {"furi_hal_nfc_listener_rx", &PeripheralService::return_zero},
        {"furi_hal_nfc_listener_sleep", &PeripheralService::return_zero},
        {"furi_hal_nfc_listener_tx", &PeripheralService::return_zero},
        {"furi_hal_nfc_listener_wait_event", &PeripheralService::nfc_wait_event},
        {"furi_hal_nfc_poller_rx", &PeripheralService::return_zero},
        {"furi_hal_nfc_poller_tx", &PeripheralService::return_zero},
        {"furi_hal_nfc_poller_wait_event", &PeripheralService::nfc_wait_event},
        {"furi_hal_nfc_set_mode", &PeripheralService::return_zero},
        {"furi_hal_nfc_timer_block_tx_is_running", &PeripheralService::return_zero},
        {"furi_hal_nfc_timer_block_tx_start", &PeripheralService::return_zero},
        {"furi_hal_nfc_timer_block_tx_start_us", &PeripheralService::return_zero},
        {"furi_hal_nfc_timer_block_tx_stop", &PeripheralService::return_zero},
        {"furi_hal_nfc_timer_fwt_start", &PeripheralService::return_zero},
        {"furi_hal_nfc_timer_fwt_stop", &PeripheralService::return_zero},
        {"furi_hal_nfc_trx_reset", &PeripheralService::return_zero},
        {"furi_hal_hid_kb_press", &PeripheralService::return_one},
        {"furi_hal_hid_kb_release", &PeripheralService::return_one},
        {"furi_hal_hid_kb_release_all", &PeripheralService::return_one},
        {"furi_hal_hid_is_connected", &PeripheralService::return_zero},
        {"furi_hal_hid_mouse_press", &PeripheralService::return_one},
        {"furi_hal_hid_mouse_release", &PeripheralService::return_one},
        {"furi_hal_hid_mouse_move", &PeripheralService::return_one},
        {"furi_hal_hid_mouse_scroll", &PeripheralService::return_one},
        {"furi_hal_hid_consumer_key_press", &PeripheralService::return_one},
        {"furi_hal_hid_consumer_key_release", &PeripheralService::return_one},
        {"furi_hal_hid_consumer_key_release_all", &PeripheralService::return_one},
        {"furi_hal_hid_get_led_state", &PeripheralService::hid_state},
        {"furi_hal_hid_set_state_callback", &PeripheralService::return_zero},
        {"furi_hal_hid_u2f_set_callback", &PeripheralService::return_zero},
        {"furi_hal_hid_u2f_get_request", &PeripheralService::return_zero},
        {"furi_hal_hid_u2f_send_response", &PeripheralService::return_zero},
        {"furi_hal_hid_u2f_is_connected", &PeripheralService::hid_state},
        {"furi_hal_cdc_receive", &PeripheralService::cdc_receive},
        {"furi_hal_cdc_send", &PeripheralService::return_zero},
        {"furi_hal_cdc_set_callbacks", &PeripheralService::return_zero},
        {"furi_hal_cdc_get_ctrl_line_state", &PeripheralService::return_zero},
        {"furi_hal_cdc_get_port_settings", &PeripheralService::return_zero},
        {"furi_hal_rtc_set_datetime", &PeripheralService::return_zero},
        {"furi_hal_rtc_set_flag", &PeripheralService::return_zero},
        {"furi_hal_rtc_reset_flag", &PeripheralService::return_zero},
        {"furi_hal_rtc_get_log_level", &PeripheralService::return_zero},
        {"furi_hal_rtc_set_log_level", &PeripheralService::return_zero},
        {"furi_hal_rtc_get_log_device", &PeripheralService::return_zero},
        {"furi_hal_rtc_set_log_device", &PeripheralService::return_zero},
        {"furi_hal_rtc_get_log_baud_rate", &PeripheralService::return_one},
        {"furi_hal_rtc_set_log_baud_rate", &PeripheralService::return_zero},
        {"furi_hal_rtc_get_heap_track_mode", &PeripheralService::return_zero},
        {"furi_hal_rtc_set_heap_track_mode", &PeripheralService::return_zero},
        {"furi_hal_rtc_get_locale_units", &PeripheralService::return_zero},
        {"furi_hal_rtc_get_locale_timeformat", &PeripheralService::return_zero},
        {"furi_hal_rtc_get_alarm", &PeripheralService::return_zero},
        {"furi_hal_rtc_set_alarm", &PeripheralService::return_zero},
        {"furi_hal_rtc_reset_registers", &PeripheralService::return_zero},
        {"furi_hal_light_blink_start", &PeripheralService::return_zero},
        {"furi_hal_light_blink_stop", &PeripheralService::return_zero},
        {"furi_hal_light_blink_set_color", &PeripheralService::return_zero},
        {"furi_hal_light_sequence", &PeripheralService::return_zero},
        {"furi_hal_debug_enable", &PeripheralService::return_zero},
        {"furi_hal_debug_disable", &PeripheralService::return_zero},
        {"furi_hal_clock_mco_enable", &PeripheralService::return_zero},
        {"furi_hal_clock_mco_disable", &PeripheralService::return_zero},
        {"furi_hal_flash_get_free_start_address", &PeripheralService::return_zero},
        {"furi_hal_flash_get_free_end_address", &PeripheralService::return_zero},
        {"furi_hal_resources_get_ext_pin_number", &PeripheralService::resources_ext_pin_number},
        {"furi_hal_resources_pin_by_number", &PeripheralService::return_zero},
        {"furi_hal_ibutton_pin_write", &PeripheralService::return_zero},
        {"furi_hal_ibutton_pin_configure", &PeripheralService::return_zero},
        {"furi_hal_speaker_set_volume", &PeripheralService::return_zero},
        {"furi_hal_info_get_api_version", &PeripheralService::return_zero},
        {"furi_hal_subghz_rx_pipe_not_empty", &PeripheralService::return_zero},
        {"furi_hal_subghz_check_tx", &PeripheralService::return_zero},
        {"furi_hal_subghz_get_extended_range", &PeripheralService::return_zero},
        {"furi_hal_subghz_get_bypass_region", &PeripheralService::return_zero},
        {"furi_hal_subghz_set_async_mirror_pin", &PeripheralService::return_zero},
        {"furi_hal_subghz_load_registers", &PeripheralService::return_zero},
        {"furi_hal_subghz_set_path", &PeripheralService::return_zero},
        {"furi_hal_subghz_get_data_gpio", &PeripheralService::return_zero},
        {"furi_hal_subghz_get_rolling_counter_mult", &PeripheralService::return_zero},
        {"furi_hal_subghz_set_rolling_counter_mult", &PeripheralService::return_zero},
        {"furi_hal_subghz_flush_tx", &PeripheralService::return_zero},
        {"furi_hal_subghz_shutdown", &PeripheralService::return_zero},
        {"loader_is_locked", &PeripheralService::return_zero},
        {"loader_get_application_name", &PeripheralService::return_zero},
        // Launcher surface: narval runs one app per session and cannot chain,
        // but the firmware-success shape is what chaining apps expect before
        // they exit themselves — accepting silently is the correct-empty
        // backend, refusing would wedge apps into error paths for a flow the
        // host shell (library screen) owns anyway.
        {"loader_start", &PeripheralService::return_zero},
        {"loader_enqueue_launch", &PeripheralService::return_zero},
        {"loader_clear_launch_queue", &PeripheralService::return_zero},
        {"loader_lock", &PeripheralService::return_one},
        {"loader_show_menu", &PeripheralService::return_zero},
        {"loader_signal", &PeripheralService::return_zero},
        {"loader_get_application_launch_path", &PeripheralService::return_zero},
        {"loader_get_pubsub", &PeripheralService::return_zero},
        {"furi_hal_usb_reinit", &PeripheralService::return_zero},
        {"furi_hal_usb_is_locked", &PeripheralService::return_zero},
        {"furi_hal_bt_is_active", &PeripheralService::return_zero},
        {"furi_hal_bt_is_alive", &PeripheralService::return_zero},
        // GATT is genuinely supported: the whole gatt hle registration layer
        // in bt_service materializes real services in the android peripheral.
        // Apps gate their settings ui on this (bt_settings adds its item
        // list only when gatt/gap exists), so zero here froze the feature.
        {"furi_hal_bt_is_gatt_gap_supported", &PeripheralService::return_one},
        {"furi_hal_bt_is_testing_supported", &PeripheralService::return_zero},
        {"furi_hal_bt_reinit", &PeripheralService::return_zero},
        {"furi_hal_bt_ensure_c2_mode", &PeripheralService::return_zero},
        {"furi_hal_bt_start_rx", &PeripheralService::return_zero},
        {"furi_hal_bt_stop_rx", &PeripheralService::return_zero},
        {"furi_hal_bt_get_rssi", &PeripheralService::return_zero},
        {"furi_hal_bt_get_radio_stack", &PeripheralService::return_zero},
        {"furi_hal_bt_start_packet_rx", &PeripheralService::return_zero},
        {"furi_hal_bt_stop_packet_test", &PeripheralService::return_zero},
        {"furi_hal_bt_extra_beacon_set_config", &PeripheralService::return_one},
        {"furi_hal_bt_extra_beacon_set_data", &PeripheralService::return_one},
        {"furi_hal_bt_extra_beacon_get_config", &PeripheralService::return_zero},
        {"furi_hal_bt_extra_beacon_get_data", &PeripheralService::return_zero},
        {"furi_hal_bt_extra_beacon_is_active", &PeripheralService::return_zero},
        {"furi_hal_subghz_reset", &PeripheralService::return_zero},
        {"furi_hal_subghz_rx", &PeripheralService::return_zero},
        {"furi_hal_subghz_tx", &PeripheralService::return_zero},
        {"furi_hal_subghz_idle", &PeripheralService::return_zero},
        {"furi_hal_subghz_sleep", &PeripheralService::return_zero},
        {"furi_hal_subghz_is_frequency_valid", &PeripheralService::return_one},
        {"furi_hal_subghz_is_tx_allowed", &PeripheralService::return_one},
        {"subghz_tx_rx_worker_alloc", &PeripheralService::generic_alloc},
        {"subghz_tx_rx_worker_free", &PeripheralService::generic_free},
        {"subghz_tx_rx_worker_start", &PeripheralService::return_zero},
        {"subghz_tx_rx_worker_stop", &PeripheralService::return_zero},
        {"subghz_tx_rx_worker_write", &PeripheralService::return_zero},
        {"subghz_tx_rx_worker_read", &PeripheralService::return_zero},
        {"subghz_tx_rx_worker_is_running", &PeripheralService::return_zero},
        {"subghz_tx_rx_worker_set_callback_have_read", &PeripheralService::return_zero},
        {"subghz_devices_is_connect", &PeripheralService::return_zero},
        {"subghz_devices_set_async_mirror_pin", &PeripheralService::return_zero},
        {"subghz_setting_alloc", &PeripheralService::generic_alloc},
        {"subghz_setting_free", &PeripheralService::generic_free},
        {"subghz_setting_load", &PeripheralService::return_one},
        {"subghz_setting_get_default_frequency", &PeripheralService::default_subghz_frequency},
        {"subghz_setting_get_frequency_count", &PeripheralService::subghz_frequency_count},
        {"subghz_setting_get_hopper_frequency_count", &PeripheralService::return_zero},
        {"subghz_setting_get_hopper_frequency", &PeripheralService::default_subghz_frequency},
        {"subghz_setting_get_preset_count", &PeripheralService::subghz_preset_count},
        {"subghz_setting_get_frequency", &PeripheralService::subghz_frequency_at},
        {"subghz_setting_get_frequency_default_index", &PeripheralService::return_zero},
        {"subghz_setting_get_preset_name", &PeripheralService::subghz_preset_name},
        {"subghz_setting_get_inx_preset_by_name", &PeripheralService::return_zero},
        {"subghz_setting_get_preset_data", &PeripheralService::subghz_preset_data},
        {"subghz_setting_get_preset_data_by_name", &PeripheralService::subghz_preset_data},
        {"subghz_setting_get_preset_data_size", &PeripheralService::subghz_preset_data_size},
        {"subghz_setting_load_custom_preset", &PeripheralService::return_one},
        {"subghz_setting_delete_custom_preset", &PeripheralService::return_one},
        {"furi_hal_subghz_load_custom_preset", &PeripheralService::return_zero},
        {"furi_hal_subghz_set_frequency_and_path", &PeripheralService::return_zero},
        {"furi_hal_subghz_set_frequency", &PeripheralService::return_zero},
        {"furi_hal_subghz_get_rssi", &PeripheralService::power_float_result},
        {"furi_hal_subghz_get_lqi", &PeripheralService::return_zero},
        {"furi_hal_subghz_flush_rx", &PeripheralService::return_zero},
        {"furi_hal_subghz_start_async_rx", &PeripheralService::return_zero},
        {"furi_hal_subghz_stop_async_rx", &PeripheralService::return_zero},
        {"furi_hal_subghz_start_async_tx", &PeripheralService::return_zero},
        {"furi_hal_subghz_stop_async_tx", &PeripheralService::return_zero},
        {"furi_hal_subghz_is_async_tx_complete", &PeripheralService::return_one},
        {"furi_hal_subghz_is_rx_data_crc_valid", &PeripheralService::return_zero},
        {"furi_hal_subghz_write_packet", &PeripheralService::return_zero},
        {"furi_hal_subghz_read_packet", &PeripheralService::return_zero},
    };
    for(const auto& [name, handler] : handlers) {
        auto registered = dispatcher.register_handler(
            name,
            [this, handler](ApiInvocation& invocation) { return (this->*handler)(invocation); });
        if(!registered) return registered;
    }
    // Synthetic thunk for materialized usbd_* driver tables: firmware exports
    // them as data symbols (struct usbd_driver vtables) that guests store into
    // usbd_device fields and tail-call through. Slots must be guest-executable
    // addresses, so the table is filled with this no-op thunk.
    usbd_noop_thunk_ = dispatcher.register_synthetic_thunk(
        "usbd_driver_noop", [this](ApiInvocation& i) { return return_zero(i); }).value;
    return Result<void>::success();
}

} // namespace narval
