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
Result<void> NfcService::mfu_get_pages_total(ApiInvocation& invocation) {
    // Pure geometry: type in r0, table lookup — firmware furi_check-crashes
    // out of range, the host answers zero instead of killing the runtime.
    const std::uint32_t type = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0xff;
    const std::uint32_t result = type < 12 ? mfu_total_pages[type] : 0;
    invocation.set_result_u32(result);
    return Result<void>::success();
}

Result<void> NfcService::mfu_get_config_page_num(ApiInvocation& invocation) {
    const std::uint32_t type = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0xff;
    const std::uint32_t result = type < 12 ? mfu_config_pages[type] : 0;
    invocation.set_result_u32(result);
    return Result<void>::success();
}

Result<void> NfcService::mfu_get_type_by_version(ApiInvocation& invocation) {
    // MfUltralightVersion is 8 byte-sized fields — no padding, no width
    // traps. Type inference exactly per mf_ultralight.c: storage_size keys
    // most branches, ntag-i2c keys off subtype/major/minor first.
    const std::uint32_t version_ptr = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    if(version_ptr == 0) {
        invocation.set_result_u32(0); // MfUltralightTypeOrigin
        return Result<void>::success();
    }
    auto bytes = invocation.memory().read(GuestPtr{version_ptr}, 8);
    if(!bytes) return Result<void>::failure(bytes.error());
    const std::uint8_t prod_subtype = static_cast<std::uint8_t>(bytes.value()[3]);
    const std::uint8_t prod_ver_major = static_cast<std::uint8_t>(bytes.value()[4]);
    const std::uint8_t prod_ver_minor = static_cast<std::uint8_t>(bytes.value()[5]);
    const std::uint8_t storage_size = static_cast<std::uint8_t>(bytes.value()[6]);

    std::uint32_t type = 0; // Origin
    if(storage_size == 0x0b || storage_size == 0x00) {
        type = 3; // UL11
    } else if(storage_size == 0x0e) {
        type = 4; // UL21
    } else if(storage_size == 0x0f) {
        type = 5; // NTAG213
    } else if(storage_size == 0x11) {
        type = 6; // NTAG215
    } else if(prod_subtype == 5 && prod_ver_major == 2) {
        if(prod_ver_minor == 1) {
            if(storage_size == 0x13) type = 8;  // NTAGI2C1K
            else if(storage_size == 0x15) type = 9;  // NTAGI2C2K
        } else if(prod_ver_minor == 2) {
            if(storage_size == 0x13) type = 10; // NTAGI2CPlus1K
            else if(storage_size == 0x15) type = 11; // NTAGI2CPlus2K
        }
    } else if(storage_size == 0x13) {
        type = 7; // NTAG216
    }
    invocation.set_result_u32(type);
    return Result<void>::success();
}

} // namespace narval
