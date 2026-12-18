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


void GuiService::draw_submenu_host(SubmenuObject& submenu) {
    // Layout ported field-for-field from firmware modules/submenu.c:
    // 16px rows, primary-font header baseline at 11, secondary-font items
    // with baseline at row_top + 12, slightly-rounded selection box with
    // inverted ink, 4 rows without a header and 3 with one.
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.orientation = 0;

    constexpr std::int32_t item_height = 16;
    const std::int32_t item_width = 128 - 5;
    const bool has_header = !submenu.header.empty();
    const std::int32_t y_offset = has_header ? 16 : 0;
    const std::uint32_t items_on_screen = has_header ? 3 : 4;

    if(has_header) {
        canvas.font = 0;
        draw_text(canvas, 4, 11, submenu.header);
    }

    canvas.font = 1;
    for(std::uint32_t position = 0; position < submenu.items.size(); ++position) {
        if(position < submenu.window_position) continue;
        const std::uint32_t item_position = position - submenu.window_position;
        if(item_position >= items_on_screen) break;

        const std::int32_t row_top = y_offset + static_cast<std::int32_t>(item_position) * item_height;
        if(position == submenu.selected) {
            canvas.color = 1;
            fill_rect_rounded(canvas, 0, row_top + 1, item_width, item_height - 2, 1);
            canvas.color = 0;
        } else {
            canvas.color = 1;
        }
        draw_text(canvas, 6, row_top + item_height - 4, submenu.items[position].label);
    }

    draw_scrollbar(canvas, submenu.selected, static_cast<std::uint32_t>(submenu.items.size()));
}

bool GuiService::handle_submenu_input_host(SubmenuObject& submenu, InputKey key, InputType type) {
    // Extended-callback items receive any Ok press type; standard items only
    // fire on Short. Navigation is Short/Repeat only.
    if(key == InputKey::Ok) {
        if(submenu.items.empty()) return false;
        const auto& item = submenu.items[submenu.selected];
        if(item.has_extended) {
            if(item.callback != 0) {
                GuestWorkItem work;
                work.function = GuestPtr{item.callback};
                work.args = {item.context, static_cast<std::uint32_t>(type), item.index, 0};
                work.arg_count = 3;
                work.debug_name = "submenu-select-ex";
                work_queue_->push(std::move(work));
            }
            return true;
        }
        // Firmware consumes Long/Repeat Ok on standard items without firing.
        if(type != InputType::Short) return true;
        if(item.callback != 0) {
            GuestWorkItem work;
            work.function = GuestPtr{item.callback};
            work.args = {item.context, item.index, 0, 0};
            work.arg_count = 2;
            work.debug_name = "submenu-select";
            work_queue_->push(std::move(work));
        }
        return true;
    }
    if(type != InputType::Short && type != InputType::Repeat) return false;
    if(submenu.items.empty()) return false;

    const std::uint32_t count = static_cast<std::uint32_t>(submenu.items.size());
    const std::uint32_t items_on_screen = submenu.header.empty() ? 4 : 3;
    if(key == InputKey::Up) {
        if(submenu.selected == 0) {
            submenu.selected = count - 1;
            submenu.window_position = count > items_on_screen ? count - items_on_screen : 0;
        } else {
            --submenu.selected;
            if(submenu.selected < submenu.window_position) {
                submenu.window_position = submenu.selected;
            }
        }
        return true;
    }
    if(key == InputKey::Down) {
        if(submenu.selected + 1 >= count) {
            submenu.selected = 0;
            submenu.window_position = 0;
        } else {
            ++submenu.selected;
            if(submenu.selected >= submenu.window_position + items_on_screen) {
                submenu.window_position = submenu.selected - items_on_screen + 1;
            }
        }
        return true;
    }
    return false;
}

Result<void> GuiService::submenu_alloc(ApiInvocation& invocation) {
    last_submenu_handle_ = handles_->insert(std::make_shared<SubmenuObject>());
    invocation.set_result_u32(last_submenu_handle_);
    return Result<void>::success();
}

Result<void> GuiService::submenu_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::submenu_add_item(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto submenu = handles_->get<SubmenuObject>(resolve_submenu_handle(handle.value()));
    if(!submenu) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid submenu handle"));
    auto label_ptr = arg(invocation, 1);
    auto index = arg(invocation, 2);
    auto callback = arg(invocation, 3);
    auto context = arg(invocation, 4);
    if(!label_ptr || !index || !callback || !context) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "submenu add item args"));
    }
    SubmenuItem item;
    if(label_ptr.value() != 0) {
        auto label = read_guest_cstring(invocation.memory(), GuestPtr{label_ptr.value()});
        if(!label) return Result<void>::failure(label.error());
        item.label = std::move(label.value());
    }
    item.index = index.value();
    item.callback = callback.value();
    item.context = context.value();
    submenu->items.push_back(std::move(item));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

std::uint32_t GuiService::resolve_submenu_handle(std::uint32_t value) {
    if(handles_->get<SubmenuObject>(value)) return value;
    // Firmware-internal apps embed `struct Submenu` inside their app struct
    // and pass the embedded pointer — bind a live SubmenuObject to that guest
    // address on first use.
    if(value >= 0x20000000u && value < 0x40000000u) {
        auto it = embedded_submenu_map_.find(value);
        if(it != embedded_submenu_map_.end()) return it->second;
        const std::uint32_t handle = handles_->insert(std::make_shared<SubmenuObject>());
        embedded_submenu_map_[value] = handle;
        return handle;
    }
    return value;
}

Result<void> GuiService::submenu_get_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    std::uint32_t bound_handle = resolve_submenu_handle(handle.value());
    if(handles_->get<SubmenuObject>(bound_handle) == nullptr) {
        if(last_submenu_handle_ == 0 ||
           handles_->get<SubmenuObject>(last_submenu_handle_) == nullptr) {
            return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid submenu handle"));
        }
        bound_handle = last_submenu_handle_;
    }

    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = bound_handle;
    view->host_widget_kind = 1;
    invocation.set_result_u32(publish_view(view, invocation));
    return Result<void>::success();
}

Result<void> GuiService::submenu_reset(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto submenu = handles_->get<SubmenuObject>(resolve_submenu_handle(handle.value()));
    if(!submenu) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid submenu handle"));
    submenu->items.clear();
    submenu->selected = 0;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::submenu_set_header(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto submenu = handles_->get<SubmenuObject>(resolve_submenu_handle(handle.value()));
    if(!submenu) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid submenu handle"));
    auto ptr = arg(invocation, 1);
    if(!ptr) return Result<void>::failure(ptr.error());
    submenu->header.clear();
    if(ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!text) return Result<void>::failure(text.error());
        submenu->header = std::move(text.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::submenu_set_selected_item(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto submenu = handles_->get<SubmenuObject>(resolve_submenu_handle(handle.value()));
    if(!submenu) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid submenu handle"));
    auto index = arg(invocation, 1);
    if(!index) return Result<void>::failure(index.error());
    for(std::size_t i = 0; i < submenu->items.size(); ++i) {
        if(submenu->items[i].index == index.value()) {
            submenu->selected = static_cast<std::uint32_t>(i);
            break;
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::submenu_get_selected_item(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto submenu = handles_->get<SubmenuObject>(resolve_submenu_handle(handle.value()));
    invocation.set_result_u32(
        submenu && submenu->selected < submenu->items.size()
            ? submenu->items[submenu->selected].index : 0);
    return Result<void>::success();
}

Result<void> GuiService::submenu_add_item_ex(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto label_ptr = arg(invocation, 1);
    auto index = arg(invocation, 2);
    auto callback = arg(invocation, 3);
    auto context = arg(invocation, 4);
    if(!handle || !label_ptr || !index || !callback || !context) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "submenu add_item_ex args"));
    }
    auto submenu = handles_->get<SubmenuObject>(resolve_submenu_handle(handle.value()));
    if(!submenu) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid submenu handle"));
    SubmenuItem item;
    if(label_ptr.value() != 0) {
        auto label = read_guest_cstring(invocation.memory(), GuestPtr{label_ptr.value()});
        if(!label) return Result<void>::failure(label.error());
        item.label = std::move(label.value());
    }
    item.index = index.value();
    item.callback = callback.value();
    item.context = context.value();
    item.has_extended = true;
    submenu->items.push_back(std::move(item));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::submenu_add_lockable_item(ApiInvocation& invocation) {
    // (submenu, label, index, callback, context, locked) — the lock flag only
    // gates Ok-presses on newer firmwares; treat as a normal item here.
    return submenu_add_item(invocation);
}

Result<void> GuiService::submenu_change_item_label(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto index = arg(invocation, 1);
    auto label_ptr = arg(invocation, 2);
    if(!handle || !index || !label_ptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "change label args"));
    }
    auto submenu = handles_->get<SubmenuObject>(resolve_submenu_handle(handle.value()));
    if(!submenu) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid submenu handle"));
    for(auto& item : submenu->items) {
        if(item.index != index.value()) continue;
        item.label.clear();
        if(label_ptr.value() != 0) {
            auto label = read_guest_cstring(invocation.memory(), GuestPtr{label_ptr.value()});
            if(label) item.label = std::move(label.value());
        }
        break;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::submenu_remove_item(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto index = arg(invocation, 1);
    if(!handle || !index) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "remove item args"));
    }
    auto submenu = handles_->get<SubmenuObject>(resolve_submenu_handle(handle.value()));
    if(!submenu) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid submenu handle"));
    const auto it = std::find_if(
        submenu->items.begin(), submenu->items.end(),
        [&](const SubmenuItem& item) { return item.index == index.value(); });
    if(it != submenu->items.end()) {
        const std::size_t pos = static_cast<std::size_t>(it - submenu->items.begin());
        submenu->items.erase(it);
        if(submenu->selected >= pos && submenu->selected > 0) --submenu->selected;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
