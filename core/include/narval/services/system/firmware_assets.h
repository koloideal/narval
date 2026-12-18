#pragma once

#include <cstdint>

namespace narval {

/** Firmware-extracted built-in data (tools/extract_firmware_icons.py runs
 *  against the official firmware image; despite the script name it emits
 *  both tables). Everything is verbatim firmware content — the runtime only
 *  rewrites it into guest memory at the right layouts. */

struct FirmwareIconData {
    const char* name;
    std::uint16_t width;
    std::uint16_t height;
    std::uint8_t frame_count;
    std::uint8_t frame_rate;
    const std::uint8_t* data;          // concatenated compress-format frames
    const std::uint32_t* frame_offsets;
    std::uint32_t data_size;
};

struct FirmwareMessageData {
    const char* name;
    std::uint32_t blob_offset;         // 16-byte record inside the message blob
};

struct FirmwareSequenceData {
    const char* name;
    const std::uint32_t* message_offsets;  // blob offsets, count entries
    std::uint32_t count;
};

const FirmwareIconData* firmware_icons();
std::uint32_t firmware_icons_count();
const FirmwareIconData* firmware_icon_find(const char* name);

const FirmwareMessageData* firmware_messages();
std::uint32_t firmware_messages_count();
const FirmwareMessageData* firmware_message_find(const char* name);

const FirmwareSequenceData* firmware_sequences();
std::uint32_t firmware_sequences_count();
const FirmwareSequenceData* firmware_sequence_find(const char* name);

/** Raw notification message records, 16 bytes each. */
const std::uint8_t* firmware_message_blob();

} // namespace narval
