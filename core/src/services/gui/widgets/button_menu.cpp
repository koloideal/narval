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


Result<void> GuiService::button_menu_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<ButtonMenuObject>()));
    return Result<void>::success();
}

Result<void> GuiService::button_menu_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::button_menu_get_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    if(!handles_->get<ButtonMenuObject>(handle.value())) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid button menu"));
    }
    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = handle.value();
    view->host_widget_kind = 15;
    invocation.set_result_u32(publish_view(view, invocation));
    return Result<void>::success();
}

Result<void> GuiService::button_menu_add_item(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto label_ptr = arg(invocation, 1);
    auto index = arg(invocation, 2);
    auto callback = arg(invocation, 3);
    auto type = arg(invocation, 4);
    auto context = arg(invocation, 5);
    if(!handle || !label_ptr || !index || !callback || !type || !context) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "button menu item args"));
    }
    auto menu = handles_->get<ButtonMenuObject>(handle.value());
    if(!menu) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid button menu"));
    ButtonMenuItem item;
    if(label_ptr.value() != 0) {
        auto label = read_guest_cstring(invocation.memory(), GuestPtr{label_ptr.value()});
        if(!label) return Result<void>::failure(label.error());
        item.label = std::move(label.value());
    }
    item.index = static_cast<std::int32_t>(index.value());
    item.callback = callback.value();
    item.type = type.value();
    item.context = context.value();
    menu->items.push_back(std::move(item));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::button_menu_set_header(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto ptr = arg(invocation, 1);
    if(!handle || !ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "button menu header args"));
    auto menu = handles_->get<ButtonMenuObject>(handle.value());
    if(!menu) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid button menu"));
    menu->header.clear();
    if(ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!text) return Result<void>::failure(text.error());
        menu->header = std::move(text.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::button_menu_set_selected_item(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto index = arg(invocation, 1);
    if(!handle || !index) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "button menu selected args"));
    auto menu = handles_->get<ButtonMenuObject>(handle.value());
    if(menu) {
        for(std::size_t i = 0; i < menu->items.size(); ++i) {
            if(menu->items[i].index == static_cast<std::int32_t>(index.value())) {
                menu->selected = static_cast<std::int32_t>(i);
                break;
            }
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::button_menu_reset(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    if(auto menu = handles_->get<ButtonMenuObject>(handle.value())) {
        menu->items.clear();
        menu->header.clear();
        menu->selected = 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::draw_button_menu_host(ButtonMenuObject& menu) {
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.font = 0;
    canvas.orientation = 0;
    if(!menu.header.empty()) {
        draw_aligned_line(canvas, 64, 2, 4, 2, menu.header);
    }
    // Two columns of rounded boxes, like the firmware module.
    const int col_w = 58;
    const int row_h = 18;
    const int top = menu.header.empty() ? 2 : 14;
    for(std::size_t i = 0; i < menu.items.size(); ++i) {
        const int col = static_cast<int>(i % 2);
        const int row = static_cast<int>(i / 2);
        const int bx = 4 + col * (col_w + 4);
        const int by = top + row * (row_h + 4);
        const bool selected = static_cast<std::int32_t>(i) == menu.selected;
        for(int yy = by; yy < by + row_h; ++yy) {
            set_canvas_pixel(canvas, bx, yy);
            set_canvas_pixel(canvas, bx + col_w - 1, yy);
        }
        for(int xx = bx; xx < bx + col_w; ++xx) {
            set_canvas_pixel(canvas, xx, by);
            set_canvas_pixel(canvas, xx, by + row_h - 1);
        }
        if(selected) {
            for(int xx = bx + 1; xx < bx + col_w - 1; ++xx) {
                for(int yy = by + 1; yy < by + row_h - 1; ++yy) {
                    set_canvas_pixel(canvas, xx, yy);
                }
            }
            canvas.color = 0;
            draw_aligned_line(canvas, bx + col_w / 2, by + 3, 4, 2, menu.items[i].label);
            canvas.color = 1;
        } else {
            draw_aligned_line(canvas, bx + col_w / 2, by + 3, 4, 2, menu.items[i].label);
        }
    }
}

bool GuiService::handle_button_menu_key(ButtonMenuObject& menu, InputKey key, InputType type) {
    if(type != InputType::Short && type != InputType::Repeat) return false;
    const std::int32_t count = static_cast<std::int32_t>(menu.items.size());
    if(count == 0) return false;
    if(key == InputKey::Left && menu.selected > 0) {
        --menu.selected;
        return true;
    }
    if(key == InputKey::Right && menu.selected + 1 < count) {
        ++menu.selected;
        return true;
    }
    if(key == InputKey::Up && menu.selected >= 2) {
        menu.selected -= 2;
        return true;
    }
    if(key == InputKey::Down && menu.selected + 2 < count) {
        menu.selected += 2;
        return true;
    }
    if(key == InputKey::Ok) {
        const auto& item = menu.items[menu.selected];
        if(item.callback != 0) {
            GuestWorkItem work;
            work.function = GuestPtr{item.callback};
            work.args = {item.context, static_cast<std::uint32_t>(item.index),
                static_cast<std::uint32_t>(type), 0};
            work.arg_count = 3;
            work.debug_name = "button-menu-select";
            work_queue_->push(std::move(work));
        }
        return true;
    }
    return false;
}

} // namespace narval
