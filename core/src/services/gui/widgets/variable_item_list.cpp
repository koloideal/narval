// Widget module — mechanical depth-aware split of the former
// monolithic widgets.cpp; class unchanged, behavior identical.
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
#include <map>
#include <cstdlib>
#include <narval/memory/guest_string.h>
#include <narval/services/gui/u8g2_font.h>
#include <utility>
#include "../gui_internal.h"
#include "widgets_internal.h"

namespace narval {


void GuiService::draw_variable_item_list_host(VariableItemListObject& list) {
    // Layout ported from firmware modules/variable_item_list.c: 16px rows,
    // four on screen trailing a window, slightly-rounded selection box with
    // inverted ink, label at x=6, the value centered in the 73..115 column
    // with < and > affordances at the column edges.
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.orientation = 0;
    canvas.font = 1;

    constexpr std::int32_t item_height = 16;
    constexpr std::int32_t item_width = 123;
    constexpr std::uint32_t items_on_screen = 4;
    const u8g2::Font font = active_font(canvas);

    for(std::uint32_t position = 0; position < list.items.size(); ++position) {
        if(position < list.window_position) continue;
        const std::uint32_t item_position = position - list.window_position;
        if(item_position >= items_on_screen) break;
        auto item = handles_->get<VariableItemObject>(list.items[position]);
        if(!item) continue;

        const std::int32_t item_y = static_cast<std::int32_t>(item_position) * item_height;
        const std::int32_t item_text_y = item_y + item_height - 4;
        if(position == list.selected) {
            canvas.color = 1;
            fill_rect_rounded(canvas, 0, item_y + 1, item_width, item_height - 2, 1);
            canvas.color = 0;
        } else {
            canvas.color = 1;
        }

        draw_text(canvas, 6, item_text_y, item->label);

        std::string value = item->value_text;
        if(value.empty() && item->values_count > 0) {
            value = std::to_string(item->current_index);
        }
        if(item->current_index > 0) {
            draw_text(canvas, 73, item_text_y, "<");
        }
        if(!value.empty()) {
            // canvas_draw_str_aligned centered on (115+73)/2+1 = 94.
            const std::int32_t width = font.utf8_width(value);
            draw_text(canvas, 94 - width / 2, item_text_y, value);
        }
        if(item->values_count > 0 && item->current_index < item->values_count - 1) {
            draw_text(canvas, 115, item_text_y, ">");
        }
        canvas.color = 1;
    }

    draw_scrollbar(canvas, list.selected, static_cast<std::uint32_t>(list.items.size()));
}

bool GuiService::handle_variable_item_list_input_host(VariableItemListObject& list, InputKey key, InputType type) {
    if(type != InputType::Short && type != InputType::Repeat) return false;
    if(list.items.empty()) return false;

    // Firmware variable_item_list_process_up/down: the window trails the
    // selection by the visible row count instead of jumping per step.
    constexpr std::uint32_t items_on_screen = 4;
    const std::uint32_t count = static_cast<std::uint32_t>(list.items.size());
    if(key == InputKey::Up) {
        if(list.selected > 0) {
            --list.selected;
            if(list.selected == list.window_position && list.window_position > 0) {
                --list.window_position;
            }
        } else {
            list.selected = count - 1;
            list.window_position = list.selected > items_on_screen - 1
                ? list.selected - (items_on_screen - 1) : 0;
        }
        return true;
    }
    if(key == InputKey::Down) {
        if(list.selected < count - 1) {
            ++list.selected;
            if(list.selected - list.window_position > items_on_screen - 2 &&
               list.window_position < count - items_on_screen) {
                ++list.window_position;
            }
        } else {
            list.selected = 0;
            list.window_position = 0;
        }
        return true;
    }
    auto item = handles_->get<VariableItemObject>(list.items[list.selected]);
    if(!item) return false;

    if(key == InputKey::Left || key == InputKey::Right) {
        if(item->values_count > 0) {
            if(key == InputKey::Right) {
                item->current_index = (item->current_index + 1) % item->values_count;
            } else {
                item->current_index = item->current_index == 0
                    ? item->values_count - 1 : item->current_index - 1;
            }
            if(item->change_callback != 0) {
                GuestWorkItem work;
                work.function = GuestPtr{item->change_callback};
                work.args = {item->item_handle, 0, 0, 0};
                work.arg_count = 1;
                work.debug_name = "variable-item-change";
                work_queue_->push(std::move(work));
            }
        }
        return true;
    }
    if(key == InputKey::Ok && list.enter_callback != 0) {
        GuestWorkItem work;
        work.function = GuestPtr{list.enter_callback};
        work.args = {list.context, static_cast<std::uint32_t>(list.selected), 0, 0};
        work.arg_count = 2;
        work.debug_name = "variable-item-enter";
        work_queue_->push(std::move(work));
        return true;
    }
    return false;
}

Result<void> GuiService::variable_item_list_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<VariableItemListObject>()));
    return Result<void>::success();
}

Result<void> GuiService::variable_item_list_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto list = handles_->get<VariableItemListObject>(handle.value());
    if(list) {
        for(const auto item_handle : list->items) handles_->remove(item_handle);
    }
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::variable_item_list_reset(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto list = handles_->get<VariableItemListObject>(handle.value());
    if(!list) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid item list"));
    for(const auto item_handle : list->items) handles_->remove(item_handle);
    list->items.clear();
    list->selected = 0;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::variable_item_list_get_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto list = handles_->get<VariableItemListObject>(handle.value());
    if(!list) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid item list"));
    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = handle.value();
    view->host_widget_kind = 3;
    invocation.set_result_u32(publish_view(view, invocation));
    return Result<void>::success();
}

Result<void> GuiService::variable_item_list_add(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto list = handles_->get<VariableItemListObject>(handle.value());
    if(!list) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid item list"));
    auto label_ptr = arg(invocation, 1);
    auto count = arg(invocation, 2);
    auto change_cb = arg(invocation, 3);
    auto context = arg(invocation, 4);

    auto item = std::make_shared<VariableItemObject>();
    if(label_ptr && label_ptr.value() != 0) {
        auto label = read_guest_cstring(invocation.memory(), GuestPtr{label_ptr.value()});
        if(label) item->label = std::move(label.value());
    }
    if(count) item->values_count = count.value();
    if(change_cb) item->change_callback = change_cb.value();
    if(context) item->context = context.value();
    const std::uint32_t item_handle = handles_->insert(item);
    item->item_handle = item_handle;
    list->items.push_back(item_handle);
    invocation.set_result_u32(item_handle);
    return Result<void>::success();
}

Result<void> GuiService::variable_item_list_get_selected_item_index(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto list = handles_->get<VariableItemListObject>(handle.value());
    invocation.set_result_u32(list == nullptr ? 0 : list->selected);
    return Result<void>::success();
}

Result<void> GuiService::variable_item_list_set_enter_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    auto context = arg(invocation, 2);
    if(!handle || !callback || !context) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "enter callback args"));
    auto list = handles_->get<VariableItemListObject>(handle.value());
    if(!list) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid item list"));
    list->enter_callback = callback.value();
    list->context = context.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::variable_item_list_get(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto list = handles_->get<VariableItemListObject>(handle.value());
    if(!list) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid item list"));
    auto index = arg(invocation, 1);
    if(!index) return Result<void>::failure(index.error());
    invocation.set_result_u32(index.value() < list->items.size() ? list->items[index.value()] : 0);
    return Result<void>::success();
}

Result<void> GuiService::variable_item_set_current_value_index(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto index = arg(invocation, 1);
    if(!handle || !index) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "set index args"));
    auto item = handles_->get<VariableItemObject>(handle.value());
    if(!item) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid item"));
    item->current_index = index.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::variable_item_get_current_value_index(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto item = handles_->get<VariableItemObject>(handle.value());
    if(!item) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid item"));
    invocation.set_result_u32(item->current_index);
    return Result<void>::success();
}

Result<void> GuiService::variable_item_set_current_value_text(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto text_ptr = arg(invocation, 1);
    if(!handle || !text_ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "set text args"));
    auto item = handles_->get<VariableItemObject>(handle.value());
    if(!item) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid item"));
    item->value_text.clear();
    if(text_ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(text) item->value_text = std::move(text.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::variable_item_set_values_count(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto count = arg(invocation, 1);
    if(!handle || !count) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "set values count args"));
    auto item = handles_->get<VariableItemObject>(handle.value());
    if(!item) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid item"));
    item->values_count = count.value();
    if(item->values_count != 0 && item->current_index >= item->values_count) {
        item->current_index = 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::variable_item_get_context(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto item = handles_->get<VariableItemObject>(handle.value());
    if(!item) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid item"));
    invocation.set_result_u32(item->context);
    return Result<void>::success();
}

Result<void> GuiService::variable_item_list_set_selected_item(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto index = arg(invocation, 1);
    if(!handle || !index) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "selected args"));
    auto list = handles_->get<VariableItemListObject>(handle.value());
    if(list && index.value() < list->items.size()) {
        list->selected = index.value();
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
