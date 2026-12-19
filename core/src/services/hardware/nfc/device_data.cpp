// Nfc module — mechanical depth-aware split of the former
// monolithic nfc_service.cpp; class unchanged, behavior identical.
#include <narval/services/hardware/nfc_service.h>
#include <narval/services/kernel/furi_service.h>
#include <algorithm>
#include <bit>
#include <cstdio>
#include <fstream>
#include <sstream>
#include "nfc_internal.h"

namespace narval {
Result<void> NfcService::protocol_get_parent(ApiInvocation& invocation) {
    const std::uint32_t protocol = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0xff;
    if(protocol >= 14) {
        invocation.set_result_u32(nfc_protocol_invalid);
        return Result<void>::success();
    }
    const std::int32_t parent = nfc_protocol_parents[protocol];
    invocation.set_result_u32(parent < 0 ? nfc_protocol_invalid : static_cast<std::uint32_t>(parent));
    return Result<void>::success();
}

Result<void> NfcService::protocol_has_parent(ApiInvocation& invocation) {
    // Firmware walks the chain upward comparing against the sought ancestor —
    // transitive by construction, invalid-terminated.
    const std::uint32_t protocol = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0xff;
    const std::uint32_t sought = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0xff;
    bool found = false;
    if(protocol < 14 && sought < 14) {
        std::int32_t iter = static_cast<std::int32_t>(protocol);
        while(iter >= 0 && nfc_protocol_parents[iter] >= 0) {
            if(static_cast<std::uint32_t>(nfc_protocol_parents[iter]) == sought) {
                found = true;
                break;
            }
            iter = nfc_protocol_parents[iter];
        }
    }
    invocation.set_result_u32(found ? 1 : 0);
    return Result<void>::success();
}

Result<void> NfcService::device_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<DeviceObject>()));
    return Result<void>::success();
}

Result<void> NfcService::device_free(ApiInvocation& invocation) {
    handles_->remove(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::device_get_protocol(ApiInvocation& invocation) {
    auto device = object_from<DeviceObject>(*handles_, invocation);
    invocation.set_result_u32(device ? device->protocol : nfc_protocol_invalid);
    return Result<void>::success();
}

Result<void> NfcService::device_set_data(ApiInvocation& invocation) {
    auto device = object_from<DeviceObject>(*handles_, invocation);
    if(device) {
        device->protocol = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : nfc_protocol_invalid;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::device_get_data(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::device_get_uid(ApiInvocation& invocation) {
    auto device = object_from<DeviceObject>(*handles_, invocation);
    const std::uint32_t len_out = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    if(!device || device->uid_backing.value == 0) {
        if(len_out != 0) (void)invocation.memory().write_u32(GuestPtr{len_out}, 0);
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    if(len_out != 0) (void)invocation.memory().write_u32(GuestPtr{len_out}, device->uid_len);
    invocation.set_result_u32(device->uid_backing.value);
    return Result<void>::success();
}

Result<void> NfcService::device_set_uid(ApiInvocation& invocation) {
    auto device = object_from<DeviceObject>(*handles_, invocation);
    if(!device) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const std::uint32_t uid_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t uid_len = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    if(uid_ptr == 0 || uid_len == 0 || uid_len > 10) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    if(device->uid_backing.value == 0) {
        auto alloc = heap_->allocate(16, 4);
        if(!alloc) return Result<void>::failure(alloc.error());
        device->uid_backing = alloc.value();
    }
    auto bytes = invocation.memory().read(GuestPtr{uid_ptr}, uid_len);
    if(!bytes) return Result<void>::failure(bytes.error());
    auto written = invocation.memory().write(device->uid_backing, std::span<const std::byte>(bytes.value().data(), bytes.value().size()));
    if(!written) return Result<void>::failure(written.error());
    device->uid_len = uid_len;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> NfcService::device_get_protocol_name(ApiInvocation& invocation) {
    const std::uint32_t protocol = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0xffffffffu;
    if(protocol >= protocol_count) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    // backing cstring in guest memory, allocated once per protocol
    if(protocol_name_backings_[protocol].value == 0) {
        const std::string name = protocol_names[protocol];
        auto alloc = heap_->allocate(name.size() + 1, 1);
        if(!alloc) return Result<void>::failure(alloc.error());
        auto bytes = std::vector<std::byte>(name.size() + 1);
        for(std::size_t i = 0; i < name.size(); ++i) bytes[i] = static_cast<std::byte>(name[i]);
        bytes[name.size()] = std::byte{0};
        auto written = invocation.memory().write(alloc.value(), std::span<const std::byte>(bytes.data(), bytes.size()));
        if(!written) return Result<void>::failure(written.error());
        protocol_name_backings_[protocol] = alloc.value();
    }
    invocation.set_result_u32(protocol_name_backings_[protocol].value);
    return Result<void>::success();
}

Result<void> NfcService::device_load(ApiInvocation& invocation) {
    auto device = object_from<DeviceObject>(*handles_, invocation);
    const std::uint32_t path_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    if(!device || path_ptr == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    // read cstring path
    std::string path;
    for(std::uint32_t i = 0; i < 256; ++i) {
        auto byte = invocation.memory().read(GuestPtr{path_ptr + i}, 1);
        if(!byte || byte.value().empty() || byte.value()[0] == std::byte{0}) break;
        path.push_back(static_cast<char>(byte.value()[0]));
    }
    auto resolved = vfs_->resolve(path);
    if(!resolved) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    std::error_code error;
    if(!std::filesystem::exists(resolved.value(), error)) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    std::ifstream stream(resolved.value());
    if(!stream) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    std::string content((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());

    // line-based flipper format: only type+uid are needed for the uid layer;
    // protocol-specific sections load into the opaque container later.
    std::string type_name;
    std::vector<std::uint8_t> uid;
    std::istringstream lines(content);
    std::string line;
    while(std::getline(lines, line)) {
        if(line.rfind("Device type:", 0) == 0) {
            type_name = line.substr(12);
            while(!type_name.empty() && (type_name.front() == ' ')) type_name.erase(type_name.begin());
            while(!type_name.empty() && (type_name.back() == '\r' || type_name.back() == ' ')) type_name.pop_back();
        } else if(line.rfind("UID:", 0) == 0) {
            std::istringstream hexpart(line.substr(4));
            std::string byte_text;
            while(hexpart >> byte_text) {
                uid.push_back(static_cast<std::uint8_t>(std::stoul(byte_text, nullptr, 16)));
            }
        }
    }
    const std::int32_t protocol = protocol_by_name(type_name);
    if(protocol < 0 || uid.empty() || uid.size() > 10) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    device->protocol = static_cast<std::uint32_t>(protocol);
    if(device->uid_backing.value == 0) {
        auto alloc = heap_->allocate(16, 4);
        if(!alloc) return Result<void>::failure(alloc.error());
        device->uid_backing = alloc.value();
    }
    std::vector<std::byte> uid_bytes(uid.size());
    for(std::size_t i = 0; i < uid.size(); ++i) uid_bytes[i] = static_cast<std::byte>(uid[i]);
    auto written = invocation.memory().write(device->uid_backing, std::span<const std::byte>(uid_bytes.data(), uid_bytes.size()));
    if(!written) return Result<void>::failure(written.error());
    device->uid_len = static_cast<std::uint32_t>(uid.size());
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> NfcService::device_save_impl(ApiInvocation& invocation) {
    auto device = object_from<DeviceObject>(*handles_, invocation);
    const std::uint32_t path_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    if(!device || device->protocol >= protocol_count || path_ptr == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    std::string path;
    for(std::uint32_t i = 0; i < 256; ++i) {
        auto byte = invocation.memory().read(GuestPtr{path_ptr + i}, 1);
        if(!byte || byte.value().empty() || byte.value()[0] == std::byte{0}) break;
        path.push_back(static_cast<char>(byte.value()[0]));
    }
    auto resolved = vfs_->resolve(path);
    if(!resolved) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto uid_bytes = device->uid_backing.value != 0
        ? invocation.memory().read(device->uid_backing, device->uid_len)
        : narval::Result<std::vector<std::byte>>::failure(Error::make(ErrorCode::InvalidArgument, "no uid"));
    std::ostringstream content;
    content << "Filetype: Flipper NFC device\nVersion: 4\n";
    content << "Device type: " << protocol_names[device->protocol] << "\n";
    content << "UID:";
    if(uid_bytes) {
        for(std::size_t i = 0; i < device->uid_len && i < uid_bytes.value().size(); ++i) {
            char buffer[4];
            std::snprintf(buffer, sizeof(buffer), " %02X", static_cast<unsigned>(uid_bytes.value()[i]));
            content << buffer;
        }
    }
    content << "\n";
    std::ofstream stream(resolved.value());
    if(!stream) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    stream << content.str();
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> NfcService::protocol_data_alloc(ApiInvocation& invocation) {
    // MfUltralightData is a firmware struct with a defined size: 2112 bytes
    // per the layout math in nfc_internal.h — a power-of-two undersize here
    // once meant apps writing the tail pages of large ntag images reached
    // past the allocation. member0 is the iso14443-3a base-data pointer and
    // apps reach in directly, so the container is real zeroed guest memory
    // whose first word points at a base-data block.
    auto container = heap_->allocate(mfu_struct_size, 4);
    auto base = heap_->allocate(64, 4);
    if(!container || !base) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const std::uint32_t base_ptr = base.value().value;
    std::vector<std::byte> image(mfu_struct_size, std::byte{0});
    image[0] = static_cast<std::byte>(base_ptr & 0xffu);
    image[1] = static_cast<std::byte>((base_ptr >> 8u) & 0xffu);
    image[2] = static_cast<std::byte>((base_ptr >> 16u) & 0xffu);
    image[3] = static_cast<std::byte>((base_ptr >> 24u) & 0xffu);
    (void)invocation.memory().write(
        container.value(), std::span<const std::byte>(image.data(), image.size()));
    invocation.set_result_u32(container.value().value);
    return Result<void>::success();
}

Result<void> NfcService::protocol_data_free(ApiInvocation& invocation) {
    auto ptr = invocation.arg32(0);
    if(ptr && ptr.value() != 0) (void)heap_->free(GuestPtr{ptr.value()});
    invocation.set_result_u32(0);
    return Result<void>::success();
}

// ---- Mifare Classic pure-data surface ------------------------------------
//
// MfClassicData firmware layout in guest memory, verified against
// lib/nfc/protocols/mf_classic/mf_classic.h:120-128 (firmware clone):
//   Iso14443_3aData* iso14443_3a_data  @0   (4 bytes)
//   MfClassicType type                 @4   (enum = 1 byte + 3 padding: the
//                                            firmware builds with -fshort-enums,
//                                            confirmed empirically twice —
//                                            cepas_reader's byte-stride scanner
//                                            iteration and utf8 state. All offsets
//                                            here are unaffected either way since
//                                            the next field is 4-aligned.)
//   uint32_t block_read_mask[8]        @8   (MF_CLASSIC_READ_MASK_SIZE =
//                                            256/32, mf_classic.h:31)
//   uint64_t key_a_mask                @40  (u64 is 8-aligned under AAPCS,
//                                            offset 40 needs no padding)
//   uint64_t key_b_mask                @48
//   MfClassicBlock block[256]          @56  (16 bytes each, 4096 total)
// sizeof(MfClassicData) = 4152.
//
// Object model decision: the struct is REAL GUEST MEMORY, not a host-side
// handle — this continues the existing protocol_data_alloc model (apps read
// struct fields directly; the header exposes the full layout) and matches
// the materialized-firmware-structures invariant 4.4.1. All helpers below
// operate on that memory exactly as the firmware functions do; none of them
// touches hardware.
//
// MfClassicType values (mf_classic.h:57-63): Mini=0, 1k=1, 4k=2, Num=3.
// Geometry/feature facts (mf_classic.c:17-41): Mini = 5 sectors/20 blocks,
// 1k = 16/64, 4k = 40/256. Sectors 0..31 hold 4 blocks each, sectors 32..39
// hold 16 (mf_classic.c:580-597).
//
// ABI note, verified two ways: the geometry helpers take ONLY the sector or
// block index in r0 — no type argument — both in the original NFC
// refactoring (firmware commit d92b0a8, Oct 2023) and in current firmware.
// Empirically confirmed by disassembling metroflip.fap: the call site of
// mf_classic_get_first_block_num_of_sector loads exactly one byte argument
// into r0 (ldrb r0, [sp, #0x40]; blx) with r1/r2 carrying unrelated values.

} // namespace narval
