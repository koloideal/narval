#pragma once

// Widget-module internals shared across the per-widget translation
// units: validators, keyboard layout tables, small pure helpers.
// Anonymous-namespace semantics preserved — every module keeps internal
// linkage exactly like the pre-split monolith.

namespace narval {
namespace {

bool validate_file_name(
    const VirtualFilesystem* vfs,
    const std::string& folder,
    const std::string& extension,
    const std::string& current_name,
    const std::string& text,
    std::string& error_text) {
    if(text.empty()) {
        error_text = "Name cannot\nbe empty";
        return false;
    }
    if(!current_name.empty() && text == current_name) return true;
    if(vfs == nullptr) return true;
    const std::string guest_path = folder + "/" + text + extension;
    auto resolved = vfs->resolve(guest_path);
    if(resolved && std::filesystem::exists(resolved.value())) {
        error_text = "This name\nexists!\nChoose another\none";
        return false;
    }
    return true;
}

// Sibling copy of FuriService::write_string_object: FuriString backing lives
// in the shared handle table, storage in guest heap.

void write_furi_string_object(
    HandleTable& handles,
    GuestHeap& heap,
    std::uint32_t handle,
    const std::string& value,
    GuestMemory& memory) {
    auto object = handles.get<FuriService::StringObject>(handle);
    if(object == nullptr) return;
    const std::uint32_t needed = static_cast<std::uint32_t>(value.size()) + 1;
    if(object->capacity < needed) {
        if(object->data != 0) (void)heap.free(GuestPtr{object->data});
        std::uint32_t capacity = 16;
        while(capacity < needed) capacity *= 2;
        auto allocation = heap.allocate(capacity, 4);
        if(!allocation) return;
        object->data = allocation.value().value;
        object->capacity = capacity;
    }
    std::vector<std::byte> bytes(value.size() + 1);
    for(std::size_t i = 0; i < value.size(); ++i) bytes[i] = static_cast<std::byte>(value[i]);
    bytes[value.size()] = std::byte{0};
    (void)memory.write(GuestPtr{object->data}, bytes);
    object->size = static_cast<std::uint32_t>(value.size());
}

constexpr char kEnterKey = '\r';
constexpr char kBackspaceKey = '\b';
constexpr std::int32_t kKeyboardOriginX = 1;
constexpr std::int32_t kKeyboardOriginY = 29;

struct TextInputKeyDef {
    char glyph;
    std::int32_t x;
    std::int32_t y;
};

constexpr TextInputKeyDef kKeyboardRow1[] = {
    {'q', 1, 8}, {'w', 10, 8}, {'e', 19, 8}, {'r', 28, 8}, {'t', 37, 8},
    {'y', 46, 8}, {'u', 55, 8}, {'i', 64, 8}, {'o', 73, 8}, {'p', 82, 8},
    {'0', 91, 8}, {'1', 100, 8}, {'2', 110, 8}, {'3', 120, 8},
};

constexpr TextInputKeyDef kKeyboardRow2[] = {
    {'a', 1, 20}, {'s', 10, 20}, {'d', 19, 20}, {'f', 28, 20}, {'g', 37, 20},
    {'h', 46, 20}, {'j', 55, 20}, {'k', 64, 20}, {'l', 73, 20},
    {kBackspaceKey, 82, 20},
    {'4', 100, 20}, {'5', 110, 20}, {'6', 120, 20},
};

constexpr TextInputKeyDef kKeyboardRow3[] = {
    {'z', 1, 32}, {'x', 10, 32}, {'c', 19, 32}, {'v', 28, 32}, {'b', 37, 32},
    {'n', 46, 32}, {'m', 55, 32}, {'_', 64, 32},
    {kEnterKey, 74, 32},
    {'7', 100, 32}, {'8', 110, 32}, {'9', 120, 32},
};

struct TextInputRow {
    const TextInputKeyDef* keys;
    std::uint32_t count;
};

constexpr std::array<TextInputRow, 3> kKeyboardRows{{
    {kKeyboardRow1, sizeof(kKeyboardRow1) / sizeof(kKeyboardRow1[0])},
    {kKeyboardRow2, sizeof(kKeyboardRow2) / sizeof(kKeyboardRow2[0])},
    {kKeyboardRow3, sizeof(kKeyboardRow3) / sizeof(kKeyboardRow3[0])},
}};

std::uint32_t keyboard_row_size(std::uint32_t row) {
    return row < kKeyboardRows.size() ? kKeyboardRows[row].count : 0;
}

const TextInputKeyDef* keyboard_key(std::uint32_t row, std::uint32_t column) {
    if(row >= kKeyboardRows.size() || column >= kKeyboardRows[row].count) return nullptr;
    return &kKeyboardRows[row].keys[column];
}

char uppercase_of(char c) {
    return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
}

// Host-side decode of a builtin firmware icon's frame zero. Frame payloads
// carry the same compress-format header decode_icon_frame handles in guest
// memory — is_compressed byte, reserved, little-endian size, heatshrink
// stream — so this is the raw-span mirror of that logic. Icons are immutable
// firmware content and the keyboard repaints them every frame, so decoded
// bitmaps are cached by name.

struct ByteInputKeyPos {
    char glyph;
    std::int32_t x;
    std::int32_t y;
};

constexpr char kByteEnter = '\r';
constexpr char kByteBackspace = '\b';
constexpr std::int32_t kByteKeyboardOriginX = 7;
constexpr std::int32_t kByteKeyboardOriginY = 31;
constexpr std::uint32_t kByteMaxDrawable = 8;

constexpr ByteInputKeyPos kByteRow0[] = {
    {'0', 0, 12}, {'1', 11, 12}, {'2', 22, 12}, {'3', 33, 12},
    {'4', 44, 12}, {'5', 55, 12}, {'6', 66, 12}, {'7', 77, 12},
    {kByteBackspace, 103, 4},
};

constexpr ByteInputKeyPos kByteRow1[] = {
    {'8', 0, 26}, {'9', 11, 26}, {'A', 22, 26}, {'B', 33, 26},
    {'C', 44, 26}, {'D', 55, 26}, {'E', 66, 26}, {'F', 77, 26},
    {kByteEnter, 95, 17},
};

const ByteInputKeyPos* byte_row(std::int32_t row, std::uint32_t& count) {
    if(row == 0) {
        count = sizeof(kByteRow0) / sizeof(kByteRow0[0]);
        return kByteRow0;
    }
    count = sizeof(kByteRow1) / sizeof(kByteRow1[0]);
    return kByteRow1;
}

char byte_nibble_glyph(std::uint8_t byte, bool high) {
    const std::uint8_t value = high ? (byte >> 4) & 0xf : byte & 0xf;
    return value < 10 ? static_cast<char>('0' + value) : static_cast<char>('A' + value - 10);
}

struct NumberInputKeyPos {
    char glyph;
    std::int32_t x;
    std::int32_t y;
};

constexpr char kNumberEnter = '\r';
constexpr char kNumberBackspace = '\b';
constexpr char kNumberSign = '-';

constexpr NumberInputKeyPos kNumberRow0[] = {
    {'0', 0, 12}, {'1', 11, 12}, {'2', 22, 12}, {'3', 33, 12}, {'4', 44, 12},
    {kNumberBackspace, 103, 4},
};

constexpr NumberInputKeyPos kNumberRow1[] = {
    {'5', 0, 26}, {'6', 11, 26}, {'7', 22, 26}, {'8', 33, 26}, {'9', 44, 26},
    {kNumberSign, 55, 17}, {kNumberEnter, 95, 17},
};

constexpr std::int32_t kNumberKeyboardOriginX = 7;
constexpr std::int32_t kNumberKeyboardOriginY = 31;

const NumberInputKeyPos* number_row(std::size_t row, std::size_t& count) {
    if(row == 0) {
        count = sizeof(kNumberRow0) / sizeof(kNumberRow0[0]);
        return kNumberRow0;
    }
    count = sizeof(kNumberRow1) / sizeof(kNumberRow1[0]);
    return kNumberRow1;
}

bool number_use_sign(std::int32_t min_value, std::int32_t max_value) {
    return min_value < 0 && max_value >= 0;
}

std::int32_t number_parse(const std::string& digits) {
    if(digits.empty() || digits == "-") return 0;
    return static_cast<std::int32_t>(std::strtol(digits.c_str(), nullptr, 10));
}

bool number_too_large(const std::string& digits, std::int32_t max_value) {
    return number_parse(digits) > max_value;
}

bool number_too_small(const std::string& digits, std::int32_t min_value) {
    return number_parse(digits) < min_value;
}

// Visible column count of a row once the sign key visibility is applied:
// firmware skips the sign cell entirely when the range does not span zero,
// so navigation must skip it too.

std::size_t number_row_columns(std::size_t row, bool use_sign) {
    std::size_t count = 0;
    const NumberInputKeyPos* keys = number_row(row, count);
    if(use_sign) return count;
    std::size_t visible = count;
    for(std::size_t i = 0; i < count; ++i) {
        if(keys[i].glyph == kNumberSign) {
            visible = count - 1;
            break;
        }
    }
    return visible;
}

} // namespace
} // namespace narval
