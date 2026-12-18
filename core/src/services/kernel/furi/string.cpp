#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <narval/services/kernel/furi_service.h>

#include <narval/memory/guest_string.h>
#include <narval/services/kernel/guest_printf.h>
#include <utility>
#include <vector>

/** FuriString module: the mutable string type with printf-family formatting — the furi_string.c seam. */
#include "furi_internal.h"

namespace narval {
Result<std::shared_ptr<FuriService::StringObject>> FuriService::string_from(ApiInvocation& invocation, std::size_t index) {
    auto handle = arg(invocation, index);
    if(!handle) return Result<std::shared_ptr<StringObject>>::failure(handle.error());
    auto object = handles_->get<StringObject>(handle.value());
    if(object == nullptr) {
        return Result<std::shared_ptr<StringObject>>::failure(Error::make(
            ErrorCode::InvalidArgument, "invalid furi string handle"));
    }
    return Result<std::shared_ptr<StringObject>>::success(object);
}

Result<std::string> FuriService::read_string_object(std::uint32_t handle, GuestMemory& memory) {
    auto object = handles_->get<StringObject>(handle);
    if(object == nullptr) {
        return Result<std::string>::failure(Error::make(ErrorCode::InvalidArgument, "invalid furi string handle"));
    }
    if(object->size == 0) return Result<std::string>::success(std::string{});
    auto bytes = memory.read(GuestPtr{object->data}, object->size);
    if(!bytes) return Result<std::string>::failure(bytes.error());
    return Result<std::string>::success(std::string(
        reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()));
}

Result<void> FuriService::write_string_object(std::uint32_t handle, const std::string& value, GuestMemory& memory) {
    auto object = handles_->get<StringObject>(handle);
    if(object == nullptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid furi string handle"));
    }
    const std::uint32_t needed = static_cast<std::uint32_t>(value.size()) + 1;
    if(object->capacity < needed) {
        if(object->data != 0) (void)heap_->free(GuestPtr{object->data});
        std::uint32_t capacity = 16;
        while(capacity < needed) capacity *= 2;
        auto allocation = heap_->allocate(capacity, 4);
        if(!allocation) return Result<void>::failure(allocation.error());
        object->data = allocation.value().value;
        object->capacity = capacity;
    }
    std::vector<std::byte> bytes(value.size() + 1);
    for(std::size_t i = 0; i < value.size(); ++i) bytes[i] = static_cast<std::byte>(value[i]);
    bytes[value.size()] = std::byte{0};
    auto written = memory.write(GuestPtr{object->data}, bytes);
    if(!written) return written;
    object->size = static_cast<std::uint32_t>(value.size());
    return Result<void>::success();
}

Result<void> FuriService::string_alloc(ApiInvocation& invocation) {
    auto object = std::make_shared<StringObject>();
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> FuriService::string_free(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    if(object.value()->freed) {
        // Double-free is the tolerated no-op — the firmware memmgr does not
        // validate either, and handle monotonicity makes the tombstone exact.
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    if(object.value()->data != 0) (void)heap_->free(GuestPtr{object.value()->data});
    object.value()->freed = true;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::string_alloc_set(ApiInvocation& invocation) {
    auto source = string_from(invocation);
    if(!source) return Result<void>::failure(source.error());
    auto text = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    auto object = std::make_shared<StringObject>();
    const std::uint32_t handle = handles_->insert(object);
    auto written = write_string_object(handle, text.value(), invocation.memory());
    if(!written) return written;
    invocation.set_result_u32(handle);
    return Result<void>::success();
}

Result<void> FuriService::string_alloc_set_str(ApiInvocation& invocation) {
    auto ptr = arg(invocation, 0);
    if(!ptr) return Result<void>::failure(ptr.error());
    std::string text;
    if(ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!read) return Result<void>::failure(read.error());
        text = std::move(read.value());
    }
    auto object = std::make_shared<StringObject>();
    const std::uint32_t handle = handles_->insert(object);
    auto written = write_string_object(handle, text, invocation.memory());
    if(!written) return written;
    invocation.set_result_u32(handle);
    return Result<void>::success();
}

namespace {

// printf and vprintf forms differ only in where the arguments live: after
// the format in registers/stack, or behind a va_list pointer.
Result<std::string> format_from(ApiInvocation& invocation, std::size_t format_index, bool va_list_form) {
    auto format_ptr = invocation.arg32(format_index);
    if(!format_ptr) return Result<std::string>::failure(format_ptr.error());
    if(!va_list_form) return format_guest_printf(invocation, GuestPtr{format_ptr.value()}, format_index + 1);
    auto va_list = invocation.arg32(format_index + 1);
    if(!va_list) return Result<std::string>::failure(va_list.error());
    return format_guest_vprintf(invocation, GuestPtr{format_ptr.value()}, GuestPtr{va_list.value()});
}

} // namespace

Result<void> FuriService::string_alloc_printf(ApiInvocation& invocation) {
    return string_alloc_printf_common(invocation, false);
}

Result<void> FuriService::string_alloc_vprintf(ApiInvocation& invocation) {
    return string_alloc_printf_common(invocation, true);
}

Result<void> FuriService::string_alloc_printf_common(ApiInvocation& invocation, bool va_list_form) {
    auto formatted = format_from(invocation, 0, va_list_form);
    if(!formatted) return Result<void>::failure(formatted.error());
    auto object = std::make_shared<StringObject>();
    const std::uint32_t handle = handles_->insert(object);
    auto written = write_string_object(handle, formatted.value(), invocation.memory());
    if(!written) return written;
    invocation.set_result_u32(handle);
    return Result<void>::success();
}

Result<void> FuriService::string_set(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    auto source_handle = arg(invocation, 1);
    if(!source_handle) return Result<void>::failure(source_handle.error());
    auto text = read_string_object(source_handle.value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    return write_string_object(arg(invocation, 0).value(), text.value(), invocation.memory());
}

Result<void> FuriService::string_set_str(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    auto ptr = arg(invocation, 1);
    if(!ptr) return Result<void>::failure(ptr.error());
    std::string text;
    if(ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!read) return Result<void>::failure(read.error());
        text = std::move(read.value());
    }
    return write_string_object(arg(invocation, 0).value(), text, invocation.memory());
}

Result<void> FuriService::string_replace_all_str(ApiInvocation& invocation) {
    // void furi_string_replace_all_str(FuriString*, const char* needle, const char* replacement)
    auto handle = arg(invocation, 0);
    auto needle_ptr = arg(invocation, 1);
    auto repl_ptr = arg(invocation, 2);
    if(!handle || !needle_ptr || !repl_ptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "replace_all args"));
    }
    auto text = read_string_object(handle.value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    std::string needle, replacement;
    if(needle_ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{needle_ptr.value()});
        if(!read) return Result<void>::failure(read.error());
        needle = std::move(read.value());
    }
    if(repl_ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{repl_ptr.value()});
        if(!read) return Result<void>::failure(read.error());
        replacement = std::move(read.value());
    }
    if(!needle.empty()) {
        std::size_t pos = 0;
        while((pos = text.value().find(needle, pos)) != std::string::npos) {
            text.value().replace(pos, needle.size(), replacement);
            pos += replacement.size();
        }
    }
    return write_string_object(handle.value(), text.value(), invocation.memory());
}

Result<void> FuriService::string_cat(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    const std::uint32_t handle = arg(invocation, 0).value();
    auto base = read_string_object(handle, invocation.memory());
    if(!base) return Result<void>::failure(base.error());
    auto suffix_handle = arg(invocation, 1);
    if(!suffix_handle) return Result<void>::failure(suffix_handle.error());
    auto suffix = read_string_object(suffix_handle.value(), invocation.memory());
    if(!suffix) return Result<void>::failure(suffix.error());
    return write_string_object(handle, base.value() + suffix.value(), invocation.memory());
}

Result<void> FuriService::string_cat_str(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    const std::uint32_t handle = arg(invocation, 0).value();
    auto base = read_string_object(handle, invocation.memory());
    if(!base) return Result<void>::failure(base.error());
    auto ptr = arg(invocation, 1);
    if(!ptr) return Result<void>::failure(ptr.error());
    if(ptr.value() != 0) {
        auto suffix = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!suffix) return Result<void>::failure(suffix.error());
        base.value() += suffix.value();
    }
    return write_string_object(handle, base.value(), invocation.memory());
}

Result<void> FuriService::string_cat_char(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    const std::uint32_t handle = arg(invocation, 0).value();
    auto base = read_string_object(handle, invocation.memory());
    if(!base) return Result<void>::failure(base.error());
    auto chr = arg(invocation, 1);
    if(!chr) return Result<void>::failure(chr.error());
    base.value().push_back(static_cast<char>(chr.value() & 0xffu));
    return write_string_object(handle, base.value(), invocation.memory());
}

Result<void> FuriService::string_cat_printf(ApiInvocation& invocation) {
    return string_cat_printf_common(invocation, false);
}

Result<void> FuriService::string_cat_vprintf(ApiInvocation& invocation) {
    return string_cat_printf_common(invocation, true);
}

Result<void> FuriService::string_cat_printf_common(ApiInvocation& invocation, bool va_list_form) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    const std::uint32_t handle = arg(invocation, 0).value();
    auto base = read_string_object(handle, invocation.memory());
    if(!base) return Result<void>::failure(base.error());
    auto formatted = format_from(invocation, 1, va_list_form);
    if(!formatted) return Result<void>::failure(formatted.error());
    return write_string_object(handle, base.value() + formatted.value(), invocation.memory());
}

Result<void> FuriService::string_printf(ApiInvocation& invocation) {
    return string_printf_common(invocation, false);
}

Result<void> FuriService::string_vprintf(ApiInvocation& invocation) {
    return string_printf_common(invocation, true);
}

Result<void> FuriService::string_printf_common(ApiInvocation& invocation, bool va_list_form) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    auto formatted = format_from(invocation, 1, va_list_form);
    if(!formatted) return Result<void>::failure(formatted.error());
    return write_string_object(arg(invocation, 0).value(), formatted.value(), invocation.memory());
}

Result<void> FuriService::string_get_cstr(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    if(object.value()->data == 0) {
        auto written = write_string_object(arg(invocation, 0).value(), "", invocation.memory());
        if(!written) return written;
    }
    invocation.set_result_u32(object.value()->data);
    return Result<void>::success();
}

Result<void> FuriService::string_size(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    invocation.set_result_u32(object.value()->size);
    return Result<void>::success();
}

Result<void> FuriService::string_empty(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    invocation.set_result_u32(object.value()->size == 0 ? 1 : 0);
    return Result<void>::success();
}

Result<void> FuriService::string_clear(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    return write_string_object(arg(invocation, 0).value(), "", invocation.memory());
}

Result<void> FuriService::string_search_char(ApiInvocation& invocation) {
    // Firmware: index of the first occurrence of c at or after start,
    // FURI_STRING_FAILURE (SIZE_MAX) when absent or start is past the end.
    auto haystack = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!haystack) return Result<void>::failure(haystack.error());
    auto ch = arg(invocation, 1);
    if(!ch) return Result<void>::failure(ch.error());
    auto start = arg(invocation, 2);
    if(!start) return Result<void>::failure(start.error());
    const std::string& text = haystack.value();
    std::size_t found = std::string::npos;
    if(start.value() < text.size()) {
        found = text.find(static_cast<char>(ch.value() & 0xffu), start.value());
    }
    invocation.set_result_u32(
        found == std::string::npos ? 0xffffffffu : static_cast<std::uint32_t>(found));
    return Result<void>::success();
}

Result<void> FuriService::string_search_str(ApiInvocation& invocation) {
    // Firmware: index of the first needle occurrence at or after start,
    // FURI_STRING_FAILURE (SIZE_MAX) when absent or start is past the end.
    auto haystack = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!haystack) return Result<void>::failure(haystack.error());
    auto ptr = arg(invocation, 1);
    if(!ptr) return Result<void>::failure(ptr.error());
    auto start = arg(invocation, 2);
    if(!start) return Result<void>::failure(start.error());
    std::string needle;
    if(ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!read) return Result<void>::failure(read.error());
        needle = std::move(read.value());
    }
    std::uint32_t result = 0xffffffffu;
    if(start.value() <= haystack.value().size() && !needle.empty()) {
        const auto at = haystack.value().find(needle, start.value());
        if(at != std::string::npos) result = static_cast<std::uint32_t>(at);
    }
    invocation.set_result_u32(result);
    return Result<void>::success();
}

Result<void> FuriService::string_cmp(ApiInvocation& invocation) {
    auto lhs = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!lhs) return Result<void>::failure(lhs.error());
    auto rhs = read_string_object(arg(invocation, 1).value(), invocation.memory());
    if(!rhs) return Result<void>::failure(rhs.error());
    const int cmp = lhs.value().compare(rhs.value());
    invocation.set_result_u32(static_cast<std::uint32_t>(cmp < 0 ? -1 : cmp > 0 ? 1 : 0));
    return Result<void>::success();
}

Result<void> FuriService::string_cmp_str(ApiInvocation& invocation) {
    auto lhs = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!lhs) return Result<void>::failure(lhs.error());
    auto ptr = arg(invocation, 1);
    if(!ptr) return Result<void>::failure(ptr.error());
    std::string rhs;
    if(ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!read) return Result<void>::failure(read.error());
        rhs = std::move(read.value());
    }
    const int cmp = lhs.value().compare(rhs);
    invocation.set_result_u32(static_cast<std::uint32_t>(cmp < 0 ? -1 : cmp > 0 ? 1 : 0));
    return Result<void>::success();
}

Result<void> FuriService::string_equal(ApiInvocation& invocation) {
    auto lhs = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!lhs) return Result<void>::failure(lhs.error());
    auto rhs = read_string_object(arg(invocation, 1).value(), invocation.memory());
    if(!rhs) return Result<void>::failure(rhs.error());
    invocation.set_result_u32(lhs.value() == rhs.value() ? 1 : 0);
    return Result<void>::success();
}

Result<void> FuriService::string_equal_str(ApiInvocation& invocation) {
    auto lhs = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!lhs) return Result<void>::failure(lhs.error());
    auto ptr = arg(invocation, 1);
    if(!ptr) return Result<void>::failure(ptr.error());
    std::string rhs;
    if(ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!read) return Result<void>::failure(read.error());
        rhs = std::move(read.value());
    }
    invocation.set_result_u32(lhs.value() == rhs ? 1 : 0);
    return Result<void>::success();
}

Result<void> FuriService::string_get_char(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    auto index = arg(invocation, 1);
    if(!index) return Result<void>::failure(index.error());
    auto text = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    invocation.set_result_u32(index.value() < text.value().size()
        ? static_cast<std::uint8_t>(text.value()[index.value()]) : 0);
    return Result<void>::success();
}

Result<void> FuriService::string_start_with_str(ApiInvocation& invocation) {
    auto text = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    auto ptr = arg(invocation, 1);
    if(!ptr) return Result<void>::failure(ptr.error());
    std::string prefix;
    if(ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!read) return Result<void>::failure(read.error());
        prefix = std::move(read.value());
    }
    invocation.set_result_u32(text.value().rfind(prefix, 0) == 0 ? 1 : 0);
    return Result<void>::success();
}

Result<void> FuriService::string_end_with_str(ApiInvocation& invocation) {
    auto text = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    auto ptr = arg(invocation, 1);
    if(!ptr) return Result<void>::failure(ptr.error());
    std::string suffix;
    if(ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!read) return Result<void>::failure(read.error());
        suffix = std::move(read.value());
    }
    const bool ends = suffix.size() <= text.value().size() &&
        text.value().compare(text.value().size() - suffix.size(), suffix.size(), suffix) == 0;
    invocation.set_result_u32(ends ? 1 : 0);
    return Result<void>::success();
}

Result<void> FuriService::string_left(ApiInvocation& invocation) {
    auto text = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    auto count = arg(invocation, 1);
    if(!count) return Result<void>::failure(count.error());
    return write_string_object(
        arg(invocation, 0).value(),
        text.value().substr(0, count.value()),
        invocation.memory());
}

Result<void> FuriService::string_mid(ApiInvocation& invocation) {
    auto text = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    auto start = arg(invocation, 1);
    auto count = arg(invocation, 2);
    if(!start || !count) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "string_mid args"));
    return write_string_object(
        arg(invocation, 0).value(),
        text.value().substr(start.value(), count.value()),
        invocation.memory());
}

Result<void> FuriService::string_right(ApiInvocation& invocation) {
    auto text = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    auto count = arg(invocation, 1);
    if(!count) return Result<void>::failure(count.error());
    const std::size_t keep = std::min<std::size_t>(count.value(), text.value().size());
    return write_string_object(
        arg(invocation, 0).value(),
        text.value().substr(text.value().size() - keep),
        invocation.memory());
}

Result<void> FuriService::string_trim(ApiInvocation& invocation) {
    auto text = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    const auto first = text.value().find_first_not_of(" \t\r\n");
    const auto last = text.value().find_last_not_of(" \t\r\n");
    const std::string trimmed = first == std::string::npos
        ? std::string{}
        : text.value().substr(first, last - first + 1);
    return write_string_object(arg(invocation, 0).value(), trimmed, invocation.memory());
}

Result<void> FuriService::set_string_content(std::uint32_t handle, const std::string& text, GuestMemory& memory) {
    return write_string_object(handle, text, memory);
}


// NullHardware semantics per AGENTS.md 4.6: peripherals physically exist but
// nothing is connected. Acquisition succeeds, reads return neutral values,
// writes are accepted and dropped.

Result<void> FuriService::string_push_back(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    auto character = arg(invocation, 1);
    if(!character) return Result<void>::failure(character.error());
    const std::uint32_t handle = arg(invocation, 0).value();
    auto base = read_string_object(handle, invocation.memory());
    if(!base) return Result<void>::failure(base.error());
    base.value().push_back(static_cast<char>(character.value() & 0xff));
    return write_string_object(handle, base.value(), invocation.memory());
}

Result<void> FuriService::string_reserve(ApiInvocation& invocation) {
    // Host strings grow implicitly; reserve is a capacity hint only. The API
    // returns the same FuriString*, so pass the handle through.
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    invocation.set_result_u32(handle.value());
    return Result<void>::success();
}

Result<void> FuriService::string_set_char(ApiInvocation& invocation) {
    auto string_handle = arg(invocation, 0);
    auto index = arg(invocation, 1);
    auto ch = arg(invocation, 2);
    if(!string_handle || !index || !ch) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "string set char args"));
    }
    auto content = read_string_object(string_handle.value(), invocation.memory());
    if(!content) return Result<void>::failure(content.error());
    if(index.value() < content.value().size()) {
        content.value()[index.value()] = static_cast<char>(ch.value() & 0xff);
        auto written = write_string_object(string_handle.value(), content.value(), invocation.memory());
        if(!written) return written;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::string_set_strn(ApiInvocation& invocation) {
    auto object = string_from(invocation);
    if(!object) return Result<void>::failure(object.error());
    auto ptr = arg(invocation, 1);
    auto length = arg(invocation, 2);
    if(!ptr || !length) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "string_set_strn args"));
    std::string text;
    if(ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!read) return Result<void>::failure(read.error());
        text = std::move(read.value());
    }
    if(text.size() > length.value()) text.resize(length.value());
    return write_string_object(arg(invocation, 0).value(), text, invocation.memory());
}

Result<void> FuriService::string_set_n(ApiInvocation& invocation) {
    auto source_handle = arg(invocation, 1);
    auto offset = arg(invocation, 2);
    auto length = arg(invocation, 3);
    if(!source_handle || !offset || !length) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "string_set_n args"));
    }
    auto text = read_string_object(source_handle.value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    return write_string_object(
        arg(invocation, 0).value(),
        text.value().substr(offset.value(), length.value()),
        invocation.memory());
}

Result<void> FuriService::string_search_rchar(ApiInvocation& invocation) {
    // Firmware (m-string string_search_rchar behind furi/core/string.c):
    // strrchr(cstr + start, c) — the LAST occurrence of c at or after start,
    // searching the cstring (NUL-terminated view of the content). c == 0
    // matches the terminator itself, exactly like strrchr. Position or
    // FURI_STRING_FAILURE (0xffffffff) when absent.
    auto haystack = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!haystack) return Result<void>::failure(haystack.error());
    auto ch = arg(invocation, 1);
    if(!ch) return Result<void>::failure(ch.error());
    auto start = arg(invocation, 2);
    if(!start) return Result<void>::failure(start.error());
    const std::string& text = haystack.value();
    // cstring semantics: an embedded NUL terminates the searchable content.
    std::size_t effective = 0;
    while(effective < text.size() && text[effective] != '\0') ++effective;
    std::uint32_t result = 0xffffffffu;
    if(start.value() <= effective) {
        const char needle = static_cast<char>(ch.value() & 0xffu);
        if(needle == '\0') {
            result = static_cast<std::uint32_t>(effective);
        } else {
            for(std::size_t i = effective; i > start.value(); --i) {
                if(text[i - 1] == needle) {
                    result = static_cast<std::uint32_t>(i - 1);
                    break;
                }
            }
        }
    }
    invocation.set_result_u32(result);
    return Result<void>::success();
}

namespace {

// m*lib UTF8 decoder truth (lib/mlib/m-string.h m_str1ng_utf8_decode):
// branchless state machine over internal state values 0/8/16/24/32, driven
// by the count of leading one-bits of the input byte. The transition table
// is a string literal whose NUL terminator is index 40 — reachable exactly
// when state == ERROR(32) and the byte is 0xFF (type 8) — so the table is
// reproduced with that terminator entry to stay bit-faithful.
constexpr char utf8_state_tab[41] = {
    '\000', '\040', '\010', '\020', '\030', '\040', '\040', '\040',
    '\040', '\000', '\040', '\040', '\040', '\040', '\040', '\040',
    '\040', '\010', '\040', '\040', '\040', '\040', '\040', '\040',
    '\040', '\020', '\040', '\040', '\040', '\040', '\040', '\040',
    '\040', '\040', '\040', '\040', '\040', '\040', '\040', '\040',
    '\000'};

constexpr std::uint32_t m_utf8_starting = 0;
constexpr std::uint32_t m_utf8_error = 32;

void utf8_decode_step(char c, std::uint32_t& state, std::uint32_t& unicode) {
    const auto byte = static_cast<unsigned char>(c);
    unsigned type = 0;
    while(type < 8 && (byte & (0x80u >> type)) != 0) ++type;
    const std::uint32_t mask1 = state != m_utf8_starting ? 0xffffffffu : 0u;
    const std::uint32_t mask2 = 0xffu >> type;
    unicode = ((unicode << 6) & mask1) | (static_cast<std::uint32_t>(byte) & mask2);
    state = static_cast<std::uint32_t>(utf8_state_tab[state + type]) & 0xffu;
}

// FuriStringUTF8State is a plain C enum 0..4 (Starting/Decoding1/2/3/Error);
// the firmware converts to the m*lib spacing at the wrapper boundary.
std::uint32_t furi_state_to_m(std::uint32_t furi_state) {
    switch(furi_state) {
    case 0: return 0;
    case 1: return 8;
    case 2: return 16;
    case 3: return 24;
    default: return 32;
    }
}

std::uint32_t m_state_to_furi(std::uint32_t m_state) {
    switch(m_state) {
    case 0: return 0;
    case 8: return 1;
    case 16: return 2;
    case 24: return 3;
    default: return 4;
    }
}

} // namespace

Result<void> FuriService::string_utf8_decode(ApiInvocation& invocation) {
    // furi/core/string.h: void furi_string_utf8_decode(
    //     char c, FuriStringUTF8State* state, FuriStringUnicodeValue* unicode)
    // ABI trap (4.2.11 class): under -fshort-enums FuriStringUTF8State is a
    // ONE-BYTE object — empirically confirmed in hangman.fap, whose frame
    // places state at an unaligned address one byte below the 4-aligned
    // u32 unicode. Reading/writing u32 here pulls the unicode bytes into the
    // state value (decode instantly enters ERROR) and clobbers the caller's
    // unicode on writeback. unicode stays a full u32.
    auto ch = arg(invocation, 0);
    auto state_ptr = arg(invocation, 1);
    auto unicode_ptr = arg(invocation, 2);
    if(!ch || !state_ptr || !unicode_ptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "utf8_decode args"));
    }
    auto state_bytes = invocation.memory().read(GuestPtr{state_ptr.value()}, 1);
    if(!state_bytes) return Result<void>::failure(state_bytes.error());
    auto unicode = invocation.memory().read_u32(GuestPtr{unicode_ptr.value()});
    if(!unicode) return Result<void>::failure(unicode.error());
    std::uint32_t m_state = furi_state_to_m(static_cast<std::uint32_t>(state_bytes.value()[0]));
    std::uint32_t u = unicode.value();
    utf8_decode_step(static_cast<char>(ch.value() & 0xffu), m_state, u);
    const std::array<std::byte, 1> state_out{
        static_cast<std::byte>(m_state_to_furi(m_state) & 0xffu)};
    auto state_written = invocation.memory().write(
        GuestPtr{state_ptr.value()}, std::span<const std::byte>(state_out.data(), state_out.size()));
    if(!state_written) return state_written;
    auto unicode_written = invocation.memory().write_u32(GuestPtr{unicode_ptr.value()}, u);
    if(!unicode_written) return unicode_written;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::string_utf8_length(ApiInvocation& invocation) {
    // m_str1ng_utf8_length over the cstring: counts every byte after which
    // the machine is back in STARTING, SIZE_MAX on decode error. Incomplete
    // trailing sequences simply do not count — no error at end of string.
    auto text = read_string_object(arg(invocation, 0).value(), invocation.memory());
    if(!text) return Result<void>::failure(text.error());
    std::uint32_t state = m_utf8_starting;
    std::uint32_t unicode = 0;
    std::uint32_t count = 0;
    bool error = false;
    for(char c : text.value()) {
        if(c == '\0') break; // cstring semantics
        utf8_decode_step(c, state, unicode);
        if(state == m_utf8_error) {
            error = true;
            break;
        }
        if(state == m_utf8_starting) ++count;
    }
    invocation.set_result_u32(error ? 0xffffffffu : count);
    return Result<void>::success();
}

Result<void> FuriService::strint_to_uint64(ApiInvocation& invocation) {
    // lib/toolbox/strint.c truth: StrintParseError strint_to_uint64(
    //     const char* str, char** end, uint64_t* out, uint8_t base)
    // unsigned monomorphization: a leading '-' is a sign error, the positive
    // limit is UINT64_MAX. On any error end/out stay unaltered.
    auto str_ptr = arg(invocation, 0);
    auto end_ptr = arg(invocation, 1);
    auto out_ptr = arg(invocation, 2);
    auto base_arg = arg(invocation, 3);
    if(!str_ptr || !end_ptr || !out_ptr || !base_arg) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "strint args"));
    }
    std::string input;
    if(str_ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{str_ptr.value()});
        if(!read) return Result<void>::failure(read.error());
        input = std::move(read.value());
    }
    const char* const data = input.c_str();
    std::size_t pos = 0;
    // skip whitespace: '\t'..'\r' or ' '
    while(pos < input.size() &&
          ((data[pos] >= '\t' && data[pos] <= '\r') || data[pos] == ' ')) {
        ++pos;
    }
    // read sign
    bool negative = false;
    if(pos < input.size() && (data[pos] == '+' || data[pos] == '-')) {
        negative = data[pos] == '-';
        ++pos;
    }
    constexpr std::uint32_t error_sign = 1;
    constexpr std::uint32_t error_absent = 2;
    constexpr std::uint32_t error_overflow = 3;
    auto finish = [&](std::uint32_t code) {
        invocation.set_result_u32(code);
        return Result<void>::success();
    };
    if(pos < input.size() && (data[pos] == '+' || data[pos] == '-')) return finish(error_sign);
    if(negative) return finish(error_sign); // max_abs_negative == 0 for uint64

    // infer base: prefixes are consumed even when an explicit base overrides
    // the inferred one (firmware quirk, strncasecmp for the x/b letter).
    std::uint32_t inferred_base = 0;
    if(input.size() - pos >= 2 && data[pos] == '0' &&
       (data[pos + 1] == 'x' || data[pos + 1] == 'X')) {
        inferred_base = 16;
        pos += 2;
    } else if(input.size() - pos >= 2 && data[pos] == '0' &&
              (data[pos + 1] == 'b' || data[pos + 1] == 'B')) {
        inferred_base = 2;
        pos += 2;
    } else if(pos < input.size() && data[pos] == '0') {
        inferred_base = 8;
        ++pos;
    } else {
        inferred_base = 10;
    }
    std::uint64_t base = base_arg.value() & 0xffu;
    if(base == 0) base = inferred_base;

    // read digits against the UINT64_MAX limit
    const std::uint64_t limit = 0xffffffffffffffffull;
    std::uint64_t result = 0;
    std::size_t read_total = 0;
    bool overflow = false;
    {
        const std::uint64_t mul_limit = limit / base;
        while(pos < input.size()) {
            const char digit = data[pos];
            int digit_value;
            if(digit >= '0' && digit <= '9') {
                digit_value = digit - '0';
            } else if(digit >= 'A' && digit <= 'Z') {
                digit_value = digit - 'A' + 10;
            } else if(digit >= 'a' && digit <= 'z') {
                digit_value = digit - 'a' + 10;
            } else {
                break;
            }
            if(static_cast<std::uint64_t>(digit_value) >= base) break;
            if(result > mul_limit) {
                overflow = true;
                break;
            }
            result *= base;
            if(result > limit - static_cast<std::uint64_t>(digit_value)) {
                overflow = true;
                break;
            }
            result += static_cast<std::uint64_t>(digit_value);
            ++read_total;
            ++pos;
        }
    }
    if(overflow) return finish(error_overflow);
    if(read_total == 0) {
        if(inferred_base == 8) {
            result = 0; // the input was just a single zero
        } else {
            return finish(error_absent);
        }
    }
    if(out_ptr.value() != 0) {
        const std::array<std::byte, 8> bytes{
            static_cast<std::byte>(result & 0xffu),
            static_cast<std::byte>((result >> 8u) & 0xffu),
            static_cast<std::byte>((result >> 16u) & 0xffu),
            static_cast<std::byte>((result >> 24u) & 0xffu),
            static_cast<std::byte>((result >> 32u) & 0xffu),
            static_cast<std::byte>((result >> 40u) & 0xffu),
            static_cast<std::byte>((result >> 48u) & 0xffu),
            static_cast<std::byte>((result >> 56u) & 0xffu)};
        auto written = invocation.memory().write(
            GuestPtr{out_ptr.value()}, std::span<const std::byte>(bytes.data(), bytes.size()));
        if(!written) return written;
    }
    if(end_ptr.value() != 0) {
        auto written = invocation.memory().write_u32(
            GuestPtr{end_ptr.value()}, str_ptr.value() + static_cast<std::uint32_t>(pos));
        if(!written) return written;
    }
    return finish(0);
}

} // namespace narval
