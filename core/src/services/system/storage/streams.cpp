// Storage module — mechanical depth-aware split of the former
// monolithic storage_service.cpp; class unchanged, behavior identical.
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <sstream>
#include <fstream>
#include <narval/services/system/storage_service.h>
#include <narval/services/kernel/guest_printf.h>
#include <narval/memory/guest_string.h>
#include <narval/services/kernel/furi_service.h>
#include <optional>
#include <system_error>
#include "storage_internal.h"

namespace narval {

Result<std::shared_ptr<StorageService::StreamObject>> StorageService::stream_from(ApiInvocation& invocation, std::size_t index) {
    auto handle = arg(invocation, index);
    if(!handle) return Result<std::shared_ptr<StreamObject>>::failure(handle.error());
    auto object = handles_->get<StreamObject>(handle.value());
    if(object == nullptr) {
        return Result<std::shared_ptr<StreamObject>>::failure(Error::make(
            ErrorCode::InvalidArgument, "invalid stream handle"));
    }
    return Result<std::shared_ptr<StreamObject>>::success(object);
}

void StorageService::stream_flush(const std::shared_ptr<StreamObject>& stream) {
    if(!stream->dirty || !stream->writable || stream->backing_file.empty()) return;
    std::error_code error;
    std::filesystem::create_directories(stream->backing_file.parent_path(), error);
    std::ofstream out(stream->backing_file, std::ios::binary | std::ios::trunc);
    if(out) {
        out.write(reinterpret_cast<const char*>(stream->buffer.data()),
            static_cast<std::streamsize>(stream->buffer.size()));
    }
    stream->dirty = false;
}

Result<void> StorageService::stream_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto object = handles_->get<StreamObject>(handle.value());
    if(object) stream_flush(object);
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> StorageService::stream_clean(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    stream.value()->buffer.clear();
    stream.value()->position = 0;
    stream.value()->dirty = stream.value()->writable;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::stream_eof(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    invocation.set_result_u32(stream.value()->position >= stream.value()->buffer.size() ? 1 : 0);
    return Result<void>::success();
}

bool StorageService::stream_seek_object(StreamObject& stream, std::int32_t offset, std::uint32_t offset_type) {
    // Verified against firmware/lib/toolbox/stream/stream.h:14-18:
    // StreamOffsetFromCurrent=0, StreamOffsetFromStart=1,
    // StreamOffsetFromEnd=2. Both file_stream.c:87-119 and
    // string_stream.c:62-98 clamp failed negative seeks to 0 and failed
    // past-end seeks to size, returning false in either case.
    std::int64_t base = 0;
    if(offset_type == 0) base = static_cast<std::int64_t>(stream.position);
    else if(offset_type == 1) base = 0;
    else if(offset_type == 2) base = static_cast<std::int64_t>(stream.buffer.size());
    else {
        return false;
    }

    const std::int64_t target = base + static_cast<std::int64_t>(offset);
    if(target < 0) {
        stream.position = 0;
        return false;
    }
    if(target > static_cast<std::int64_t>(stream.buffer.size())) {
        stream.position = stream.buffer.size();
        return false;
    }
    stream.position = static_cast<std::size_t>(target);
    return true;
}

Result<void> StorageService::stream_seek(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    auto offset = arg(invocation, 1);
    auto type = arg(invocation, 2);
    if(!offset || !type) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "seek args"));
    const bool result = stream_seek_object(
        *stream.value(), static_cast<std::int32_t>(offset.value()), type.value());
    invocation.set_result_u32(result ? 1 : 0);
    return Result<void>::success();
}

Result<void> StorageService::stream_seek_to_char(ApiInvocation& invocation) {
    // Signature verified in firmware/targets/f7/api_symbols.csv:3453
    // (bool stream_seek_to_char(Stream*, char, StreamDirection)). Semantics
    // verified against firmware/lib/toolbox/stream/stream.h:20-22 and
    // stream.c:29-105. StreamDirectionForward=0 starts searching at the
    // SECOND character (it seeks +1 before reading); StreamDirectionBackward=1
    // searches only characters strictly before the input position. Failure
    // restores the original position.
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    auto c_arg = arg(invocation, 1);
    auto direction = arg(invocation, 2);
    if(!c_arg || !direction) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "seek to char args"));
    }

    auto* object = stream.value().get();
    const std::size_t old_position = object->position;
    const char needle = static_cast<char>(c_arg.value() & 0xff);
    bool found = false;

    if(direction.value() == 0) {
        if(stream_seek_object(*object, 1, 0)) {
            for(std::size_t i = object->position; i < object->buffer.size(); ++i) {
                if(static_cast<char>(object->buffer[i]) == needle) {
                    object->position = i;
                    found = true;
                    break;
                }
            }
        }
    } else if(direction.value() == 1) {
        if(object->position != 0 && object->position <= object->buffer.size()) {
            for(std::size_t i = object->position; i-- > 0;) {
                if(static_cast<char>(object->buffer[i]) == needle) {
                    object->position = i;
                    found = true;
                    break;
                }
            }
        }
    }

    if(!found) {
        object->position = old_position;
    }
    invocation.set_result_u32(found ? 1 : 0);
    return Result<void>::success();
}

Result<void> StorageService::stream_tell(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    invocation.set_result_u32(static_cast<std::uint32_t>(stream.value()->position));
    return Result<void>::success();
}

Result<void> StorageService::stream_size(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    invocation.set_result_u32(static_cast<std::uint32_t>(stream.value()->buffer.size()));
    return Result<void>::success();
}

Result<void> StorageService::stream_write(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    auto data_ptr = arg(invocation, 1);
    auto size = arg(invocation, 2);
    if(!data_ptr || !size) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "write args"));
    auto bytes = invocation.memory().read(GuestPtr{data_ptr.value()}, size.value());
    if(!bytes) return Result<void>::failure(bytes.error());
    auto* object = stream.value().get();
    const std::size_t end = object->position + bytes.value().size();
    if(end > object->buffer.size()) object->buffer.resize(end);
    std::copy(bytes.value().begin(), bytes.value().end(), object->buffer.begin() + static_cast<std::ptrdiff_t>(object->position));
    object->position = end;
    object->dirty = object->writable;
    invocation.set_result_u32(static_cast<std::uint32_t>(bytes.value().size()));
    return Result<void>::success();
}

Result<void> StorageService::stream_read(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    auto data_ptr = arg(invocation, 1);
    auto count = arg(invocation, 2);
    if(!data_ptr || !count) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "read args"));
    auto* object = stream.value().get();
    const std::size_t available = object->position < object->buffer.size()
        ? object->buffer.size() - object->position : 0;
    const std::size_t to_read = std::min<std::size_t>(count.value(), available);
    if(to_read > 0) {
        auto written = invocation.memory().write(
            GuestPtr{data_ptr.value()},
            std::span<const std::byte>(object->buffer.data() + object->position, to_read));
        if(!written) return Result<void>::failure(written.error());
    }
    object->position += to_read;
    invocation.set_result_u32(static_cast<std::uint32_t>(to_read));
    return Result<void>::success();
}

Result<void> StorageService::stream_read_line(ApiInvocation& invocation) {
    // Firmware reads through skipping \r and stops after consuming the \n
    // itself — the newline is included in the result string.
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    auto string_handle = arg(invocation, 1);
    if(!string_handle) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "read line args"));
    auto* object = stream.value().get();
    std::string line;
    bool hit_newline = false;
    while(object->position < object->buffer.size()) {
        const char c = static_cast<char>(object->buffer[object->position]);
        object->position += 1;
        if(c == '\r') continue;
        line.push_back(c);
        if(c == '\n') {
            hit_newline = true;
            break;
        }
    }
    if(line.empty() && !hit_newline) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    bool written = false;
    if(string_writer_) {
        written = string_writer_(string_handle.value(), line, invocation.memory());
    }
    invocation.set_result_u32(written ? 1 : 0);
    return Result<void>::success();
}

Result<void> StorageService::stream_rewind(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    stream.value()->position = 0;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::stream_write_char(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    auto c = arg(invocation, 1);
    if(!c) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "write char args"));
    auto* object = stream.value().get();
    const std::size_t end = object->position + 1;
    if(end > object->buffer.size()) object->buffer.resize(end);
    object->buffer[object->position] = static_cast<std::byte>(c.value() & 0xff);
    object->position = end;
    object->dirty = object->writable;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::stream_write_cstring(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    auto str_ptr = arg(invocation, 1);
    if(!str_ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "write cstring args"));
    auto text = read_guest_cstring(invocation.memory(), GuestPtr{str_ptr.value()});
    if(!text) return Result<void>::failure(text.error());
    auto* object = stream.value().get();
    const std::size_t end = object->position + text.value().size();
    if(end > object->buffer.size()) object->buffer.resize(end);
    for(std::size_t i = 0; i < text.value().size(); ++i) {
        object->buffer[object->position + i] = static_cast<std::byte>(text.value()[i]);
    }
    object->position = end;
    object->dirty = object->writable;
    invocation.set_result_u32(static_cast<std::uint32_t>(text.value().size()));
    return Result<void>::success();
}

Result<void> StorageService::stream_copy(ApiInvocation& invocation) {
    auto from = stream_from(invocation, 0);
    auto to = stream_from(invocation, 1);
    if(!from) return Result<void>::failure(from.error());
    if(!to) return Result<void>::failure(to.error());
    auto size = arg(invocation, 2);
    if(!size) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "copy args"));
    auto* source = from.value().get();
    auto* target = to.value().get();
    const std::size_t available = source->position < source->buffer.size()
        ? source->buffer.size() - source->position : 0;
    const std::size_t count = std::min<std::size_t>(size.value(), available);
    const std::size_t end = target->position + count;
    if(end > target->buffer.size()) target->buffer.resize(end);
    std::copy(source->buffer.begin() + static_cast<std::ptrdiff_t>(source->position),
        source->buffer.begin() + static_cast<std::ptrdiff_t>(source->position + count),
        target->buffer.begin() + static_cast<std::ptrdiff_t>(target->position));
    source->position += count;
    target->position = end;
    target->dirty = target->writable;
    invocation.set_result_u32(static_cast<std::uint32_t>(count));
    return Result<void>::success();
}

Result<void> StorageService::file_stream_alloc(ApiInvocation& invocation) {
    auto object = std::make_shared<StreamObject>();
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> StorageService::string_stream_alloc(ApiInvocation& invocation) {
    auto object = std::make_shared<StreamObject>();
    object->writable = true;
    object->open = true;
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> StorageService::file_stream_open(ApiInvocation& invocation) {
    auto stream = stream_from(invocation, 0);
    if(!stream) return Result<void>::failure(stream.error());
    auto path_ptr = arg(invocation, 1);
    auto access = arg(invocation, 2);
    auto open_mode = arg(invocation, 3);
    if(!path_ptr || !access || !open_mode) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "file stream open args"));
    }
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path) return Result<void>::failure(path.error());
    auto resolved = vfs_->resolve(path.value());
    auto* object = stream.value().get();
    if(!resolved) {
        object->error = fse_invalid_parameter;
        invocation.set_result_u32(0);
        return Result<void>::success();
    }

    const bool want_write = (access.value() & fsam_write) != 0;
    const bool exists = std::filesystem::exists(resolved.value());
    // FSOM: 0 open existing, 2 open always, 4 append, 8 create new, 16 create always.
    bool load_content = exists;
    if(open_mode.value() == 16) load_content = false;               // create always truncates
    if(open_mode.value() == 8 && exists) {                          // create new must not exist
        object->error = fse_exist;
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    if(open_mode.value() == 0 && !exists) {                         // open existing must exist
        object->error = fse_not_exist;
        invocation.set_result_u32(0);
        return Result<void>::success();
    }

    object->buffer.clear();
    if(load_content) {
        std::ifstream in(resolved.value(), std::ios::binary);
        if(in) {
            in.seekg(0, std::ios::end);
            const auto length = in.tellg();
            in.seekg(0, std::ios::beg);
            object->buffer.resize(static_cast<std::size_t>(length));
            in.read(reinterpret_cast<char*>(object->buffer.data()), length);
        }
    }
    object->backing_file = resolved.value();
    object->writable = want_write;
    object->open = true;
    object->dirty = false;
    object->position = (open_mode.value() == 4) ? object->buffer.size() : 0;
    object->error = 0;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::file_stream_close(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    stream_flush(stream.value());
    stream.value()->open = false;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> StorageService::file_stream_get_error(ApiInvocation& invocation) {
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    invocation.set_result_u32(stream.value()->error);
    return Result<void>::success();
}




// ---- saved_struct --------------------------------------------------------
// Firmware framing: u8 magic, u8 version, u8 flags, u8 padding, u32 unix
// timestamp, then the raw struct bytes. The format is self-consistent — apps
// only ever read back what they wrote themselves.

Result<void> StorageService::stream_write_format(ApiInvocation& invocation) {
    // stream_write_format(Stream*, format, ...) — printf-family variadic:
    // format lives at arg1, variadic payload starts at arg2.
    auto stream = stream_from(invocation);
    if(!stream) return Result<void>::failure(stream.error());
    auto format_ptr = invocation.arg32(1);
    if(!format_ptr) return Result<void>::failure(format_ptr.error());
    auto formatted = format_guest_printf(invocation, GuestPtr{format_ptr.value()}, 2);
    if(!formatted) return Result<void>::failure(formatted.error());
    auto* object = stream.value().get();
    const std::string& text = formatted.value();
    const std::size_t end = object->position + text.size();
    if(end > object->buffer.size()) object->buffer.resize(end);
    for(std::size_t i = 0; i < text.size(); ++i) {
        object->buffer[object->position + i] = static_cast<std::byte>(text[i]);
    }
    object->position = end;
    object->dirty = object->writable;
    invocation.set_result_u32(static_cast<std::uint32_t>(text.size()));
    return Result<void>::success();
}

// ---- keys_dict ---------------------------------------------------------------

} // namespace narval
