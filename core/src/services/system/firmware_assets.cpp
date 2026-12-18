#include <narval/services/system/firmware_assets.h>

#include <cstring>

namespace narval {

#include "firmware_assets_data.inc"

const FirmwareIconData* firmware_icons() {
    return kFirmwareIcons;
}

std::uint32_t firmware_icons_count() {
    return kFirmwareIconsCount;
}

const FirmwareIconData* firmware_icon_find(const char* name) {
    for(std::uint32_t i = 0; i < kFirmwareIconsCount; ++i) {
        if(std::strcmp(kFirmwareIcons[i].name, name) == 0) return &kFirmwareIcons[i];
    }
    return nullptr;
}

const FirmwareMessageData* firmware_messages() {
    return kFirmwareMessages;
}

std::uint32_t firmware_messages_count() {
    return kFirmwareMessagesCount;
}

const FirmwareMessageData* firmware_message_find(const char* name) {
    for(std::uint32_t i = 0; i < kFirmwareMessagesCount; ++i) {
        if(std::strcmp(kFirmwareMessages[i].name, name) == 0) return &kFirmwareMessages[i];
    }
    return nullptr;
}

const FirmwareSequenceData* firmware_sequences() {
    return kFirmwareSequences;
}

std::uint32_t firmware_sequences_count() {
    return kFirmwareSequencesCount;
}

const FirmwareSequenceData* firmware_sequence_find(const char* name) {
    for(std::uint32_t i = 0; i < kFirmwareSequencesCount; ++i) {
        if(std::strcmp(kFirmwareSequences[i].name, name) == 0) return &kFirmwareSequences[i];
    }
    return nullptr;
}

const std::uint8_t* firmware_message_blob() {
    return kFirmwareMessageBlob;
}

} // namespace narval
