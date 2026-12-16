#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <narval/services/furi_service.h>

#include <narval/memory/guest_string.h>
#include <narval/services/guest_printf.h>
#include <utility>
#include <vector>

/** Synchronization module: mutexes, semaphores, queues, event flags, stream buffers, bit buffers — the furi/core/kernel seam for waitables. */
#include "furi_internal.h"

namespace narval {
Result<void> FuriService::mutex_alloc(ApiInvocation& invocation) {
    auto type = arg(invocation, 0);
    if(!type) return Result<void>::failure(type.error());
    auto object = std::make_shared<MutexObject>();
    object->type = type.value();
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> FuriService::mutex_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::mutex_acquire(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto mutex = handles_->get<MutexObject>(handle.value());
    const std::uint32_t caller_key = invocation.cpu().sp & ~0xfffu;
    if(mutex == nullptr) {
        invocation.set_result_u32(status_parameter);
    } else if(mutex->locked && mutex->type == 1 && mutex->owner_key == caller_key) {
        mutex->recursion += 1;
        invocation.set_result_u32(status_ok);
    } else if(mutex->locked) {
        auto timeout = arg(invocation, 1);
        if(timeout && timeout.value() == 0) {
            invocation.set_result_u32(status_timeout);
        } else {
            WaitDescriptor wait;
            wait.reason = WaitReason::MutexLocked;
            wait.object_handle = handle.value();
            if(timeout && timeout.value() != wait_forever) {
                wait.wake_tick = current_tick_ + timeout.value();
            }
            mutex->waiters += 1;
            if(std::getenv("NARVAL_TRACE_MUTEX") != nullptr) {
                fprintf(stderr, "[mutex] block handle=%u waiters=%u sp=%08x\n",
                    handle.value(), mutex->waiters, invocation.cpu().sp);
            }
            invocation.request_block(wait, status_timeout);
        }
    } else {
        mutex->locked = true;
        mutex->owner_key = caller_key;
        mutex->recursion = 0;
        invocation.set_result_u32(status_ok);
    }
    return Result<void>::success();
}

Result<void> FuriService::mutex_release(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto mutex = handles_->get<MutexObject>(handle.value());
    if(mutex == nullptr) {
        invocation.set_result_u32(status_parameter);
    } else if(mutex->locked && mutex->recursion > 0) {
        mutex->recursion -= 1;
        invocation.set_result_u32(status_ok);
    } else {
        if(mutex->waiters > 0) {
            mutex->handoff = true;
        } else {
            mutex->locked = false;
            mutex->owner_key = 0;
        }
        if(std::getenv("NARVAL_TRACE_MUTEX") != nullptr) {
            fprintf(stderr, "[mutex] release handle=%u waiters=%u handoff=%d\n",
                handle.value(), mutex->waiters, mutex->handoff ? 1 : 0);
        }
        invocation.set_result_u32(status_ok);
    }
    return Result<void>::success();
}

Result<void> FuriService::semaphore_alloc(ApiInvocation& invocation) {
    // Firmware: furi_semaphore_alloc(max_count, initial_count).
    auto max_count = arg(invocation, 0);
    auto initial = arg(invocation, 1);
    if(!max_count || !initial) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "semaphore alloc args"));
    auto object = std::make_shared<SemaphoreObject>();
    object->max_count = max_count.value();
    object->count = std::min(initial.value(), max_count.value());
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> FuriService::semaphore_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::semaphore_acquire(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto semaphore = handles_->get<SemaphoreObject>(handle.value());
    if(semaphore == nullptr) {
        invocation.set_result_u32(status_parameter);
    } else if(semaphore->count > 0) {
        semaphore->count -= 1;
        invocation.set_result_u32(status_ok);
    } else {
        auto timeout = arg(invocation, 1);
        if(timeout && timeout.value() == 0) {
            invocation.set_result_u32(status_timeout);
        } else {
            WaitDescriptor wait;
            wait.reason = WaitReason::SemaphoreUnavailable;
            wait.object_handle = handle.value();
            if(timeout && timeout.value() != wait_forever) {
                wait.wake_tick = current_tick_ + timeout.value();
            }
            invocation.request_block(wait, status_timeout);
        }
    }
    return Result<void>::success();
}

Result<void> FuriService::semaphore_release(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto semaphore = handles_->get<SemaphoreObject>(handle.value());
    if(semaphore == nullptr) {
        invocation.set_result_u32(status_parameter);
    } else {
        // Firmware semantics: release beyond max_count is an error in the
        // debug build and a silent saturation in release — saturating keeps
        // misbehaving guests alive without corrupting the count.
        if(semaphore->count < semaphore->max_count) {
            semaphore->count += 1;
        }
        invocation.set_result_u32(status_ok);
    }
    return Result<void>::success();
}

Result<void> FuriService::semaphore_get_count(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto semaphore = handles_->get<SemaphoreObject>(handle.value());
    invocation.set_result_u32(semaphore == nullptr ? 0 : semaphore->count);
    return Result<void>::success();
}

Result<void> FuriService::queue_alloc(ApiInvocation& invocation) {
    auto count = arg(invocation, 0);
    if(!count) return Result<void>::failure(count.error());
    auto size = arg(invocation, 1);
    if(!size) return Result<void>::failure(size.error());
    if(count.value() == 0 || size.value() == 0 || size.value() > 4096) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto object = std::make_shared<MessageQueueObject>();
    object->capacity = count.value();
    object->message_size = size.value();
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> FuriService::queue_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::queue_put(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto message_ptr = arg(invocation, 1);
    if(!message_ptr) return Result<void>::failure(message_ptr.error());
    auto queue = handles_->get<MessageQueueObject>(handle.value());
    if(queue == nullptr) {
        invocation.set_result_u32(status_parameter);
        return Result<void>::success();
    }
    if(queue->messages.size() >= queue->capacity) {
        auto timeout = arg(invocation, 2);
        if(!timeout || timeout.value() == 0) {
            if(std::getenv("NARVAL_TRACE_QUEUE") != nullptr) {
                fprintf(stderr, "[queue] put-drop handle=%u capacity=%u\n",
                    handle.value(), queue->capacity);
            }
            invocation.set_result_u32(status_timeout);
            return Result<void>::success();
        }
        WaitDescriptor wait;
        wait.reason = WaitReason::MessageQueueFull;
        wait.object_handle = handle.value();
        if(timeout.value() != wait_forever) {
            wait.wake_tick = current_tick_ + timeout.value();
        }
        invocation.request_block(wait, status_timeout);
        return Result<void>::success();
    }
    auto bytes = invocation.memory().read(GuestPtr{message_ptr.value()}, queue->message_size);
    if(!bytes) return Result<void>::failure(bytes.error());
    if(std::getenv("NARVAL_TRACE_QUEUE") != nullptr) {
        fprintf(stderr, "[queue] put handle=%u size=%zu\n", handle.value(), queue->messages.size());
    }
    queue->messages.push_back(std::move(bytes.value()));
    while(queue->power_api && !queue->messages.empty()) {
        auto message = std::move(queue->messages.front());
        queue->messages.pop_front();
        process_power_api_message(message, invocation);
    }
    invocation.set_result_u32(status_ok);
    return Result<void>::success();
}

Result<void> FuriService::queue_get(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto message_ptr = arg(invocation, 1);
    if(!message_ptr) return Result<void>::failure(message_ptr.error());
    auto queue = handles_->get<MessageQueueObject>(handle.value());
    if(queue == nullptr) {
        invocation.set_result_u32(status_parameter);
        return Result<void>::success();
    }
    if(queue->messages.empty()) {
        auto timeout = arg(invocation, 2);
        if(!timeout || timeout.value() == 0) {
            invocation.set_result_u32(status_timeout);
            return Result<void>::success();
        }
        WaitDescriptor wait;
        wait.reason = WaitReason::MessageQueueEmpty;
        wait.object_handle = handle.value();
        if(timeout.value() != wait_forever) {
            wait.wake_tick = current_tick_ + timeout.value();
        }
        invocation.request_block(wait, status_timeout);
        return Result<void>::success();
    }
    auto written = invocation.memory().write(GuestPtr{message_ptr.value()}, queue->messages.front());
    if(!written) return written;
    if(std::getenv("NARVAL_TRACE_QUEUE") != nullptr) {
        const auto& msg = queue->messages.front();
        fprintf(stderr, "[queue] direct-deliver handle=%u msg=", handle.value());
        for(const auto b : msg) fprintf(stderr, "%02x", static_cast<unsigned>(static_cast<std::uint8_t>(b)));
        fprintf(stderr, "\n");
    }
    queue->messages.pop_front();
    invocation.set_result_u32(status_ok);
    return Result<void>::success();
}

Result<void> FuriService::stream_buffer_alloc(ApiInvocation& invocation) {
    auto size = arg(invocation, 0);
    auto trigger = arg(invocation, 1);
    if(!size || !trigger) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "stream alloc args"));
    auto object = std::make_shared<StreamBufferObject>();
    object->buffer.resize(size.value() == 0 ? 1 : size.value());
    object->trigger_level = trigger.value() == 0 ? 1 : trigger.value();
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> FuriService::stream_buffer_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::stream_buffer_send(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto data_ptr = arg(invocation, 1);
    auto length = arg(invocation, 2);
    if(!handle || !data_ptr || !length) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "stream send args"));
    auto stream = handles_->get<StreamBufferObject>(handle.value());
    if(!stream) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid stream"));
    const std::size_t capacity = stream->buffer.size();
    const std::size_t space = capacity - stream->length;
    const std::size_t to_copy = std::min<std::size_t>(space, length.value());
    if(to_copy == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto bytes = invocation.memory().read(GuestPtr{data_ptr.value()}, static_cast<std::uint32_t>(to_copy));
    if(!bytes) return Result<void>::failure(bytes.error());
    for(std::size_t i = 0; i < to_copy; ++i) {
        stream->buffer[stream->write_pos] = static_cast<std::uint8_t>(bytes.value()[i]);
        stream->write_pos = (stream->write_pos + 1) % capacity;
    }
    stream->length += to_copy;
    invocation.set_result_u32(static_cast<std::uint32_t>(to_copy));
    return Result<void>::success();
}

Result<void> FuriService::stream_buffer_receive(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto data_ptr = arg(invocation, 1);
    auto length = arg(invocation, 2);
    if(!handle || !data_ptr || !length) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "stream receive args"));
    auto stream = handles_->get<StreamBufferObject>(handle.value());
    if(!stream) {
        // Serial-less backend: apps poll a stream that was never wired up
        // (uart rx is an empty backend). Report no data instead of killing
        // the whole app on a field it never initialized.
        invocation.set_result_u32(0);
        return Result<void>::success();
    }

    if(stream->length < stream->trigger_level) {
        WaitDescriptor wait;
        wait.reason = WaitReason::StreamReceive;
        wait.object_handle = handle.value();
        auto timeout = arg(invocation, 3);
        if(timeout && timeout.value() != 0xffffffffu) wait.wake_tick = current_tick_ + timeout.value();
        invocation.request_block(wait, 0);
        return Result<void>::success();
    }

    const std::size_t capacity = stream->buffer.size();
    const std::size_t to_copy = std::min<std::size_t>(stream->length, length.value());
    std::vector<std::byte> out(to_copy, std::byte{0});
    for(std::size_t i = 0; i < to_copy; ++i) {
        out[i] = static_cast<std::byte>(stream->buffer[stream->read_pos]);
        stream->read_pos = (stream->read_pos + 1) % capacity;
    }
    stream->length -= to_copy;
    if(to_copy > 0) {
        auto written = invocation.memory().write(GuestPtr{data_ptr.value()}, std::span<const std::byte>(out.data(), out.size()));
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(static_cast<std::uint32_t>(to_copy));
    return Result<void>::success();
}

Result<void> FuriService::stream_buffer_reset(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto stream = handles_->get<StreamBufferObject>(handle.value());
    if(stream) {
        stream->read_pos = 0;
        stream->write_pos = 0;
        stream->length = 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::stream_buffer_bytes_available(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto stream = handles_->get<StreamBufferObject>(handle.value());
    invocation.set_result_u32(stream ? static_cast<std::uint32_t>(stream->length) : 0);
    return Result<void>::success();
}

Result<void> FuriService::stream_buffer_spaces_available(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto stream = handles_->get<StreamBufferObject>(handle.value());
    invocation.set_result_u32(stream ? static_cast<std::uint32_t>(stream->buffer.size() - stream->length) : 0);
    return Result<void>::success();
}

Result<void> FuriService::stream_buffer_is_full(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto stream = handles_->get<StreamBufferObject>(handle.value());
    invocation.set_result_u32(stream && stream->length >= stream->buffer.size() ? 1 : 0);
    return Result<void>::success();
}

Result<void> FuriService::stream_buffer_is_empty(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto stream = handles_->get<StreamBufferObject>(handle.value());
    invocation.set_result_u32(!stream || stream->length == 0 ? 1 : 0);
    return Result<void>::success();
}

Result<void> FuriService::stream_buffer_set_trigger_level(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto level = arg(invocation, 1);
    if(!handle || !level) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "trigger args"));
    auto stream = handles_->get<StreamBufferObject>(handle.value());
    if(stream) stream->trigger_level = level.value() == 0 ? 1 : level.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::event_flag_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<EventFlagObject>()));
    return Result<void>::success();
}

Result<void> FuriService::event_flag_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::event_flag_set(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto flags = arg(invocation, 1);
    if(!handle || !flags) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "event flag set args"));
    auto object = handles_->get<EventFlagObject>(handle.value());
    if(object == nullptr) {
        invocation.set_result_u32(static_cast<std::uint32_t>(-4));
        return Result<void>::success();
    }
    object->flags |= flags.value();
    invocation.set_result_u32(object->flags);
    return Result<void>::success();
}

Result<void> FuriService::event_flag_get(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto object = handles_->get<EventFlagObject>(handle.value());
    invocation.set_result_u32(object != nullptr ? object->flags : static_cast<std::uint32_t>(-4));
    return Result<void>::success();
}

Result<void> FuriService::event_flag_clear(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto flags = arg(invocation, 1);
    if(!handle || !flags) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "event flag clear args"));
    auto object = handles_->get<EventFlagObject>(handle.value());
    if(object == nullptr) {
        invocation.set_result_u32(static_cast<std::uint32_t>(-4));
        return Result<void>::success();
    }
    object->flags &= ~flags.value();
    invocation.set_result_u32(object->flags);
    return Result<void>::success();
}

Result<void> FuriService::event_flag_wait(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto flags = arg(invocation, 1);
    auto options = arg(invocation, 2);
    auto timeout = arg(invocation, 3);
    if(!handle || !flags || !options || !timeout) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "event flag wait args"));
    }
    auto object = handles_->get<EventFlagObject>(handle.value());
    if(object == nullptr) {
        invocation.set_result_u32(static_cast<std::uint32_t>(-4));
        return Result<void>::success();
    }
    const bool wait_all = (options.value() & 0x2u) != 0;
    const bool matched = wait_all
        ? (object->flags & flags.value()) == flags.value()
        : (object->flags & flags.value()) != 0;
    if(matched) {
        const std::uint32_t result = object->flags & flags.value();
        if((options.value() & 0x4u) == 0) object->flags &= ~flags.value(); // FuriFlagNoClear
        invocation.set_result_u32(result);
        return Result<void>::success();
    }
    if(timeout.value() == 0) {
        invocation.set_result_u32(status_timeout);
        return Result<void>::success();
    }
    object->wait_mask = flags.value();
    object->wait_options = options.value();
    WaitDescriptor wait;
    wait.reason = WaitReason::EventFlag;
    wait.object_handle = handle.value();
    if(timeout.value() != 0xffffffffu) wait.wake_tick = current_tick_ + timeout.value();
    invocation.request_block(wait, status_timeout);
    return Result<void>::success();
}

Result<void> FuriService::queue_get_count(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto queue = handles_->get<MessageQueueObject>(handle.value());
    if(queue == nullptr) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const bool space = std::string(invocation.placement().name).find("space") != std::string::npos;
    invocation.set_result_u32(static_cast<std::uint32_t>(
        space ? queue->capacity - queue->messages.size() : queue->messages.size()));
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_alloc(ApiInvocation& invocation) {
    auto capacity = arg(invocation, 0);
    if(!capacity) return Result<void>::failure(capacity.error());
    auto buffer = std::make_shared<BitBufferObject>();
    buffer->capacity = capacity.value();
    invocation.set_result_u32(handles_->insert(buffer));
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_reset(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    if(auto buffer = handles_->get<BitBufferObject>(handle.value())) buffer->bytes.clear();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_get_size(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    const auto count = buffer ? buffer->bytes.size() : 0;
    // bit_buffer_get_size answers in bits; *_get_size_bytes in bytes.
    invocation.set_result_u32(static_cast<std::uint32_t>(
        std::string(invocation.placement().name) == "bit_buffer_get_size" ? count * 8 : count));
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_write_bytes(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto dest = arg(invocation, 1);
    auto size = arg(invocation, 2);
    if(!handle || !dest || !size) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "bit buffer write args"));
    }
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    if(!buffer || dest.value() == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const std::size_t count = std::min<std::size_t>(size.value(), buffer->bytes.size());
    std::vector<std::byte> raw(count);
    for(std::size_t i = 0; i < count; ++i) raw[i] = static_cast<std::byte>(buffer->bytes[i]);
    (void)invocation.memory().write(GuestPtr{dest.value()}, raw);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_get_byte(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto index = arg(invocation, 1);
    if(!handle || !index) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "bit buffer byte args"));
    }
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    invocation.set_result_u32(
        buffer && index.value() < buffer->bytes.size()
            ? buffer->bytes[index.value()] : 0);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_append_byte(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto byte = arg(invocation, 1);
    if(!handle || !byte) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "bit buffer append args"));
    }
    const bool append = std::string(invocation.placement().name) == "bit_buffer_append_byte";
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    if(buffer) {
        if(append) {
            buffer->bytes.push_back(static_cast<std::uint8_t>(byte.value()));
        } else {
            auto index = arg(invocation, 2);
            if(index && index.value() < buffer->bytes.size()) {
                buffer->bytes[index.value()] = static_cast<std::uint8_t>(byte.value());
            }
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
