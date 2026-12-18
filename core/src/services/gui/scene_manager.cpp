#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <narval/services/gui/gui_service.h>

#include <narval/services/kernel/furi_service.h>
#include <narval/storage/virtual_filesystem.h>

#include <narval/application/fap_image_loader.h>
#include <narval/services/system/firmware_assets.h>

#include <algorithm>
#include <cstdlib>
#include <narval/memory/guest_string.h>
#include <narval/services/gui/u8g2_font.h>
#include <utility>


/** Scene stack module — the scene_manager.c seam. */
#include "gui_internal.h"

namespace narval {
Result<void> GuiService::scene_manager_get_current_scene(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto manager = handles_->get<SceneManagerObjectT>(handle.value());
    invocation.set_result_u32(
        manager && manager->current_scene != 0xffffffffu ? manager->current_scene : 0);
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_alloc(ApiInvocation& invocation) {
    auto handlers_ptr = arg(invocation, 0);
    auto context = arg(invocation, 1);
    if(!handlers_ptr || !context) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "scene manager alloc args"));

    auto header = invocation.memory().read(GuestPtr{handlers_ptr.value()}, 16);
    if(!header) return Result<void>::failure(header.error());
    auto read32 = [&](std::size_t offset) {
        std::uint32_t value = 0;
        for(int b = 0; b < 4; ++b) {
            value |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(header.value()[offset + b])) << (b * 8);
        }
        return value;
    };
    const std::uint32_t scene_count = read32(12);
    if(scene_count == 0 || scene_count > 256) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "implausible scene count"));
    }

    auto manager = std::make_shared<SceneManagerObjectT>();
    manager->context = context.value();
    auto enter_read = read_u32_array(invocation.memory(), read32(0), scene_count, manager->on_enter);
    if(!enter_read) return Result<void>::failure(enter_read.error());
    auto event_read = read_u32_array(invocation.memory(), read32(4), scene_count, manager->on_event);
    if(!event_read) return Result<void>::failure(event_read.error());
    auto exit_read = read_u32_array(invocation.memory(), read32(8), scene_count, manager->on_exit);
    if(!exit_read) return Result<void>::failure(exit_read.error());

    invocation.set_result_u32(handles_->insert(manager));
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_next_scene(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto scene = arg(invocation, 1);
    if(!handle || !scene) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "next scene args"));
    auto manager = handles_->get<SceneManagerObjectT>(handle.value());
    if(!manager) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid scene manager"));
    if(scene.value() >= manager->on_enter.size()) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    if(manager->current_scene != 0xffffffffu) {
        manager->scene_stack.push_back(manager->current_scene);
    }
    manager->current_scene = scene.value();
    if(invoker_ && manager->on_enter[scene.value()] != 0) {
        (void)invoker_->invoke_sync(manager->on_enter[scene.value()], {manager->context, 0, 0, 0}, 1);
    }
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_previous_scene(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto manager = handles_->get<SceneManagerObjectT>(handle.value());
    if(!manager) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid scene manager"));
    if(manager->scene_stack.empty()) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    if(manager->current_scene < manager->on_exit.size() && invoker_ && manager->on_exit[manager->current_scene] != 0) {
        (void)invoker_->invoke_sync(manager->on_exit[manager->current_scene], {manager->context, 0, 0, 0}, 1);
    }
    manager->current_scene = manager->scene_stack.back();
    manager->scene_stack.pop_back();
    if(invoker_ && manager->current_scene < manager->on_enter.size() && manager->on_enter[manager->current_scene] != 0) {
        (void)invoker_->invoke_sync(manager->on_enter[manager->current_scene], {manager->context, 0, 0, 0}, 1);
    }
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_handle_custom_event(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto event = arg(invocation, 1);
    if(!handle || !event) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "custom event args"));
    auto manager = handles_->get<SceneManagerObjectT>(handle.value());
    if(!manager) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid scene manager"));
    auto consumed = invoke_scene_event(manager, 0, event.value());
    invocation.set_result_u32(consumed.value_or(false) ? 1 : 0);
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_handle_back_event(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto manager = handles_->get<SceneManagerObjectT>(handle.value());
    if(!manager) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid scene manager"));
    auto consumed = invoke_scene_event(manager, 1, 0);
    if(consumed.value_or(false)) {
        invocation.set_result_u32(1);
        return Result<void>::success();
    }
    // Unconsumed back pops the scene stack; nothing left means exit.
    if(!manager->scene_stack.empty()) {
        if(manager->current_scene < manager->on_exit.size() && invoker_ && manager->on_exit[manager->current_scene] != 0) {
            (void)invoker_->invoke_sync(manager->on_exit[manager->current_scene], {manager->context, 0, 0, 0}, 1);
        }
        manager->current_scene = manager->scene_stack.back();
        manager->scene_stack.pop_back();
        if(invoker_ && manager->current_scene < manager->on_enter.size() && manager->on_enter[manager->current_scene] != 0) {
            (void)invoker_->invoke_sync(manager->on_enter[manager->current_scene], {manager->context, 0, 0, 0}, 1);
        }
        invocation.set_result_u32(1);
    } else {
        invocation.set_result_u32(0);
    }
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_handle_tick_event(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto manager = handles_->get<SceneManagerObjectT>(handle.value());
    if(!manager) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid scene manager"));
    (void)invoke_scene_event(manager, 2, 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_set_scene_state(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto scene = arg(invocation, 1);
    auto state = arg(invocation, 2);
    if(!handle || !scene || !state) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "set state args"));
    auto manager = handles_->get<SceneManagerObjectT>(handle.value());
    if(!manager) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid scene manager"));
    manager->scene_states[scene.value()] = state.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_get_scene_state(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto scene = arg(invocation, 1);
    if(!handle || !scene) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "get state args"));
    auto manager = handles_->get<SceneManagerObjectT>(handle.value());
    if(!manager) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid scene manager"));
    const auto it = manager->scene_states.find(scene.value());
    invocation.set_result_u32(it == manager->scene_states.end() ? 0 : it->second);
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_has_previous_scene(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto manager = handles_->get<SceneManagerObjectT>(handle.value());
    if(!manager) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid scene manager"));
    invocation.set_result_u32(manager->scene_stack.empty() ? 0 : 1);
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_search_and_switch_to_previous_scene(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto scene = arg(invocation, 1);
    if(!handle || !scene) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "search args"));
    auto manager = handles_->get<SceneManagerObjectT>(handle.value());
    if(!manager) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid scene manager"));

    auto position = std::find(manager->scene_stack.begin(), manager->scene_stack.end(), scene.value());
    if(position == manager->scene_stack.end()) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    if(manager->current_scene < manager->on_exit.size() && invoker_ && manager->on_exit[manager->current_scene] != 0) {
        (void)invoker_->invoke_sync(manager->on_exit[manager->current_scene], {manager->context, 0, 0, 0}, 1);
    }
    while(!manager->scene_stack.empty() && manager->scene_stack.back() != scene.value()) {
        const std::uint32_t dropped = manager->scene_stack.back();
        manager->scene_stack.pop_back();
        if(dropped < manager->on_exit.size() && invoker_ && manager->on_exit[dropped] != 0) {
            (void)invoker_->invoke_sync(manager->on_exit[dropped], {manager->context, 0, 0, 0}, 1);
        }
    }
    if(!manager->scene_stack.empty()) manager->scene_stack.pop_back();
    manager->current_scene = scene.value();
    if(invoker_ && scene.value() < manager->on_enter.size() && manager->on_enter[scene.value()] != 0) {
        (void)invoker_->invoke_sync(manager->on_enter[scene.value()], {manager->context, 0, 0, 0}, 1);
    }
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_stop(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
