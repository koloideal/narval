#include <algorithm>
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
    while((queue->power_api || queue->bt_api) && !queue->messages.empty()) {
        auto message = std::move(queue->messages.front());
        queue->messages.pop_front();
        if(queue->power_api) process_power_api_message(message, invocation);
        if(queue->bt_api) process_bt_api_message(message, invocation);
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

namespace {

// Mirrors the host-side byte/parity content into the guest-memory backing.
// Firmware bit buffers ARE their flat arrays, so a guest holding the get_data
// pointer must observe mutations without re-calling the API. Buffers are
// small (frames, tens of bytes), a full rewrite per mutation is cheap.
void sync_bit_buffer_mirrors(
    const std::shared_ptr<FuriService::BitBufferObject>& buffer,
    GuestMemory& memory) {
    if(!buffer) return;
    if(buffer->backing.value != 0) {
        const std::size_t count = std::min(buffer->bytes.size(), buffer->capacity);
        if(count != 0) {
            std::vector<std::byte> raw(count);
            for(std::size_t i = 0; i < count; ++i) raw[i] = static_cast<std::byte>(buffer->bytes[i]);
            (void)memory.write(buffer->backing, raw);
        }
    }
    if(buffer->parity_backing.value != 0) {
        // Firmware packing (lib/toolbox/bit_buffer.c set_byte_with_parity):
        // parity of byte i lives at bit (i % 8) of parity byte (i / 8).
        const std::size_t packed_size = (buffer->capacity + 7) / 8;
        std::vector<std::byte> packed(packed_size, std::byte{0});
        const std::size_t count = std::min(buffer->parity.size(), buffer->capacity);
        for(std::size_t i = 0; i < count; ++i) {
            if(buffer->parity[i] != 0) {
                packed[i / 8] = static_cast<std::byte>(
                    static_cast<std::uint8_t>(packed[i / 8]) | static_cast<std::uint8_t>(1u << (i % 8)));
            }
        }
        if(packed_size != 0) (void)memory.write(buffer->parity_backing, packed);
    }
}

// Maintains the structural invariant bytes.size() == ceil(size_bits/8)
// (parity vector sized alongside), zero-filling growth exactly like
// firmware's zero-initialized arrays.
void reshape_bit_buffer(FuriService::BitBufferObject& buffer) {
    const std::size_t size_bytes = (buffer.size_bits + 7) / 8;
    if(buffer.bytes.size() < size_bytes) buffer.bytes.resize(size_bytes, 0);
    if(buffer.bytes.size() > size_bytes) buffer.bytes.resize(size_bytes);
    if(buffer.parity.size() < size_bytes) buffer.parity.resize(size_bytes, 0);
    if(buffer.parity.size() > size_bytes) buffer.parity.resize(size_bytes);
}

} // namespace

Result<void> FuriService::bit_buffer_alloc(ApiInvocation& invocation) {
    auto capacity = arg(invocation, 0);
    if(!capacity) return Result<void>::failure(capacity.error());
    auto buffer = std::make_shared<BitBufferObject>();
    buffer->capacity = capacity.value();
    // Firmware bit buffers own a flat byte array whose address never changes;
    // apps hold the get_data pointer across transactions. Mirror it in guest
    // memory up front — one allocation for the buffer's whole lifetime.
    const std::size_t backing_size = std::max<std::size_t>(capacity.value(), 1);
    if(auto alloc = heap_->allocate(backing_size, 4)) {
        buffer->backing = alloc.value();
        std::vector<std::byte> zeroes(backing_size, std::byte{0});
        (void)invocation.memory().write(alloc.value(), zeroes);
    }
    // Parity array backing: ceil(capacity/8) bytes packed, same lifetime.
    const std::size_t parity_backing_size = std::max<std::size_t>((capacity.value() + 7) / 8, 1);
    if(auto alloc = heap_->allocate(parity_backing_size, 4)) {
        buffer->parity_backing = alloc.value();
        std::vector<std::byte> zeroes(parity_backing_size, std::byte{0});
        (void)invocation.memory().write(alloc.value(), zeroes);
    }
    invocation.set_result_u32(handles_->insert(buffer));
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_get_data(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    if(!buffer || buffer->backing.value == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    // Full refresh: host services (nfc rx fill) mutate the byte vector without
    // going through the byte-at-a-time paths that sync incrementally.
    if(!buffer->bytes.empty()) {
        const std::size_t count = std::min(buffer->bytes.size(), buffer->capacity);
        std::vector<std::byte> raw(count);
        for(std::size_t i = 0; i < count; ++i) raw[i] = static_cast<std::byte>(buffer->bytes[i]);
        (void)invocation.memory().write(buffer->backing, raw);
    }
    invocation.set_result_u32(buffer->backing.value);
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
    if(auto buffer = handles_->get<BitBufferObject>(handle.value())) {
        // Firmware zeroes the arrays over the full capacity and drops the
        // size to zero — same visible result through the mirrors.
        buffer->bytes.clear();
        buffer->parity.clear();
        buffer->size_bits = 0;
        if(buffer->backing.value != 0) {
            std::vector<std::byte> zeroes(buffer->capacity, std::byte{0});
            if(!zeroes.empty()) (void)invocation.memory().write(buffer->backing, zeroes);
        }
        if(buffer->parity_backing.value != 0) {
            std::vector<std::byte> zeroes((buffer->capacity + 7) / 8, std::byte{0});
            if(!zeroes.empty()) (void)invocation.memory().write(buffer->parity_backing, zeroes);
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_get_size(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    const auto bits = buffer ? buffer->size_bits : 0;
    // bit_buffer_get_size answers in bits; *_get_size_bytes in bytes
    // (partial byte counts as a full one — firmware ceil semantics).
    const auto bytes = (bits + 7) / 8;
    invocation.set_result_u32(static_cast<std::uint32_t>(
        std::string(invocation.placement().name) == "bit_buffer_get_size" ? bits : bytes));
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
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    if(buffer && buffer->bytes.size() < buffer->capacity) {
        // Firmware writes at the ceil byte boundary and rounds the size up
        // to whole bytes: append_byte never produces partial-byte sizes.
        buffer->bytes.push_back(static_cast<std::uint8_t>(byte.value()));
        buffer->parity.push_back(0);
        buffer->size_bits = buffer->bytes.size() * 8;
        sync_bit_buffer_mirrors(buffer, invocation.memory());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_set_byte(ApiInvocation& invocation) {
    // Firmware signature: bit_buffer_set_byte(buf, index, byte) — an INDEXED
    // write into existing content, never an append. The arg order (index
    // before byte) is verified against lib/toolbox/bit_buffer.h; an earlier
    // narval revision read them swapped through the append_byte path.
    auto handle = arg(invocation, 0);
    auto index = arg(invocation, 1);
    auto byte = arg(invocation, 2);
    if(!handle || !index || !byte) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "bit buffer set byte args"));
    }
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    if(buffer && index.value() < buffer->bytes.size()) {
        buffer->bytes[index.value()] = static_cast<std::uint8_t>(byte.value());
        sync_bit_buffer_mirrors(buffer, invocation.memory());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_set_byte_with_parity(ApiInvocation& invocation) {
    // bit_buffer_set_byte_with_parity(buf, index, byte, parity) — firmware
    // requires index < size_bits/8 (full bytes only); the parity bit lands
    // at bit (index%8) of parity byte (index/8) in the packed array.
    auto handle = arg(invocation, 0);
    auto index = arg(invocation, 1);
    auto byte = arg(invocation, 2);
    auto parity = arg(invocation, 3);
    if(!handle || !index || !byte || !parity) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "bit buffer set byte parity args"));
    }
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    if(buffer && index.value() < buffer->bytes.size()) {
        buffer->bytes[index.value()] = static_cast<std::uint8_t>(byte.value());
        buffer->parity[index.value()] = static_cast<std::uint8_t>(parity.value() != 0 ? 1 : 0);
        sync_bit_buffer_mirrors(buffer, invocation.memory());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_set_size(ApiInvocation& invocation) {
    // bit_buffer_set_size(buf, new_size) takes bits, set_size_bytes bytes.
    // Firmware only moves the size field; content beyond stays whatever the
    // array holds — here the vectors reshape zero-filled, which matches the
    // zero-initialized firmware arrays in every reachable case.
    auto handle = arg(invocation, 0);
    auto size = arg(invocation, 1);
    if(!handle || !size) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "bit buffer set size args"));
    }
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    if(buffer) {
        const bool in_bytes = std::string(invocation.placement().name) == "bit_buffer_set_size_bytes";
        const std::size_t new_bits = in_bytes ? size.value() * 8u : size.value();
        if(new_bits <= buffer->capacity * 8) {
            buffer->size_bits = new_bits;
            reshape_bit_buffer(*buffer);
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_append_bit(ApiInvocation& invocation) {
    // Firmware: the bit lands at bit offset (size_bits % 8) of byte
    // (size_bits / 8), the byte only ever gets OR-ed — the zero-filled
    // reshape preserves that exactly.
    auto handle = arg(invocation, 0);
    auto bit = arg(invocation, 1);
    if(!handle || !bit) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "bit buffer append bit args"));
    }
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    if(buffer && buffer->size_bits < buffer->capacity * 8) {
        const std::size_t byte_index = buffer->size_bits / 8;
        const std::size_t bit_offset = buffer->size_bits % 8;
        if(bit_offset == 0 && buffer->bytes.size() < buffer->capacity) {
            buffer->bytes.push_back(0);
            buffer->parity.push_back(0);
        }
        if(bit.value() != 0 && byte_index < buffer->bytes.size()) {
            buffer->bytes[byte_index] = static_cast<std::uint8_t>(
                buffer->bytes[byte_index] | static_cast<std::uint8_t>(1u << bit_offset));
        }
        buffer->size_bits++;
        reshape_bit_buffer(*buffer);
        sync_bit_buffer_mirrors(buffer, invocation.memory());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_append_bytes(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto data = arg(invocation, 1);
    auto size = arg(invocation, 2);
    if(!handle || !data || !size) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "bit buffer append bytes args"));
    }
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    if(buffer && data.value() != 0 && size.value() != 0 &&
       buffer->bytes.size() + size.value() <= buffer->capacity) {
        auto raw = invocation.memory().read(GuestPtr{data.value()}, size.value());
        if(!raw) return Result<void>::failure(raw.error());
        for(std::size_t i = 0; i < raw.value().size(); ++i) {
            buffer->bytes.push_back(static_cast<std::uint8_t>(raw.value()[i]));
            buffer->parity.push_back(0);
        }
        // Firmware adds size_bytes*8 to the bit count regardless of
        // alignment — with the ceil invariant the byte vector already
        // reflects the same content.
        buffer->size_bits = buffer->bytes.size() * 8;
        sync_bit_buffer_mirrors(buffer, invocation.memory());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_copy_left(ApiInvocation& invocation) {
    // copy_left(buf, other, end_index): first end_index bytes of other,
    // replacing all content; size becomes end_index*8 bits. Firmware does
    // not carry parity over — same here.
    auto handle = arg(invocation, 0);
    auto other_handle = arg(invocation, 1);
    auto end_index = arg(invocation, 2);
    if(!handle || !other_handle || !end_index) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "bit buffer copy left args"));
    }
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    auto other = handles_->get<BitBufferObject>(other_handle.value());
    if(buffer && other && end_index.value() <= other->bytes.size() && end_index.value() <= buffer->capacity) {
        buffer->bytes.assign(other->bytes.begin(), other->bytes.begin() + end_index.value());
        buffer->parity.assign(buffer->bytes.size(), 0);
        buffer->size_bits = end_index.value() * 8;
        sync_bit_buffer_mirrors(buffer, invocation.memory());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_copy_right(ApiInvocation& invocation) {
    // copy_right(buf, other, start_index): other content from start_index on,
    // replacing all content; size drops start_index*8 bits off the source.
    auto handle = arg(invocation, 0);
    auto other_handle = arg(invocation, 1);
    auto start_index = arg(invocation, 2);
    if(!handle || !other_handle || !start_index) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "bit buffer copy right args"));
    }
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    auto other = handles_->get<BitBufferObject>(other_handle.value());
    if(buffer && other && start_index.value() < other->bytes.size() &&
       other->bytes.size() - start_index.value() <= buffer->capacity) {
        buffer->bytes.assign(other->bytes.begin() + start_index.value(), other->bytes.end());
        buffer->parity.assign(buffer->bytes.size(), 0);
        buffer->size_bits = other->size_bits - start_index.value() * 8;
        reshape_bit_buffer(*buffer);
        sync_bit_buffer_mirrors(buffer, invocation.memory());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_copy_bytes(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto data = arg(invocation, 1);
    auto size = arg(invocation, 2);
    if(!handle || !data || !size) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "bit buffer copy bytes args"));
    }
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    if(buffer && data.value() != 0 && size.value() <= buffer->capacity) {
        auto raw = invocation.memory().read(GuestPtr{data.value()}, size.value());
        if(!raw) return Result<void>::failure(raw.error());
        buffer->bytes.clear();
        buffer->parity.clear();
        for(std::size_t i = 0; i < raw.value().size(); ++i) {
            buffer->bytes.push_back(static_cast<std::uint8_t>(raw.value()[i]));
            buffer->parity.push_back(0);
        }
        buffer->size_bits = size.value() * 8;
        sync_bit_buffer_mirrors(buffer, invocation.memory());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_get_byte_from_bit(ApiInvocation& invocation) {
    // Firmware: lo = data[byte_index] >> bit_offset, hi = data[byte_index+1]
    // << (8 - bit_offset), combined — reading across the byte seam. The hi
    // shift by 8 at offset 0 truncates to zero in uint8_t, exactly like the
    // firmware's integer-promotion-then-truncate sequence.
    auto handle = arg(invocation, 0);
    auto index_bits = arg(invocation, 1);
    if(!handle || !index_bits) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "bit buffer byte from bit args"));
    }
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    std::uint32_t result = 0;
    if(buffer && index_bits.value() < buffer->capacity * 8) {
        const std::size_t byte_index = index_bits.value() / 8;
        const std::size_t bit_offset = index_bits.value() % 8;
        const std::uint8_t lo = byte_index < buffer->bytes.size()
            ? static_cast<std::uint8_t>(buffer->bytes[byte_index] >> bit_offset) : 0;
        std::uint8_t hi = 0;
        if(bit_offset != 0 && byte_index + 1 < buffer->bytes.size()) {
            hi = static_cast<std::uint8_t>(
                static_cast<unsigned int>(buffer->bytes[byte_index + 1]) << (8 - bit_offset));
        }
        result = static_cast<std::uint8_t>(lo | hi);
    }
    invocation.set_result_u32(result);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_get_parity(ApiInvocation& invocation) {
    // Same stable-pointer contract as get_data: refresh the packed mirror
    // and hand out the backing address. Firmware signatures are const —
    // writes through the pointer are outside the API contract.
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    if(!buffer || buffer->parity_backing.value == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    sync_bit_buffer_mirrors(buffer, invocation.memory());
    invocation.set_result_u32(buffer->parity_backing.value);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_get_capacity_bytes(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    invocation.set_result_u32(static_cast<std::uint32_t>(buffer ? buffer->capacity : 0));
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_has_partial_byte(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    invocation.set_result_u32(buffer && (buffer->size_bits % 8) != 0 ? 1u : 0u);
    return Result<void>::success();
}

Result<void> FuriService::bit_buffer_starts_with_byte(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto byte = arg(invocation, 1);
    if(!handle || !byte) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "bit buffer starts with byte args"));
    }
    auto buffer = handles_->get<BitBufferObject>(handle.value());
    invocation.set_result_u32(
        buffer && !buffer->bytes.empty() && buffer->bytes[0] == static_cast<std::uint8_t>(byte.value()) ? 1u : 0u);
    return Result<void>::success();
}

} // namespace narval
