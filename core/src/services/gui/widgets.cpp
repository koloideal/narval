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


/** Widget module: submenu, widget elements, variable item lists, dialogs, inputs, file browser — the widgets/* seam. */
#include "gui_internal.h"

namespace narval {
namespace {

// Host-side mirror of firmware validators.c validator_is_file logic: reject
// empty names and names that collide with an existing file in the target
// folder (unless the collision is the file being renamed).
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

} // namespace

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

std::uint32_t GuiService::resolve_popup_handle(std::uint32_t value) {
    if(handles_->get<PopupObject>(value)) return value;
    // Same embedded-struct pattern as submenu: firmware-internal apps embed
    // `struct Popup` in the app struct and pass the raw guest pointer.
    if(value >= 0x20000000u && value < 0x40000000u) {
        auto it = embedded_popup_map_.find(value);
        if(it != embedded_popup_map_.end()) return it->second;
        const std::uint32_t handle = handles_->insert(std::make_shared<PopupObject>());
        embedded_popup_map_[value] = handle;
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

Result<void> GuiService::dialog_message_set_icon(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto icon = arg(invocation, 1);
    auto x = arg(invocation, 2);
    auto y = arg(invocation, 3);
    if(!handle) return Result<void>::failure(handle.error());
    auto dialog = handles_->get<DialogExObject>(handle.value());
    if(dialog) {
        if(icon) dialog->icon_ptr = icon.value();
        if(x) dialog->icon_x = static_cast<std::int32_t>(x.value());
        if(y) dialog->icon_y = static_cast<std::int32_t>(y.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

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

Result<void> GuiService::empty_screen_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<EmptyScreenObject>()));
    return Result<void>::success();
}

Result<void> GuiService::empty_screen_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::empty_screen_get_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = handle.value();
    view->host_widget_kind = 16;
    invocation.set_result_u32(publish_view(view, invocation));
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

void GuiService::draw_widget_host(WidgetObject& widget) {
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.orientation = 0;

    for(const auto& element : widget.elements) {
        switch(element.kind) {
        case 1: // rect
            if(element.aux2 != 0) {
                fill_rect(canvas, element.x, element.y, element.w, element.h, true);
            } else {
                fill_rect(canvas, element.x, element.y, element.w, 1, true);
                fill_rect(canvas, element.x, element.y + element.h - 1, element.w, 1, true);
                fill_rect(canvas, element.x, element.y, 1, element.h, true);
                fill_rect(canvas, element.x + element.w - 1, element.y, 1, element.h, true);
            }
            break;
        case 3: { // string — single line, canvas_draw_str_aligned semantics
            const std::uint32_t saved_font = canvas.font;
            canvas.font = element.font_kind;
            const u8g2::Font font = active_font(canvas);
            std::int32_t x = element.x;
            const std::int32_t width = font.utf8_width(element.text);
            if(element.h_align == 1) {
                x -= width;
            } else if(element.h_align == 4) {
                x -= width / 2;
            }
            std::int32_t baseline = element.y;
            if(element.v_align == 2) {
                baseline += font.ascent();
            } else if(element.v_align == 4) {
                baseline += font.ascent() / 2;
            }
            draw_text(canvas, x, baseline, element.text);
            canvas.font = saved_font;
            break;
        }
        case 8: { // string multiline — elements_multiline_text_aligned
            const std::uint32_t saved_font = canvas.font;
            canvas.font = element.font_kind;
            draw_aligned_multiline_host(canvas, element.text, element.x, element.y,
                element.h_align, element.v_align);
            canvas.font = saved_font;
            break;
        }
        case 4: { // text box — firmware routes through elements_text_box
            draw_elements_text_box_host(canvas, element.x, element.y, element.w, element.h,
                element.h_align, element.v_align, element.text, element.aux2 != 0);
            break;
        }
        case 6: { // text scroll
            const std::uint32_t saved_font = canvas.font;
            canvas.font = 1;
            const u8g2::Font font = active_font(canvas);
            std::string remaining = element.text;
            std::int32_t line_y = element.y + font.ascent();
            const std::int32_t max_width = element.w > 0 ? element.w : 128 - element.x;
            const std::int32_t font_height = font.ascent() - font.descent();
            while(!remaining.empty()) {
                std::size_t fit = remaining.size();
                while(fit > 0 && font.utf8_width(remaining.substr(0, fit)) > max_width) --fit;
                if(fit == 0) fit = 1;
                draw_text(canvas, element.x, line_y, remaining.substr(0, fit));
                remaining = remaining.size() > fit ? remaining.substr(fit) : "";
                line_y += font_height;
                if(remaining.empty()) break;
                if(element.h > 0 && line_y >= element.y + element.h) break;
            }
            canvas.font = saved_font;
            break;
        }
        case 5: { // button — firmware routes these through elements_button_*
            // Guest passes firmware GuiButtonType (Left=0, Center=1, Right=2);
            // the helper takes 0=left, 1=right, 2=center.
            const std::uint32_t kind = element.aux == 0 ? 0 : element.aux == 1 ? 2 : 1;
            const std::uint32_t saved_font = canvas.font;
            canvas.font = 1;
            draw_elements_button_host(canvas, element.text, kind);
            canvas.font = saved_font;
            break;
        }
        case 7: // icon — decoded eagerly when the element was added
            if(element.icon) {
                paint_icon(canvas, element.x, element.y, *element.icon);
            }
            break;
        case 9: // line — firmware routes through canvas_draw_line
            draw_line(canvas, element.x, element.y, element.w, element.h);
            break;
        case 10: // circle — canvas_draw_circle/disc at (x, y) with radius
            draw_circle_impl(canvas, element.x, element.y,
                static_cast<std::int32_t>(element.aux), element.aux2 != 0);
            break;
        default:
            break;
        }
    }
}

bool GuiService::handle_widget_input_host(WidgetObject& widget, InputKey key, InputType type) {
    if(type != InputType::Short && type != InputType::Repeat) return false;
    // Button elements map directly onto their named hardware key.
    for(const auto& element : widget.elements) {
        if(element.kind != 5 || element.callback == 0) continue;
        const bool matches =
            (element.aux == 0 && key == InputKey::Left) ||
            (element.aux == 1 && key == InputKey::Right) ||
            (element.aux == 2 && key == InputKey::Ok);
        if(!matches) continue;
        // ButtonCallback(GuiButtonType result, InputType type, void* context).
        GuestWorkItem work;
        work.function = GuestPtr{element.callback};
        work.args = {element.aux, static_cast<std::uint32_t>(type), element.context, 0};
        work.arg_count = 3;
        work.debug_name = "widget-button";
        work_queue_->push(std::move(work));
        return true;
    }
    return false;
}

Result<void> GuiService::widget_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<WidgetObject>()));
    return Result<void>::success();
}

Result<void> GuiService::widget_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::widget_reset(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto widget = handles_->get<WidgetObject>(handle.value());
    if(!widget) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid widget"));
    widget->elements.clear();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::widget_get_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto widget = handles_->get<WidgetObject>(handle.value());
    if(!widget) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid widget"));
    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = handle.value();
    view->host_widget_kind = 2;
    invocation.set_result_u32(publish_view(view, invocation));
    return Result<void>::success();
}

Result<void> GuiService::widget_add_rect_element(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto widget = handles_->get<WidgetObject>(handle.value());
    if(!widget) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid widget"));
    WidgetElement element;
    element.kind = 1;
    auto x = arg(invocation, 1); auto y = arg(invocation, 2);
    auto w = arg(invocation, 3); auto h = arg(invocation, 4);
    auto radius = arg(invocation, 5); auto fill = arg(invocation, 6);
    if(x) element.x = static_cast<std::int32_t>(x.value());
    if(y) element.y = static_cast<std::int32_t>(y.value());
    if(w) element.w = static_cast<std::int32_t>(w.value());
    if(h) element.h = static_cast<std::int32_t>(h.value());
    if(radius) element.aux = radius.value();
    if(fill) element.aux2 = fill.value();
    widget->elements.push_back(std::move(element));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::widget_add_string_element(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto widget = handles_->get<WidgetObject>(handle.value());
    if(!widget) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid widget"));
    WidgetElement element;
    element.kind = 3;
    auto x = arg(invocation, 1); auto y = arg(invocation, 2);
    if(x) element.x = static_cast<std::int32_t>(x.value());
    if(y) element.y = static_cast<std::int32_t>(y.value());
    // Firmware: (widget, x, y, horizontal, vertical, font, text).
    if(auto h = arg(invocation, 3)) element.h_align = h.value();
    if(auto v = arg(invocation, 4)) element.v_align = v.value();
    if(auto f = arg(invocation, 5)) element.font_kind = f.value();
    auto text_ptr = arg(invocation, 6);
    if(text_ptr && text_ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(text) element.text = std::move(text.value());
    }
    widget->elements.push_back(std::move(element));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::widget_add_string_multiline_element(ApiInvocation& invocation) {
    // Same parameter layout as the single-line variant; kind 8 marks the
    // wrapped multiline draw path (firmware elements_multiline_text_aligned).
    auto result = widget_add_string_element(invocation);
    auto handle = arg(invocation, 0);
    if(result && handle) {
        auto widget = handles_->get<WidgetObject>(handle.value());
        if(widget && !widget->elements.empty()) {
            widget->elements.back().kind = 8;
        }
    }
    return result;
}

Result<void> GuiService::widget_add_text_box_element(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto widget = handles_->get<WidgetObject>(handle.value());
    if(!widget) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid widget"));
    WidgetElement element;
    element.kind = 4;
    auto x = arg(invocation, 1); auto y = arg(invocation, 2);
    auto w = arg(invocation, 3); auto h = arg(invocation, 4);
    if(x) element.x = static_cast<std::int32_t>(x.value());
    if(y) element.y = static_cast<std::int32_t>(y.value());
    if(w) element.w = static_cast<std::int32_t>(w.value());
    if(h) element.h = static_cast<std::int32_t>(h.value());
    auto h_align = arg(invocation, 5);
    auto v_align = arg(invocation, 6);
    if(h_align) element.h_align = h_align.value();
    if(v_align) element.v_align = v_align.value();
    auto strip = arg(invocation, 8);
    element.aux2 = (strip && strip.value() != 0) ? 1 : 0;
    auto text_ptr = arg(invocation, 7);
    if(text_ptr && text_ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(text) element.text = std::move(text.value());
    }
    widget->elements.push_back(std::move(element));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::widget_add_button_element(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto widget = handles_->get<WidgetObject>(handle.value());
    if(!widget) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid widget"));
    WidgetElement element;
    element.kind = 5;
    auto type = arg(invocation, 1);
    auto text_ptr = arg(invocation, 2);
    auto callback = arg(invocation, 3);
    auto context = arg(invocation, 4);
    if(type) element.aux = type.value();
    if(callback) element.callback = callback.value();
    if(context) element.context = context.value();
    if(text_ptr && text_ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(text) element.text = std::move(text.value());
    }
    widget->elements.push_back(std::move(element));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::widget_add_text_scroll_element(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto widget = handles_->get<WidgetObject>(handle.value());
    if(!widget) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid widget"));
    WidgetElement element;
    element.kind = 6;
    auto x = arg(invocation, 1); auto y = arg(invocation, 2);
    auto w = arg(invocation, 3); auto h = arg(invocation, 4);
    if(x) element.x = static_cast<std::int32_t>(x.value());
    if(y) element.y = static_cast<std::int32_t>(y.value());
    if(w) element.w = static_cast<std::int32_t>(w.value());
    if(h) element.h = static_cast<std::int32_t>(h.value());
    auto text_ptr = arg(invocation, 5);
    if(text_ptr && text_ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(text) element.text = std::move(text.value());
    }
    widget->elements.push_back(std::move(element));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::widget_add_icon_element(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto widget = handles_->get<WidgetObject>(handle.value());
    if(!widget) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid widget"));
    WidgetElement element;
    element.kind = 7;
    auto x = arg(invocation, 1); auto y = arg(invocation, 2);
    auto icon = arg(invocation, 3);
    if(x) element.x = static_cast<std::int32_t>(x.value());
    if(y) element.y = static_cast<std::int32_t>(y.value());
    if(icon) {
        element.icon_ptr = icon.value();
        element.icon = decode_icon_frame(invocation.memory(), icon.value(), 0);
    }
    widget->elements.push_back(std::move(element));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::widget_add_line_element(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto widget = handles_->get<WidgetObject>(handle.value());
    if(!widget) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid widget"));
    // Firmware: (widget, x1, y1, x2, y2) — kind 9, drawn as canvas_draw_line.
    WidgetElement element;
    element.kind = 9;
    auto x1 = arg(invocation, 1); auto y1 = arg(invocation, 2);
    auto x2 = arg(invocation, 3); auto y2 = arg(invocation, 4);
    if(x1) element.x = static_cast<std::int32_t>(x1.value());
    if(y1) element.y = static_cast<std::int32_t>(y1.value());
    if(x2) element.w = static_cast<std::int32_t>(x2.value());
    if(y2) element.h = static_cast<std::int32_t>(y2.value());
    widget->elements.push_back(std::move(element));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::widget_add_circle_element(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto widget = handles_->get<WidgetObject>(handle.value());
    if(!widget) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid widget"));
    // Firmware: (widget, x, y, radius, fill) — kind 10.
    WidgetElement element;
    element.kind = 10;
    auto x = arg(invocation, 1); auto y = arg(invocation, 2);
    auto radius = arg(invocation, 3); auto fill = arg(invocation, 4);
    if(x) element.x = static_cast<std::int32_t>(x.value());
    if(y) element.y = static_cast<std::int32_t>(y.value());
    if(radius) element.aux = radius.value();
    if(fill) element.aux2 = fill.value();
    widget->elements.push_back(std::move(element));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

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

Result<void> GuiService::variable_item_get_context(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto item = handles_->get<VariableItemObject>(handle.value());
    if(!item) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid item"));
    invocation.set_result_u32(item->context);
    return Result<void>::success();
}

namespace {

// Firmware text_input.c keyboard geometry, verbatim: three rows of keys
// placed by explicit offsets inside a (1, 29) origin, digits riding the
// right edge of every row, the wide icon keys (backspace 16x9, save 24x11)
// between letters and digits. '\r' and '\b' are the firmware's marker
// glyphs for the save and backspace keys — never inserted as text.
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
} // namespace

std::optional<GuiService::DecodedIcon> GuiService::decode_builtin_icon(const char* name) {
    static std::map<std::string, std::optional<GuiService::DecodedIcon>> cache;
    if(auto it = cache.find(name); it != cache.end()) return it->second;

    std::optional<GuiService::DecodedIcon> result;
    if(const FirmwareIconData* icon = firmware_icon_find(name)) {
        const std::uint8_t* frame = icon->data + icon->frame_offsets[0];
        const std::size_t row_bytes = (icon->width + 7u) / 8u;
        const std::size_t data_size = row_bytes * icon->height;

        GuiService::DecodedIcon decoded;
        decoded.width = icon->width;
        decoded.height = icon->height;
        if(frame[0] != 0) {
            const std::uint32_t compressed_size =
                static_cast<std::uint32_t>(frame[2]) | (static_cast<std::uint32_t>(frame[3]) << 8u);
            HeatshrinkDecoder decoder(frame + 4, compressed_size);
            decoded.bits = decoder.decode(data_size);
        } else {
            decoded.bits.assign(frame + 1, frame + 1 + data_size);
        }
        if(decoded.bits.size() >= data_size) result = std::move(decoded);
    }
    cache.emplace(name, result);
    return result;
}

void GuiService::draw_text_input_host(TextInputObject& input) {
    // The validator message self-hides four virtual seconds after appearing
    // (firmware runs a one-shot timer); the pump supplies virtual time, so
    // the check lives where the overlay is drawn.
    if(input.validator_visible && input.validator_shown_tick != 0 &&
       current_tick_ - input.validator_shown_tick >= 4000) {
        input.validator_visible = false;
    }

    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.orientation = 0;
    canvas.font = 0;

    // Rounded-frame outline from the filled-round primitive: paint the
    // shape, erode one pixel inside with the inverse color — corner rounding
    // stays consistent everywhere because one rasterizer serves both.
    auto rframe = [&](CanvasObject& c, std::int32_t x, std::int32_t y,
                      std::uint32_t w, std::uint32_t h, std::uint32_t radius) {
        const std::uint32_t saved = c.color;
        c.color = 1;
        fill_rect_rounded(c, x, y, w, h, radius);
        c.color = 0;
        fill_rect_rounded(c, x + 1, y + 1, w - 2, h - 2, radius > 0 ? radius - 1 : 0);
        c.color = saved;
    };

    // Firmware layout: primary-font header, then the input box inside a
    // slightly rounded frame — the frame is part of the widget identity,
    // not decoration. Baseline semantics mirror canvas_draw_str.
    if(!input.header.empty()) {
        draw_text(canvas, 2, 8, input.header);
    }
    rframe(canvas, 1, 12, 126, 15, 2);

    // Text scrolls left with a leading ellipsis once it outgrows the box;
    // the firmware measures with the primary font throughout.
    const std::string& text = input.text;
    std::int32_t start_x = 4;
    std::int32_t needed_width = 120;
    auto width_of = [&](const std::string& value) {
        return active_font(canvas).utf8_width(value);
    };
    if(width_of(text) > needed_width) {
        draw_text(canvas, start_x, 22, "...");
        start_x += 6;
        needed_width -= 8;
    }
    std::size_t skip = 0;
    while(skip < text.size() && width_of(text.substr(skip)) > needed_width) {
        ++skip;
    }
    const std::string shown = text.substr(skip);

    if(input.clear_default_text) {
        // Default text rides inverted inside its own box and the first
        // keystroke replaces it wholesale — no cursor in this state.
        const std::int32_t w = width_of(shown);
        fill_rect_rounded(canvas, start_x - 1, 14, static_cast<std::uint32_t>(w) + 2, 10, 2);
        canvas.color = 0;
        draw_text(canvas, start_x, 22, shown);
        canvas.color = 1;
    } else {
        // Firmware's cursor is two hairline bars one pixel apart — reads as
        // a single thick caret at lcd scale.
        const std::int32_t w = width_of(shown);
        draw_text(canvas, start_x + w + 1, 22, "|");
        draw_text(canvas, start_x + w + 2, 22, "|");
        draw_text(canvas, start_x, 22, shown);
    }

    // Keyboard in profont11. Glyphs draw uppercase when the next keystroke
    // would produce uppercase (empty text or the default-text state) — the
    // preview is part of the firmware's sentence-case model.
    canvas.font = 2;
    const bool preview_upper = input.clear_default_text || input.text.empty();
    for(std::uint32_t row = 0; row < kKeyboardRows.size(); ++row) {
        const auto& keys = kKeyboardRows[row];
        for(std::uint32_t column = 0; column < keys.count; ++column) {
            const auto& key = keys.keys[column];
            const std::int32_t kx = kKeyboardOriginX + key.x;
            const std::int32_t ky = kKeyboardOriginY + key.y;
            const bool selected = input.cursor_y == row && input.cursor_x == column;
            if(key.glyph == kEnterKey) {
                auto icon = decode_builtin_icon(selected ? "I_KeySaveSelected_24x11" : "I_KeySave_24x11");
                if(icon) paint_icon(canvas, kx, ky, *icon);
                continue;
            }
            if(key.glyph == kBackspaceKey) {
                auto icon = decode_builtin_icon(selected ? "I_KeyBackspaceSelected_16x9" : "I_KeyBackspace_16x9");
                if(icon) paint_icon(canvas, kx, ky, *icon);
                continue;
            }
            if(selected) {
                canvas.color = 1;
                fill_rect(canvas, kx - 1, ky - 8, 7, 10, true);
                canvas.color = 0;
            }
            const char glyph = preview_upper ? uppercase_of(key.glyph) : key.glyph;
            draw_glyph(canvas, kx, ky, glyph);
            canvas.color = 1;
        }
    }

    if(input.validator_visible) {
        // Firmware overlay: white-out box, double rounded frame, warning
        // dolphin, secondary-font multiline reason. Drawn over the keyboard.
        canvas.font = 1;
        canvas.color = 0;
        fill_rect(canvas, 8, 10, 110, 48, true);
        canvas.color = 1;
        auto dolphin = decode_builtin_icon("I_WarningDolphin_45x42");
        if(dolphin) paint_icon(canvas, 10, 14, *dolphin);
        rframe(canvas, 8, 8, 112, 50, 3);
        rframe(canvas, 9, 9, 110, 48, 2);
        std::int32_t line_y = 20;
        std::string line;
        for(char c : input.validator_error) {
            if(c == '\n') {
                draw_text(canvas, 62, line_y, line);
                line.clear();
                line_y += 9;
            } else {
                line += c;
            }
        }
        if(!line.empty()) draw_text(canvas, 62, line_y, line);
    }
}

bool GuiService::handle_text_input_key(TextInputObject& input, InputKey key, InputType type, GuestMemory& memory) {
    const bool actionable =
        type == InputType::Short || type == InputType::Long || type == InputType::Repeat;
    if(!actionable) return false;

    // Firmware dismissal semantics: while the validator overlay is up, the
    // first real key event hides it and is consumed — it never reaches the
    // keyboard underneath.
    if(input.validator_visible) {
        input.validator_visible = false;
        return true;
    }

    auto write_buffer = [&]() {
        if(input.buffer_ptr == 0 || input.buffer_size == 0) return;
        const std::size_t capacity = input.buffer_size - 1;
        std::string clipped = input.text.substr(0, capacity);
        std::vector<std::byte> bytes(clipped.size() + 1, std::byte{0});
        for(std::size_t i = 0; i < clipped.size(); ++i) bytes[i] = static_cast<std::byte>(clipped[i]);
        (void)memory.write(GuestPtr{input.buffer_ptr}, std::span<const std::byte>(bytes.data(), bytes.size()));
    };

    auto backspace = [&]() {
        // Firmware: with the default text pending the buffer counts as one
        // unit, so a single backspace drops it wholesale.
        if(input.clear_default_text) {
            input.text.clear();
        } else if(!input.text.empty()) {
            input.text.pop_back();
        }
        write_buffer();
    };

    auto complete = [&]() {
        write_buffer();
        GuestWorkItem work;
        work.function = GuestPtr{input.result_callback};
        work.args = {input.context, 0, 0, 0};
        work.arg_count = 1;
        work.debug_name = "text-input-result";
        work_queue_->push(std::move(work));
    };

    // Navigation runs for short, long and repeat alike — the firmware makes
    // no distinction, held keys scroll the cursor through the rows.
    const std::uint32_t rows = static_cast<std::uint32_t>(kKeyboardRows.size());
    if(key == InputKey::Up) {
        if(input.cursor_y > 0) {
            --input.cursor_y;
            // Column correction toward the right-aligned digit keys,
            // verbatim from firmware handle_up/down.
            if(static_cast<std::int32_t>(input.cursor_x) >
               static_cast<std::int32_t>(keyboard_row_size(input.cursor_y)) - 6) {
                ++input.cursor_x;
            }
        }
        return true;
    }
    if(key == InputKey::Down) {
        if(input.cursor_y + 1 < rows) {
            ++input.cursor_y;
            if(static_cast<std::int32_t>(input.cursor_x) >
               static_cast<std::int32_t>(keyboard_row_size(input.cursor_y)) - 4) {
                --input.cursor_x;
            }
        }
        return true;
    }
    if(key == InputKey::Left) {
        if(input.cursor_x > 0) {
            --input.cursor_x;
        } else {
            input.cursor_x = keyboard_row_size(input.cursor_y) - 1;
        }
        return true;
    }
    if(key == InputKey::Right) {
        if(input.cursor_x + 1 < keyboard_row_size(input.cursor_y)) {
            ++input.cursor_x;
        } else {
            input.cursor_x = 0;
        }
        return true;
    }

    if(key == InputKey::Back) {
        if(type == InputType::Short) {
            // Short back is unconsumed: it bubbles to the dispatcher and
            // leaves the input — deletion is the long/repeat press.
            return false;
        }
        backspace();
        return true;
    }

    if(key == InputKey::Ok) {
        const TextInputKeyDef* key_def = keyboard_key(input.cursor_y, input.cursor_x);
        if(key_def == nullptr) return true;
        // Sentence-case model: the next letter is uppercase when the field
        // is empty or the default text is still pending; a long ok press
        // inverts whatever the default would be.
        bool toggle_case = input.text.empty() || input.clear_default_text;
        if(type == InputType::Long) toggle_case = !toggle_case;
        char selected = key_def->glyph;
        if(toggle_case) selected = uppercase_of(selected);

        if(key_def->glyph == kEnterKey) {
            bool valid = true;
            if(input.validator_callback != 0) {
                write_buffer();
                if(input.validator_string_handle == 0) {
                    input.validator_string_handle =
                        handles_->insert(std::make_shared<FuriService::StringObject>());
                }
                if(invoker_ != nullptr) {
                    auto verdict = invoker_->invoke_sync(
                        input.validator_callback,
                        {input.buffer_ptr, input.validator_string_handle, input.validator_context, 0},
                        3);
                    if(verdict) {
                        valid = verdict.value() != 0;
                    } else {
                        // Infrastructure failure (recursion cap, budget) is
                        // not a verdict — firmware has no such outcome, so
                        // the input completes exactly like the pre-validator
                        // flow rather than wedging the user in the keyboard.
                        valid = true;
                    }
                }
                if(!valid) {
                    if(auto object = handles_->get<FuriService::StringObject>(input.validator_string_handle)) {
                        if(object->size > 0 && object->data != 0) {
                            auto bytes = memory.read(GuestPtr{object->data}, object->size);
                            if(bytes) {
                                input.validator_error.assign(
                                    reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size());
                            }
                        }
                    }
                    input.validator_visible = true;
                    input.validator_shown_tick = current_tick_;
                    return true;
                }
            }
            if(valid && input.result_callback != 0 && input.text.size() >= input.minimum_length) {
                complete();
            }
            input.clear_default_text = false;
            return true;
        }

        if(key_def->glyph == kBackspaceKey) {
            backspace();
        } else {
            if(input.clear_default_text) input.text.clear();
            if(input.text.size() + 1 < input.buffer_size) {
                input.text.push_back(selected);
            }
        }
        input.clear_default_text = false;
        write_buffer();
        return true;
    }
    return false;
}

Result<void> GuiService::text_input_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<TextInputObject>()));
    return Result<void>::success();
}

Result<void> GuiService::text_input_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    if(auto input = handles_->get<TextInputObject>(handle.value())) {
        if(input->validator_string_handle != 0) handles_->remove(input->validator_string_handle);
    }
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::text_input_reset(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto input = handles_->get<TextInputObject>(handle.value());
    if(!input) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid text input"));
    input->text.clear();
    input->header.clear();
    input->cursor_x = 0;
    input->cursor_y = 0;
    input->result_callback = 0;
    input->validator_callback = 0;
    input->validator_context = 0;
    input->validator_error.clear();
    input->validator_visible = false;
    input->clear_default_text = false;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::text_input_get_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto input = handles_->get<TextInputObject>(handle.value());
    if(!input) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid text input"));
    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = handle.value();
    view->host_widget_kind = 4;
    invocation.set_result_u32(publish_view(view, invocation));
    return Result<void>::success();
}

Result<void> GuiService::text_input_set_header_text(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto ptr = arg(invocation, 1);
    if(!handle || !ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "header args"));
    auto input = handles_->get<TextInputObject>(handle.value());
    if(!input) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid text input"));
    input->header.clear();
    if(ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(text) input->header = std::move(text.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::text_input_set_result_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    auto context = arg(invocation, 2);
    auto buffer = arg(invocation, 3);
    auto size = arg(invocation, 4);
    if(!handle || !callback || !context || !buffer || !size) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "result callback args"));
    }
    auto input = handles_->get<TextInputObject>(handle.value());
    if(!input) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid text input"));
    input->result_callback = callback.value();
    input->context = context.value();
    input->buffer_ptr = buffer.value();
    input->buffer_size = size.value();
    // clear_default_text is a bool in the sixth abi slot (first stack arg):
    // the buffer content shows inverted until the first keystroke replaces
    // it. Either way the buffer content is the initial text — firmware
    // seeds the model from it unconditionally.
    auto clear_default = arg(invocation, 5);
    input->clear_default_text = clear_default && clear_default.value() != 0;
    if(buffer.value() != 0) {
        auto existing = read_guest_cstring(invocation.memory(), GuestPtr{buffer.value()});
        if(existing) {
            input->text = existing.value();
            // Firmware: editing an already-filled buffer starts with the
            // cursor parked on the save key — renames are one ok-press
            // longer than the text, not a keyboard hike.
            if(!input->text.empty()) {
                input->cursor_y = 2;
                input->cursor_x = 8;
            }
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::text_input_set_minimum_length(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto length = arg(invocation, 1);
    if(!handle || !length) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "minimum length args"));
    auto input = handles_->get<TextInputObject>(handle.value());
    if(!input) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid text input"));
    input->minimum_length = length.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::refresh_file_browser_entries(FileBrowserObject& browser) {
    browser.entries.clear();
    if(directory_lister_) {
        browser.entries = directory_lister_(browser.current_path);
    }
    if(std::getenv("NARVAL_TRACE_FILEBROWSER") != nullptr) {
        fprintf(stderr, "[filebrowser] refresh '%s' entries=%zu:",
            browser.current_path.c_str(), browser.entries.size());
        for(const auto& e : browser.entries) fprintf(stderr, " %s%s", e.name.c_str(), e.is_directory ? "/" : "");
        fprintf(stderr, "\n");
    }
    if(!browser.extension_filter.empty()) {
        std::vector<FileBrowserEntry> filtered;
        for(const auto& entry : browser.entries) {
            if(entry.is_directory) {
                filtered.push_back(entry);
                continue;
            }
            if(entry.name.size() >= browser.extension_filter.size() &&
               entry.name.compare(entry.name.size() - browser.extension_filter.size(),
                                  browser.extension_filter.size(), browser.extension_filter) == 0) {
                filtered.push_back(entry);
            }
        }
        browser.entries = std::move(filtered);
    }
    if(browser.hide_dot_files) {
        browser.entries.erase(
            std::remove_if(browser.entries.begin(), browser.entries.end(),
                [](const FileBrowserEntry& entry) { return !entry.name.empty() && entry.name.front() == '.'; }),
            browser.entries.end());
    }
    if(browser.selected >= browser.entries.size() && !browser.entries.empty()) {
        browser.selected = static_cast<std::uint32_t>(browser.entries.size()) - 1;
    }
}

void GuiService::draw_file_browser_host(FileBrowserObject& browser) {
    // Layout ported from firmware modules/file_browser.c: rows of 12 px
    // starting at y=3 (FRAME_HEIGHT/Y_OFFSET), selection as a black box with
    // white corner dots and inverted ink, up to 5 rows visible (LIST_ITEMS),
    // 10x10 type icons at x=2, names at x=15 on the row baseline, "<Empty>"
    // centered both axes when the folder has nothing to show.
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.orientation = 0;
    canvas.font = 1;

    constexpr std::int32_t frame_height = 12;
    constexpr std::int32_t y_offset = 3;
    constexpr std::uint32_t visible = 5;

    // 10x10 type glyphs, one byte per row bit 0 = leftmost pixel. Folder is
    // the firmware directory shape (tabbed outline), file the dog-eared
    // sheet; both stay recognizable at this size without icon assets.
    static constexpr std::uint8_t folder_icon[10] = {
        0x00, 0x70, 0x88, 0xfc, 0x82, 0x82, 0x82, 0x82, 0xfc, 0x00,
    };
    static constexpr std::uint8_t file_icon[10] = {
        0x00, 0x7c, 0x82, 0x8e, 0x82, 0x82, 0x82, 0x82, 0xfe, 0x00,
    };
    auto draw_icon = [&](const std::uint8_t* rows, std::int32_t ix, std::int32_t iy) {
        for(std::int32_t yy = 0; yy < 10; ++yy) {
            for(std::int32_t xx = 0; xx < 8; ++xx) {
                if((rows[yy] >> xx) & 1u) set_canvas_pixel(canvas, ix + xx, iy + yy);
            }
        }
    };

    const std::uint32_t count = static_cast<std::uint32_t>(browser.entries.size());
    const bool show_scrollbar = count > visible;
    const std::int32_t row_width = show_scrollbar ? 122 : 127;
    std::size_t first = 0;
    if(browser.selected >= visible) first = browser.selected - visible + 1;

    const u8g2::Font font = active_font(canvas);
    for(std::uint32_t i = 0; i < visible && first + i < browser.entries.size(); ++i) {
        const std::size_t row = first + i;
        const auto& entry = browser.entries[row];
        const std::int32_t frame_top = y_offset + static_cast<std::int32_t>(i) * frame_height;
        const bool selected_row = row == browser.selected;
        if(selected_row) {
            // browser_draw_frame: solid box, then white dots nibble the
            // corners back so the frame edge reads as a bracket.
            canvas.color = 1;
            fill_rect(canvas, 0, frame_top, static_cast<std::uint32_t>(row_width), frame_height, true);
            canvas.color = 0;
            set_canvas_pixel(canvas, 0, frame_top);
            set_canvas_pixel(canvas, 1, frame_top);
            set_canvas_pixel(canvas, 0, frame_top + 1);
            set_canvas_pixel(canvas, 0, frame_top + frame_height - 1);
            set_canvas_pixel(canvas, row_width - 1, frame_top);
            set_canvas_pixel(canvas, row_width - 1, frame_top + frame_height - 1);
        } else {
            canvas.color = 1;
        }
        draw_icon(entry.is_directory ? folder_icon : file_icon, 2, frame_top + 1);

        std::string label = entry.name;
        if(!entry.is_directory && browser.hide_ext) {
            const auto dot = label.rfind('.');
            if(dot != std::string::npos) label = label.substr(0, dot);
        }
        // elements_scrollable_text_line clips to the row width; scrolling
        // animation is not modeled, so overlong names truncate with an
        // ellipsis at the exact pixel boundary instead.
        const std::int32_t max_width = (show_scrollbar ? 104 : 110);
        while(!label.empty() && font.utf8_width(label) > max_width) {
            label.pop_back();
        }
        draw_text(canvas, 15, y_offset + 9 + static_cast<std::int32_t>(i) * frame_height, label);
        canvas.color = 1;
    }

    if(show_scrollbar) {
        draw_scrollbar(canvas, browser.selected, count);
    }

    if(browser.entries.empty()) {
        canvas.color = 1;
        const std::string empty = "<Empty>";
        const std::int32_t width = font.utf8_width(empty);
        // canvas_draw_str_aligned center/center: the pen lands on the
        // mid-x minus half the string width, baseline shifted up by half
        // the reference ascent from the vertical center.
        draw_text(canvas, 64 - width / 2, 32 + font.ascent() / 2, empty);
    }
}

bool GuiService::handle_file_browser_key(FileBrowserObject& browser, InputKey key, InputType type, GuestMemory& memory) {
    // Firmware file_browser_view_input_callback types: up/down navigate on
    // Short AND Repeat, everything else fires on Short only. Accepting Press
    // here double-fired every tap — once on the press edge, once on the
    // synthesized short.
    if(key == InputKey::Up || key == InputKey::Down) {
        if(type != InputType::Short && type != InputType::Repeat) return false;
    } else if(type != InputType::Short) {
        return false;
    }

    if(key == InputKey::Up && !browser.entries.empty()) {
        browser.selected = browser.selected == 0
            ? static_cast<std::uint32_t>(browser.entries.size()) - 1
            : browser.selected - 1;
        return true;
    }
    if(key == InputKey::Down && !browser.entries.empty()) {
        browser.selected = (browser.selected + 1) % static_cast<std::uint32_t>(browser.entries.size());
        return true;
    }
    if(key == InputKey::Ok && !browser.entries.empty() && browser.selected < browser.entries.size()) {
        const auto& entry = browser.entries[browser.selected];
        if(entry.name == "..") {
            const auto slash = browser.current_path.rfind('/');
            if(slash != std::string::npos && slash > 0) {
                browser.current_path = browser.current_path.substr(0, slash);
            } else {
                browser.current_path = "/ext";
            }
            browser.selected = 0;
            refresh_file_browser_entries(browser);
            return true;
        }
        if(entry.is_directory) {
            browser.current_path += "/" + entry.name;
            browser.selected = 0;
            refresh_file_browser_entries(browser);
            return true;
        }
        const std::string full_path = browser.current_path + "/" + entry.name;
        if(std::getenv("NARVAL_TRACE_FILEBROWSER") != nullptr) {
            fprintf(stderr, "[filebrowser] pick '%s' writer=%d result_handle=%x\n",
                full_path.c_str(), string_writer_ ? 1 : 0, browser.result_string_handle);
        }
        if(string_writer_ && browser.result_string_handle != 0) {
            (void)string_writer_(browser.result_string_handle, full_path, memory);
        }
        browser.completed = true;
        browser.picked = true;
        return true;
    }
    if(key == InputKey::Back) {
        if(browser.current_path != browser.base_path && browser.current_path.size() > browser.base_path.size()) {
            const auto slash = browser.current_path.rfind('/');
            if(slash != std::string::npos && slash > 0) {
                browser.current_path = browser.current_path.substr(0, slash);
            } else {
                browser.current_path = browser.base_path;
            }
            browser.selected = 0;
            refresh_file_browser_entries(browser);
            return true;
        }
        browser.completed = true;
        browser.picked = false;
        return true;
    }
    return false;
}

std::optional<std::uint32_t> GuiService::try_satisfy_file_browser(const WaitDescriptor& wait) {
    if(wait.reason != WaitReason::FileBrowserPick) return std::nullopt;
    auto browser = handles_->get<FileBrowserObject>(wait.object_handle);
    if(std::getenv("NARVAL_TRACE_WAIT") != nullptr) {
        fprintf(stderr, "[wait] filebrowser eval handle=%u found=%d completed=%d\n",
            wait.object_handle, browser ? 1 : 0, browser ? (browser->completed ? 1 : 0) : -1);
    }
    if(browser == nullptr) return 0;
    if(!browser->completed) return std::nullopt;
    if(modal_file_browser_ == browser) modal_file_browser_.reset();
    return browser->picked ? 1u : 0u;
}

Result<void> GuiService::dialog_file_browser_show(ApiInvocation& invocation) {
    auto result_string = arg(invocation, 1);
    auto path_string = arg(invocation, 2);
    if(!result_string || !path_string) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "file browser args"));
    }

    auto browser = std::make_shared<FileBrowserObject>();
    browser->result_string_handle = result_string.value();
    browser->current_path = "/ext";
    browser->base_path = "/ext";

    auto options_ptr = arg(invocation, 3);
    if(options_ptr && options_ptr.value() != 0) {
        auto options = invocation.memory().read(GuestPtr{options_ptr.value()}, 28);
        if(options) {
            const auto& raw = options.value();
            auto read32 = [&](std::size_t offset) {
                std::uint32_t value = 0;
                for(int b = 0; b < 4; ++b) {
                    value |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(raw[offset + b])) << (b * 8);
                }
                return value;
            };
            const std::uint32_t ext_ptr = read32(0);
            const std::uint32_t base_ptr = read32(4);
            browser->hide_dot_files = static_cast<std::uint8_t>(raw[9]) != 0;
            browser->hide_ext = static_cast<std::uint8_t>(raw[16]) != 0;
            if(ext_ptr != 0) {
                auto extension = read_guest_cstring(invocation.memory(), GuestPtr{ext_ptr});
                if(extension) browser->extension_filter = std::move(extension.value());
            }
            if(base_ptr != 0) {
                auto base = read_guest_cstring(invocation.memory(), GuestPtr{base_ptr});
                if(base && !base.value().empty()) {
                    browser->base_path = base.value();
                    browser->current_path = base.value();
                }
            }
            if(std::getenv("NARVAL_TRACE_FILEBROWSER") != nullptr) {
                fprintf(stderr, "[filebrowser] options ext_ptr=%x base_ptr=%x base='%s' ext='%s'\n",
                    ext_ptr, base_ptr, browser->base_path.c_str(), browser->extension_filter.c_str());
            }
        }
    }

    if(std::getenv("NARVAL_TRACE_FILEBROWSER") != nullptr) {
        auto path_str = read_guest_cstring(invocation.memory(), GuestPtr{path_string.value()});
        fprintf(stderr, "[filebrowser] show path_arg='%s' current='%s'\n",
            path_str ? path_str.value().c_str() : "?", browser->current_path.c_str());
    }
    const std::uint32_t browser_handle = handles_->insert(browser);

    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = browser_handle;
    view->host_widget_kind = 5;
    const std::uint32_t view_handle = handles_->insert(view);

    if(auto dispatcher = active_dispatcher()) {
        dispatcher->views[view_handle] = view_handle;
        dispatcher->current_view = view_handle;
        dispatcher->redraw_pending = true;
    }

    auto obj = handles_->get<FileBrowserObject>(browser_handle);
    if(obj) refresh_file_browser_entries(*obj);

    modal_file_browser_ = browser;

    WaitDescriptor wait;
    wait.reason = WaitReason::FileBrowserPick;
    wait.object_handle = browser_handle;
    invocation.request_block(wait, 0);
    return Result<void>::success();
}

Result<void> GuiService::dialog_file_browser_set_basic_options(ApiInvocation& invocation) {
    auto options_ptr = arg(invocation, 0);
    auto extension_ptr = arg(invocation, 1);
    if(!options_ptr || !extension_ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "options args"));
    std::vector<std::byte> bytes(28, std::byte{0});
    auto put32 = [&](std::size_t offset, std::uint32_t value) {
        bytes[offset] = static_cast<std::byte>(value & 0xff);
        bytes[offset + 1] = static_cast<std::byte>((value >> 8) & 0xff);
        bytes[offset + 2] = static_cast<std::byte>((value >> 16) & 0xff);
        bytes[offset + 3] = static_cast<std::byte>((value >> 24) & 0xff);
    };
    put32(0, extension_ptr.value());
    if(extension_ptr.value() != 0) {
        auto base = read_guest_cstring(invocation.memory(), GuestPtr{extension_ptr.value()});
        (void)base;
    }
    // base_path defaults to the sd root in firmware semantics.
    auto written = invocation.memory().write(GuestPtr{options_ptr.value()}, std::span<const std::byte>(bytes.data(), bytes.size()));
    if(!written) return Result<void>::failure(written.error());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::draw_popup_host(PopupObject& popup) {
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.orientation = 0;

    // Firmware popup_view_draw_callback: the header renders in FontPrimary,
    // the body text in FontSecondary — the body font is dramatically
    // narrower, and several firmware layouts (the NFC hold-card screen
    // among them) only fit their intended width because of it.
    if(popup.icon) {
        paint_icon(canvas, popup.icon_x, popup.icon_y, *popup.icon);
    }
    canvas.font = 0; // FontPrimary
    draw_aligned_multiline_host(canvas, popup.header, static_cast<std::int32_t>(popup.header_x),
        static_cast<std::int32_t>(popup.header_y), popup.header_h_align, popup.header_v_align);
    canvas.font = 1; // FontSecondary
    draw_aligned_multiline_host(canvas, popup.text, static_cast<std::int32_t>(popup.text_x),
        static_cast<std::int32_t>(popup.text_y), popup.text_h_align, popup.text_v_align);
    canvas.font = 0;
}

bool GuiService::handle_popup_key(PopupObject& popup) {
    if(popup.callback == 0) return false;
    GuestWorkItem work;
    work.function = GuestPtr{popup.callback};
    work.args = {popup.context, 0, 0, 0};
    work.arg_count = 1;
    work.debug_name = "popup-key";
    work_queue_->push(std::move(work));
    return true;
}

Result<void> GuiService::popup_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<PopupObject>()));
    return Result<void>::success();
}

Result<void> GuiService::popup_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    const std::uint32_t resolved = resolve_popup_handle(handle.value());
    embedded_popup_map_.erase(handle.value());
    handles_->remove(resolved);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::popup_reset(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto popup = handles_->get<PopupObject>(resolve_popup_handle(handle.value()));
    if(popup) {
        popup->header.clear();
        popup->text.clear();
        popup->callback = 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::popup_get_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto popup = handles_->get<PopupObject>(resolve_popup_handle(handle.value()));
    if(!popup) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid popup"));
    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = handle.value();
    view->host_widget_kind = 6;
    invocation.set_result_u32(publish_view(view, invocation));
    return Result<void>::success();
}

Result<void> GuiService::popup_set_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    if(!handle || !callback) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "callback args"));
    auto popup = handles_->get<PopupObject>(resolve_popup_handle(handle.value()));
    if(popup) popup->callback = callback.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::popup_set_context(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto context = arg(invocation, 1);
    if(!handle || !context) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "context args"));
    auto popup = handles_->get<PopupObject>(resolve_popup_handle(handle.value()));
    if(popup) popup->context = context.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::popup_set_header(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto ptr = arg(invocation, 1);
    auto x = arg(invocation, 2);
    auto y = arg(invocation, 3);
    if(!handle || !ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "header args"));
    auto popup = handles_->get<PopupObject>(resolve_popup_handle(handle.value()));
    if(!popup) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid popup"));
    popup->header.clear();
    if(ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(text) popup->header = std::move(text.value());
    }
    if(x) popup->header_x = x.value();
    if(y) popup->header_y = y.value();
    if(auto h = arg(invocation, 4)) popup->header_h_align = h.value();
    if(auto v = arg(invocation, 5)) popup->header_v_align = v.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::popup_set_text(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto ptr = arg(invocation, 1);
    auto x = arg(invocation, 2);
    auto y = arg(invocation, 3);
    if(!handle || !ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "text args"));
    auto popup = handles_->get<PopupObject>(resolve_popup_handle(handle.value()));
    if(!popup) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid popup"));
    popup->text.clear();
    if(ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(text) popup->text = std::move(text.value());
    }
    if(x) popup->text_x = x.value();
    if(y) popup->text_y = y.value();
    if(auto h = arg(invocation, 4)) popup->text_h_align = h.value();
    if(auto v = arg(invocation, 5)) popup->text_v_align = v.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::popup_set_icon(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto popup = handles_->get<PopupObject>(resolve_popup_handle(handle.value()));
    if(popup) {
        auto x = arg(invocation, 1);
        auto y = arg(invocation, 2);
        auto icon = arg(invocation, 3);
        if(x) popup->icon_x = static_cast<std::int32_t>(x.value());
        if(y) popup->icon_y = static_cast<std::int32_t>(y.value());
        if(icon) {
            popup->icon_ptr = icon.value();
            popup->icon = decode_icon_frame(invocation.memory(), icon.value(), 0);
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::popup_set_timeout(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::popup_enable_timeout(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::popup_disable_timeout(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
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

void GuiService::draw_aligned_multiline_host(CanvasObject& canvas, const std::string& content,
    std::int32_t x, std::int32_t y, std::uint32_t horizontal, std::uint32_t vertical) {
    // Port of elements_multiline_text_aligned: lines wrap at the width the
    // horizontal alignment leaves available, vertical alignment shifts the
    // first baseline, and each line is positioned per canvas_draw_str_aligned.
    if(content.empty()) return;
    const u8g2::Font font = active_font(canvas);
    const std::int32_t font_height = font.ascent() - font.descent();
    std::int32_t px_left = 0;
    if(horizontal == 4) { // AlignCenter
        px_left = x > 64 ? (128 - x) * 2 : x * 2;
    } else if(horizontal == 1) { // AlignRight
        px_left = x;
    } else {
        px_left = 128 - x;
    }
    if(px_left < 8) px_left = 8;

    std::vector<std::string> lines;
    std::string remaining = content;
    while(!remaining.empty()) {
        const std::size_t newline = remaining.find('\n');
        const std::string segment = remaining.substr(0, newline);
        std::int32_t width = font.utf8_width(segment);
        std::size_t fit = segment.size();
        while(fit > 0 && width > px_left) {
            --fit;
            width = font.utf8_width(segment.substr(0, fit));
        }
        if(fit == 0 && !segment.empty()) fit = 1;
        lines.push_back(segment.substr(0, fit));
        if(newline != std::string::npos && newline <= fit) {
            remaining = remaining.substr(newline + 1);
        } else {
            remaining = remaining.size() > fit ? remaining.substr(fit) : "";
        }
    }

    std::int32_t line_y = y;
    if(vertical == 3) { // AlignBottom
        line_y -= font_height * static_cast<std::int32_t>(lines.size() - 1);
    } else if(vertical == 4) { // AlignCenter
        line_y -= font_height * static_cast<std::int32_t>(lines.size() - 1) / 2;
    }
    for(const std::string& line : lines) {
        std::int32_t line_x = x;
        const std::int32_t width = font.utf8_width(line);
        if(horizontal == 1) {
            line_x -= width;
        } else if(horizontal == 4) {
            line_x -= width / 2;
        }
        std::int32_t baseline = line_y;
        if(vertical == 2) { // AlignTop
            baseline += font.ascent();
        } else if(vertical == 4) {
            baseline += font.ascent() / 2;
        }
        draw_text(canvas, line_x, baseline, line);
        line_y += font_height;
        if(line_y > 64) break;
    }
}

void GuiService::draw_elements_button_host(CanvasObject& canvas, const std::string& label, std::uint32_t kind) {
    // Port of firmware elements_button_left/center/right: 12px black boxes
    // bottom-anchored at row 52, inverted text on baseline y-3, arrow icons
    // extracted byte-exact from firmware assets; the right button trails its
    // icon. kind: 0=left, 1=right, other=center (GuiButtonType ordering).
    static constexpr std::uint8_t button_left_icon[4] = {0x08, 0x1c, 0x3e, 0x7f};
    static constexpr std::uint8_t button_center_icon[7] = {0x1c, 0x22, 0x5d, 0x5d, 0x5d, 0x22, 0x1c};
    static constexpr std::uint8_t button_right_icon[4] = {0x7f, 0x3e, 0x1c, 0x08};

    const std::uint8_t* icon = button_center_icon;
    std::int32_t icon_width = 7;
    bool icon_first = true;
    if(kind == 0) {
        icon = button_left_icon;
        icon_width = 4;
    } else if(kind == 1) {
        icon = button_right_icon;
        icon_width = 4;
        icon_first = false;
    }

    const u8g2::Font font = active_font(canvas);
    constexpr std::int32_t button_height = 12;
    constexpr std::int32_t vertical_offset = 3;
    constexpr std::int32_t y_bottom = 64;
    const std::int32_t horizontal_offset = (kind != 0 && kind != 1) ? 1 : 3;
    const std::int32_t icon_width_with_offset = icon_width + 3;
    const std::int32_t string_width = font.utf8_width(label);
    const std::int32_t button_width = string_width + horizontal_offset * 2 + icon_width_with_offset;

    std::int32_t box_x = 0;
    if(kind == 0) {
        box_x = 0;
    } else if(kind == 1) {
        box_x = 128 - button_width;
    } else {
        box_x = (128 - button_width) / 2;
    }

    fill_rect(canvas, box_x, y_bottom - button_height, button_width, button_height, true);
    canvas.color = 0;
    const std::int32_t icon_y = y_bottom - 7 - vertical_offset;
    if(icon_first) {
        for(std::int32_t xx = 0; xx < icon_width; ++xx) {
            for(std::int32_t yy = 0; yy < 7; ++yy) {
                if((icon[xx] >> yy) & 1u) set_canvas_pixel(canvas, box_x + horizontal_offset + xx, icon_y + yy);
            }
        }
        draw_text(canvas, box_x + horizontal_offset + icon_width_with_offset,
                  y_bottom - vertical_offset, label);
    } else {
        draw_text(canvas, box_x + horizontal_offset, y_bottom - vertical_offset, label);
        const std::int32_t ix = box_x + button_width - horizontal_offset - icon_width;
        for(std::int32_t xx = 0; xx < icon_width; ++xx) {
            for(std::int32_t yy = 0; yy < 7; ++yy) {
                if((icon[xx] >> yy) & 1u) set_canvas_pixel(canvas, ix + xx, icon_y + yy);
            }
        }
    }
    canvas.color = 1;
}

void GuiService::draw_dialog_ex_host(DialogExObject& dialog) {
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.orientation = 0;

    if(dialog.icon) {
        paint_icon(canvas, dialog.icon_x, dialog.icon_y, *dialog.icon);
    }
    // Firmware dialog_ex: header in FontPrimary, body text FontSecondary —
    // same split as the popup.
    canvas.font = 0;
    draw_aligned_multiline_host(canvas, dialog.header_layout.content, dialog.header_layout.x,
        dialog.header_layout.y, dialog.header_layout.horizontal, dialog.header_layout.vertical);
    canvas.font = 1;
    draw_aligned_multiline_host(canvas, dialog.text_layout.content, dialog.text_layout.x,
        dialog.text_layout.y, dialog.text_layout.horizontal, dialog.text_layout.vertical);
    canvas.font = 0;

    if(!dialog.left_button.empty()) {
        draw_elements_button_host(canvas, dialog.left_button, 0);
    }
    if(!dialog.center_button.empty()) {
        draw_elements_button_host(canvas, dialog.center_button, 2);
    }
    if(!dialog.right_button.empty()) {
        draw_elements_button_host(canvas, dialog.right_button, 1);
    }
}

std::optional<std::uint32_t> GuiService::dialog_key_result(
    const DialogExObject& dialog, InputKey key) {
    // DialogMessageButton mapping: back=0, left=1, center=2, right=3.
    switch(key) {
    case InputKey::Left:
        if(dialog.left_button.empty()) return std::nullopt;
        return 1;
    case InputKey::Ok:
        if(dialog.center_button.empty()) return std::nullopt;
        return 2;
    case InputKey::Right:
        if(dialog.right_button.empty()) return std::nullopt;
        return 3;
    case InputKey::Back:
        return 0;
    default:
        return std::nullopt;
    }
}

bool GuiService::handle_dialog_ex_key(DialogExObject& dialog, InputKey key) {
    const auto result = dialog_key_result(dialog, key);
    if(!result) return false;
    if(dialog.result_callback != 0) {
        GuestWorkItem work;
        work.function = GuestPtr{dialog.result_callback};
        work.args = {*result, dialog.context, 0, 0};
        work.arg_count = 2;
        work.debug_name = "dialog-ex-result";
        work_queue_->push(std::move(work));
    }
    return true;
}

Result<void> GuiService::dialog_ex_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<DialogExObject>()));
    return Result<void>::success();
}

Result<void> GuiService::dialog_ex_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::dialog_ex_reset(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dialog = handles_->get<DialogExObject>(handle.value());
    if(dialog) *dialog = DialogExObject{};
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::dialog_ex_get_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dialog = handles_->get<DialogExObject>(handle.value());
    if(!dialog) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid dialog"));
    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = handle.value();
    view->host_widget_kind = 8;
    invocation.set_result_u32(publish_view(view, invocation));
    return Result<void>::success();
}

Result<void> GuiService::dialog_ex_set_header(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto ptr = arg(invocation, 1);
    if(!handle || !ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "header args"));
    auto dialog = handles_->get<DialogExObject>(handle.value());
    if(!dialog) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid dialog"));
    dialog->header_layout.content.clear();
    if(ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(text) dialog->header_layout.content = std::move(text.value());
    }
    // Firmware signature: (dialog, text, x, y, horizontal, vertical).
    if(auto x = arg(invocation, 2)) dialog->header_layout.x = static_cast<std::int32_t>(x.value());
    if(auto y = arg(invocation, 3)) dialog->header_layout.y = static_cast<std::int32_t>(y.value());
    if(auto h = arg(invocation, 4)) dialog->header_layout.horizontal = h.value();
    if(auto v = arg(invocation, 5)) dialog->header_layout.vertical = v.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::dialog_ex_set_text(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto ptr = arg(invocation, 1);
    if(!handle || !ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "text args"));
    auto dialog = handles_->get<DialogExObject>(handle.value());
    if(!dialog) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid dialog"));
    dialog->text_layout.content.clear();
    if(ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(text) dialog->text_layout.content = std::move(text.value());
    }
    if(auto x = arg(invocation, 2)) dialog->text_layout.x = static_cast<std::int32_t>(x.value());
    if(auto y = arg(invocation, 3)) dialog->text_layout.y = static_cast<std::int32_t>(y.value());
    if(auto h = arg(invocation, 4)) dialog->text_layout.horizontal = h.value();
    if(auto v = arg(invocation, 5)) dialog->text_layout.vertical = v.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::dialog_ex_set_icon(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dialog = handles_->get<DialogExObject>(handle.value());
    if(dialog) {
        auto icon = arg(invocation, 3);
        if(icon) {
            dialog->icon_ptr = icon.value();
            dialog->icon = decode_icon_frame(invocation.memory(), icon.value(), 0);
        }
        auto x = arg(invocation, 1);
        auto y = arg(invocation, 2);
        if(x) dialog->icon_x = static_cast<std::int32_t>(x.value());
        if(y) dialog->icon_y = static_cast<std::int32_t>(y.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::dialog_ex_set_left_button_text(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto ptr = arg(invocation, 1);
    if(!handle || !ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "button args"));
    auto dialog = handles_->get<DialogExObject>(handle.value());
    if(!dialog) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid dialog"));
    dialog->left_button.clear();
    if(ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(text) dialog->left_button = std::move(text.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::dialog_ex_set_center_button_text(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto ptr = arg(invocation, 1);
    if(!handle || !ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "button args"));
    auto dialog = handles_->get<DialogExObject>(handle.value());
    if(!dialog) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid dialog"));
    dialog->center_button.clear();
    if(ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(text) dialog->center_button = std::move(text.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::dialog_ex_set_right_button_text(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto ptr = arg(invocation, 1);
    if(!handle || !ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "button args"));
    auto dialog = handles_->get<DialogExObject>(handle.value());
    if(!dialog) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid dialog"));
    dialog->right_button.clear();
    if(ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(text) dialog->right_button = std::move(text.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::dialog_ex_set_result_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    if(!handle || !callback) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "callback args"));
    auto dialog = handles_->get<DialogExObject>(handle.value());
    if(dialog) dialog->result_callback = callback.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::dialog_ex_set_context(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto context = arg(invocation, 1);
    if(!handle || !context) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "context args"));
    auto dialog = handles_->get<DialogExObject>(handle.value());
    if(dialog) dialog->context = context.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::dialog_message_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<DialogExObject>()));
    return Result<void>::success();
}

Result<void> GuiService::dialog_message_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::dialog_message_set_header(ApiInvocation& invocation) {
    return dialog_ex_set_header(invocation);
}

Result<void> GuiService::dialog_message_set_text(ApiInvocation& invocation) {
    return dialog_ex_set_text(invocation);
}

Result<void> GuiService::dialog_message_set_buttons(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dialog = handles_->get<DialogExObject>(handle.value());
    if(!dialog) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid dialog"));
    for(int button = 0; button < 3; ++button) {
        auto ptr = arg(invocation, static_cast<std::size_t>(button + 1));
        if(!ptr) continue;
        std::string label;
        if(ptr.value() != 0) {
            auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
            if(text) label = std::move(text.value());
        }
        if(button == 0) dialog->left_button = label;
        else if(button == 1) dialog->center_button = label;
        else dialog->right_button = label;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::dialog_message_show(ApiInvocation& invocation) {
    auto message_handle = arg(invocation, 1);
    if(!message_handle) return Result<void>::failure(message_handle.error());
    auto message = handles_->get<DialogExObject>(message_handle.value());
    if(!message) return Result<void>::failure(
        Error::make(ErrorCode::InvalidArgument, "invalid dialog message"));
    // Firmware semantics: block until the user picks a button, then return
    // the DialogMessageButton code. The dialog renders modally above the UI.
    modal_dialog_message_ = message;
    dialog_message_result_.reset();
    WaitDescriptor wait;
    wait.reason = WaitReason::DialogMessage;
    wait.object_handle = message_handle.value();
    invocation.request_block(wait, 0);
    return Result<void>::success();
}

void GuiService::draw_loading_host() {
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.orientation = 0;
    static const char* frames[] = {"|", "/", "-", "\\"};
    static std::uint32_t frame = 0;
    frame = (frame + 1) % 4;
    draw_text(canvas, 60, 28, frames[frame]);
}

Result<void> GuiService::loading_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<LoadingObject>()));
    return Result<void>::success();
}

Result<void> GuiService::loading_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::loading_get_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = handle.value();
    view->host_widget_kind = 9;
    invocation.set_result_u32(publish_view(view, invocation));
    return Result<void>::success();
}

Result<void> GuiService::byte_input_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<ByteInputObject>()));
    return Result<void>::success();
}

Result<void> GuiService::byte_input_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::byte_input_get_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    if(!handles_->get<ByteInputObject>(handle.value())) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid byte input handle"));
    }
    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = handle.value();
    view->host_widget_kind = 10;
    invocation.set_result_u32(publish_view(view, invocation));
    return Result<void>::success();
}

Result<void> GuiService::byte_input_set_header_text(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto text_ptr = arg(invocation, 1);
    if(!handle || !text_ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "header args"));
    auto input = handles_->get<ByteInputObject>(handle.value());
    if(!input) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid byte input"));
    input->header.clear();
    if(text_ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(!text) return Result<void>::failure(text.error());
        input->header = std::move(text.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::byte_input_set_result_callback(ApiInvocation& invocation) {
    // (input, input_cb, changed_cb, context, uint8_t* bytes, uint8_t count)
    auto handle = arg(invocation, 0);
    auto result_cb = arg(invocation, 1);
    auto changed_cb = arg(invocation, 2);
    auto context = arg(invocation, 3);
    auto bytes_ptr = arg(invocation, 4);
    auto bytes_count = arg(invocation, 5);
    if(!handle || !result_cb || !changed_cb || !context || !bytes_ptr || !bytes_count) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "byte input callback args"));
    }
    auto input = handles_->get<ByteInputObject>(handle.value());
    if(!input) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid byte input"));
    input->result_callback = result_cb.value();
    input->changed_callback = changed_cb.value();
    input->context = context.value();
    input->buffer_ptr = bytes_ptr.value();
    input->bytes_count = bytes_count.value();
    input->bytes.assign(bytes_count.value(), 0);
    if(bytes_ptr.value() != 0) {
        auto raw = invocation.memory().read(GuestPtr{bytes_ptr.value()}, bytes_count.value());
        if(raw) {
            for(std::size_t i = 0; i < raw.value().size() && i < input->bytes.size(); ++i) {
                input->bytes[i] = static_cast<std::uint8_t>(raw.value()[i]);
            }
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

// Firmware byte_input.c truth: a hex keyboard at origin (7,31) with two rows
// (0-7 + backspace, 8-F + enter), a byte strip row (-1) and a mini nibble
// editor row (-2). Navigation moves vertically between keyboard and strip;
// the strip scrolls a window of at most 8 bytes.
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

namespace {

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

} // namespace

void GuiService::draw_byte_input_host(ByteInputObject& input) {
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.orientation = 0;
    canvas.font = 0;

    const std::uint32_t visible = std::min<std::uint32_t>(input.bytes_count, kByteMaxDrawable);
    const std::int32_t text_x = input.selected_row == -1 ? 7 : 8;
    const std::int32_t text_y = 25;

    if(input.selected_row == -1) {
        // Strip-selected view: inverted highlight band behind the whole strip.
        fill_rect(canvas, 0, 12, 127, 19, true);
        canvas.color = 0;
        fill_rect(canvas, 6, 14, 115, 15, false);
        canvas.color = 1;
        // Invert-mode strip drawing below handles its own colors.
    } else {
        fill_rect(canvas, 6, 14, 116, 15, false);
    }
    if(input.selected_row != -1) {
        auto left = decode_builtin_icon("I_ButtonLeftSmall_3x5");
        if(left) paint_icon(canvas, 2, 19, *left);
        auto right = decode_builtin_icon("I_ButtonRightSmall_3x5");
        if(right) paint_icon(canvas, 123, 19, *right);
    } else {
        auto left = decode_builtin_icon("I_ButtonLeftSmall_3x5");
        if(left) paint_icon(canvas, 2, 19, *left);
        auto right = decode_builtin_icon("I_ButtonRightSmall_3x5");
        if(right) paint_icon(canvas, 122, 19, *right);
    }

    for(std::uint32_t i = input.first_visible_byte;
        i < input.first_visible_byte + visible && i < input.bytes.size();
        ++i) {
        const std::int32_t pos = static_cast<std::int32_t>(i - input.first_visible_byte);
        const std::int32_t bx = text_x + pos * 14;
        const std::uint8_t byte = input.bytes[i];
        const bool selected = i == input.selected_byte;

        if(input.selected_row == -1) {
            // Inverted strip selection: whole byte cell inverted.
            if(selected) {
                fill_rect(canvas, bx + 1, text_y - 9, 13, 11, true);
                canvas.color = 0;
                char hi[2] = {byte_nibble_glyph(byte, true), 0};
                char lo[2] = {byte_nibble_glyph(byte, false), 0};
                draw_text(canvas, bx + 2, text_y, hi);
                draw_text(canvas, bx + 8, text_y, lo);
                canvas.color = 1;
            } else {
                char hi[2] = {byte_nibble_glyph(byte, true), 0};
                char lo[2] = {byte_nibble_glyph(byte, false), 0};
                draw_text(canvas, bx + 2, text_y, hi);
                draw_text(canvas, bx + 8, text_y, lo);
            }
            continue;
        }

        if(selected) {
            // Frame around the byte plus per-nibble inversion of the edited half.
            fill_rect(canvas, bx, text_y - 9, 15, 11, false);
            if(input.selected_row == -2) {
                auto up = decode_builtin_icon("I_arrow_nano_up");
                if(up) paint_icon(canvas, bx + 6, text_y - 14, *up);
                auto down = decode_builtin_icon("I_arrow_nano_down");
                if(down) paint_icon(canvas, bx + 6, text_y + 5, *down);
            }
            char hi[2] = {byte_nibble_glyph(byte, true), 0};
            char lo[2] = {byte_nibble_glyph(byte, false), 0};
            if(input.high_nibble) {
                // High nibble inverted: black box behind, white glyph.
                fill_rect(canvas, bx + 1, text_y - 8, 7, 9, true);
                canvas.color = 0;
                draw_text(canvas, bx + 2, text_y, hi);
                canvas.color = 1;
                draw_text(canvas, bx + 8, text_y, lo);
            } else {
                draw_text(canvas, bx + 2, text_y, hi);
                fill_rect(canvas, bx + 7, text_y - 8, 7, 9, true);
                canvas.color = 0;
                draw_text(canvas, bx + 8, text_y, lo);
                canvas.color = 1;
            }
        } else {
            char hi[2] = {byte_nibble_glyph(byte, true), 0};
            char lo[2] = {byte_nibble_glyph(byte, false), 0};
            draw_text(canvas, bx + 2, text_y, hi);
            draw_text(canvas, bx + 8, text_y, lo);
        }
    }

    if(input.selected_row == -2) {
        // Mini editor chrome: return hint, centered save button, byte index.
        auto back = decode_builtin_icon("I_Pin_back_arrow_10x8");
        if(back) paint_icon(canvas, 3, 1, *back);
        draw_text(canvas, 16, 9, "back to keyboard");
        // elements_button_center("Save") approximation: framed centered label.
        const std::string save = "Save";
        const std::int32_t width = static_cast<std::int32_t>(save.size()) * 6 + 8;
        fill_rect_rounded(canvas, (128 - width) / 2, 52, width, 12, 2);
        canvas.color = 0;
        draw_text(canvas, (128 - width) / 2 + 4, 62, save);
        canvas.color = 1;
        if(input.bytes_count > 1) {
            char index[16];
            (void)snprintf(index, sizeof(index), "%u", input.selected_byte + 1);
            draw_text(canvas, 8 + 75, 40, index);
        }
    } else {
        if(input.selected_row == -1) {
            auto arrow = decode_builtin_icon("I_SmallArrowUp_3x5");
            if(arrow) paint_icon(canvas, 3, 4, *arrow);
            draw_text(canvas, 10, 9, "Move up for alternate input");
        } else if(!input.header.empty()) {
            draw_text(canvas, 2, 9, input.header);
        }

        // Hex keyboard.
        for(std::int32_t row = 0; row < 2; ++row) {
            std::uint32_t count = 0;
            const ByteInputKeyPos* keys = byte_row(row, count);
            for(std::uint32_t column = 0; column < count; ++column) {
                const ByteInputKeyPos& key = keys[column];
                const bool selected =
                    input.selected_row == row && input.selected_column == column;
                const std::int32_t kx = kByteKeyboardOriginX + key.x;
                const std::int32_t ky = kByteKeyboardOriginY + key.y;
                if(key.glyph == kByteEnter) {
                    auto icon = decode_builtin_icon(selected ? "I_KeySaveSelected_24x11" : "I_KeySave_24x11");
                    if(icon) paint_icon(canvas, kx, ky, *icon);
                    continue;
                }
                if(key.glyph == kByteBackspace) {
                    auto icon = decode_builtin_icon(selected ? "I_KeyBackspaceSelected_16x9" : "I_KeyBackspace_16x9");
                    if(icon) paint_icon(canvas, kx, ky, *icon);
                    continue;
                }
                if(selected) {
                    fill_rect(canvas, kx - 3, ky - 10, 11, 13, true);
                    canvas.color = 0;
                } else if(input.selected_row == -1 && row == 0 && input.selected_column == column) {
                    // Strip mode keeps the last keyboard position as a frame hint.
                    fill_rect(canvas, kx - 3, ky - 10, 11, 13, false);
                }
                char glyph[2] = {key.glyph, 0};
                draw_text(canvas, kx, ky, glyph);
                canvas.color = 1;
            }
        }
    }
}

bool GuiService::handle_byte_input_key(ByteInputObject& input, InputKey key, InputType type, GuestMemory& memory) {
    // Firmware input filter: navigation/activation on short and repeat;
    // long/repeat backspace semantics on back; short back is only consumed
    // inside the mini editor and otherwise bubbles into navigation.
    const bool keyboard_selected = input.selected_row >= 0;
    if(input.bytes.empty()) return false;

    auto writeback = [&]() {
        if(input.buffer_ptr != 0) {
            std::vector<std::byte> raw(input.bytes.size());
            for(std::size_t i = 0; i < input.bytes.size(); ++i) raw[i] = static_cast<std::byte>(input.bytes[i]);
            (void)memory.write(GuestPtr{input.buffer_ptr}, raw);
        }
    };
    auto call_changed = [&]() {
        writeback();
        if(input.changed_callback != 0) {
            GuestWorkItem work;
            work.function = GuestPtr{input.changed_callback};
            work.args = {input.context, 0, 0, 0};
            work.arg_count = 1;
            work.debug_name = "byte-input-changed";
            work_queue_->push(std::move(work));
        }
    };
    auto call_save = [&]() {
        writeback();
        if(input.result_callback != 0) {
            GuestWorkItem work;
            work.function = GuestPtr{input.result_callback};
            work.args = {input.context, 0, 0, 0};
            work.arg_count = 1;
            work.debug_name = "byte-input-result";
            work_queue_->push(std::move(work));
        }
    };
    auto inc_byte = [&]() {
        if(input.selected_byte < input.bytes_count - 1) {
            input.selected_byte += 1;
            if(input.bytes_count > kByteMaxDrawable &&
               input.selected_byte - input.first_visible_byte > (kByteMaxDrawable - 2) &&
               input.first_visible_byte < input.bytes_count - kByteMaxDrawable) {
                input.first_visible_byte++;
            }
        }
    };
    auto dec_byte = [&]() {
        if(input.selected_byte > 0) {
            input.selected_byte -= 1;
            if(input.selected_byte - input.first_visible_byte < 1 && input.first_visible_byte > 0) {
                input.first_visible_byte--;
            }
        }
    };
    auto clear_selected_byte = [&]() {
        input.bytes[input.selected_byte] = 0;
        input.high_nibble = true;
        dec_byte();
        call_changed();
    };
    auto set_nibble = [&](char glyph) {
        std::uint8_t value = 0;
        if(glyph >= '0' && glyph <= '9') {
            value = static_cast<std::uint8_t>(glyph - '0');
        } else if(glyph >= 'A' && glyph <= 'F') {
            value = static_cast<std::uint8_t>(glyph - 'A' + 10);
        }
        auto& byte = input.bytes[input.selected_byte];
        if(input.high_nibble) {
            byte = static_cast<std::uint8_t>((byte & 0x0f) | (value << 4));
        } else {
            byte = static_cast<std::uint8_t>((byte & 0xf0) | value);
        }
        if(input.high_nibble) {
            input.high_nibble = false;
        } else {
            inc_byte();
            input.high_nibble = true;
        }
        call_changed();
    };

    if(type == InputType::Short && key == InputKey::Back) {
        if(input.selected_row == -2) {
            input.selected_row += 1;
            return true;
        }
        return false;
    }
    if((type == InputType::Long || type == InputType::Repeat) && key == InputKey::Back) {
        clear_selected_byte();
        return true;
    }
    if(type != InputType::Short && type != InputType::Repeat) return false;

    if(key == InputKey::Left || key == InputKey::Right) {
        const int direction = key == InputKey::Left ? -1 : 1;
        if(keyboard_selected) {
            std::uint32_t count = 0;
            (void)byte_row(input.selected_row, count);
            if(direction < 0) {
                input.selected_column = input.selected_column == 0 ? count - 1 : input.selected_column - 1;
            } else {
                input.selected_column = (input.selected_column + 1) % count;
            }
            return true;
        }
        if(input.selected_row == -1) {
            if(direction > 0) {
                inc_byte();
            } else {
                dec_byte();
            }
            return true;
        }
        // Mini editor: nibble-granular horizontal movement, firmware exact.
        if(direction > 0) {
            if(input.selected_byte < input.bytes_count - 1 || input.high_nibble) {
                if(!input.high_nibble) {
                    input.high_nibble = true;
                    inc_byte();
                } else {
                    input.high_nibble = false;
                }
            }
        } else {
            if(input.selected_byte > 0 || !input.high_nibble) {
                if(input.high_nibble) {
                    input.high_nibble = false;
                    dec_byte();
                } else {
                    input.high_nibble = true;
                }
            }
        }
        return true;
    }

    if(key == InputKey::Up) {
        if(input.selected_row > -2) {
            input.selected_row -= 1;
        } else {
            // Mini editor: increment the active nibble.
            auto& byte = input.bytes[input.selected_byte];
            if(!input.high_nibble) {
                byte = static_cast<std::uint8_t>((byte & 0xf0) | ((byte + 1) & 0x0f));
            } else {
                byte = static_cast<std::uint8_t>(((byte + 0x10) & 0xf0) | (byte & 0x0f));
            }
            call_changed();
        }
        return true;
    }
    if(key == InputKey::Down) {
        if(input.selected_row != -2) {
            if(keyboard_selected) {
                if(input.selected_row < 1) input.selected_row += 1;
            } else {
                // Strip: down returns toward the keyboard.
                input.selected_row += 1;
                input.high_nibble = true;
            }
        } else {
            auto& byte = input.bytes[input.selected_byte];
            if(!input.high_nibble) {
                byte = static_cast<std::uint8_t>((byte & 0xf0) | ((byte - 1) & 0x0f));
            } else {
                byte = static_cast<std::uint8_t>(((byte - 0x10) & 0xf0) | (byte & 0x0f));
            }
            call_changed();
        }
        return true;
    }

    if(key == InputKey::Ok) {
        if(keyboard_selected) {
            std::uint32_t count = 0;
            const ByteInputKeyPos* keys = byte_row(input.selected_row, count);
            if(input.selected_column < count) {
                const char glyph = keys[input.selected_column].glyph;
                if(glyph == kByteEnter) {
                    call_save();
                } else if(glyph == kByteBackspace) {
                    clear_selected_byte();
                } else {
                    set_nibble(glyph);
                }
            }
            return true;
        }
        if(input.selected_row == -2) {
            call_save();
            return true;
        }
        // Strip: ok returns to the keyboard.
        input.selected_row += 1;
        input.high_nibble = true;
        return true;
    }

    return false;
}

Result<void> GuiService::number_input_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<NumberInputObject>()));
    return Result<void>::success();
}

Result<void> GuiService::number_input_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::number_input_get_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    if(!handles_->get<NumberInputObject>(handle.value())) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid number input"));
    }
    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = handle.value();
    view->host_widget_kind = 11;
    invocation.set_result_u32(publish_view(view, invocation));
    return Result<void>::success();
}

Result<void> GuiService::number_input_set_header_text(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto text_ptr = arg(invocation, 1);
    if(!handle || !text_ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "header args"));
    auto input = handles_->get<NumberInputObject>(handle.value());
    if(!input) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid number input"));
    input->header.clear();
    if(text_ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(!text) return Result<void>::failure(text.error());
        input->header = std::move(text.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::number_input_set_result_callback(ApiInvocation& invocation) {
    // (input, callback(context, int32_t number), context, current, min, max)
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    auto context = arg(invocation, 2);
    auto current = arg(invocation, 3);
    auto min_value = arg(invocation, 4);
    auto max_value = arg(invocation, 5);
    if(!handle || !callback || !context || !current || !min_value || !max_value) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "number input args"));
    }
    auto input = handles_->get<NumberInputObject>(handle.value());
    if(!input) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid number input"));
    input->result_callback = callback.value();
    input->context = context.value();
    input->min_value = static_cast<std::int32_t>(min_value.value());
    input->max_value = static_cast<std::int32_t>(max_value.value());
    // Firmware clamps the seed value into range and prints it verbatim —
    // the empty-display-for-zero convention only appears later through
    // digit editing, not here.
    std::int32_t seed = static_cast<std::int32_t>(current.value());
    if(seed < input->min_value) seed = input->min_value;
    if(seed > input->max_value) seed = input->max_value;
    input->current_number = seed;
    input->digits = std::to_string(seed);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

namespace {
// Firmware number_input.c truth: two keyboard rows at origin (7,31).
// Row 0: digits 0-4 at y=12 plus backspace at x=103,y=4; row 1: digits 5-9,
// sign at x=55,y=17 (only when the range spans zero) and enter at x=95,y=17.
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

void GuiService::draw_number_input_host(NumberInputObject& input) {
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.orientation = 0;
    canvas.font = 0;

    // Firmware: slightly rounded frame around the value, plain text inside.
    // The host canvas approximates the elements helper as a 1px outline,
    // same as the api-level elements_slightly_rounded_frame implementation.
    fill_rect(canvas, 6, 14, 116, 15, false);
    if(!input.digits.empty()) {
        draw_text(canvas, 8, 25, input.digits);
    }
    if(!input.header.empty()) {
        canvas.font = 0;
        draw_text(canvas, 2, 9, input.header);
    }

    for(std::size_t row = 0; row < 2; ++row) {
        std::size_t count = 0;
        const NumberInputKeyPos* keys = number_row(row, count);
        for(std::size_t column = 0; column < count; ++column) {
            const NumberInputKeyPos& key = keys[column];
            if(key.glyph == kNumberSign && !number_use_sign(input.min_value, input.max_value)) continue;
            const bool selected = input.selected_row == row && input.selected_column == column;
            const std::int32_t kx = kNumberKeyboardOriginX + key.x;
            const std::int32_t ky = kNumberKeyboardOriginY + key.y;
            if(key.glyph == kNumberEnter) {
                const bool blocked = number_too_small(input.digits, input.min_value) || number_too_large(input.digits, input.max_value);
                const char* icon_name = blocked
                    ? (selected ? "I_KeySaveBlockedSelected_24x11" : "I_KeySaveBlocked_24x11")
                    : (selected ? "I_KeySaveSelected_24x11" : "I_KeySave_24x11");
                auto icon = decode_builtin_icon(icon_name);
                if(icon) paint_icon(canvas, kx, ky, *icon);
                continue;
            }
            if(key.glyph == kNumberBackspace) {
                auto icon = decode_builtin_icon(selected ? "I_KeyBackspaceSelected_16x9" : "I_KeyBackspace_16x9");
                if(icon) paint_icon(canvas, kx, ky, *icon);
                continue;
            }
            if(key.glyph == kNumberSign) {
                auto icon = decode_builtin_icon(selected ? "I_KeySignSelected_21x11" : "I_KeySign_21x11");
                if(icon) paint_icon(canvas, kx, ky, *icon);
                continue;
            }
            if(selected) {
                fill_rect(canvas, kx - 3, ky - 10, 11, 13, true);
                canvas.color = 0;
            }
            char glyph[2] = {key.glyph, 0};
            draw_text(canvas, kx, ky, glyph);
            canvas.color = 1;
        }
    }
}

bool GuiService::handle_number_input_key(NumberInputObject& input, InputKey key, InputType type) {
    // Firmware filter: short/long/repeat all activate navigation keys, and
    // back is not consumed at all — it bubbles into dispatcher navigation.
    if(type != InputType::Short && type != InputType::Long && type != InputType::Repeat) return false;
    const bool navigation_key =
        key == InputKey::Left || key == InputKey::Right ||
        key == InputKey::Up || key == InputKey::Down || key == InputKey::Ok;
    if(!navigation_key) return false;

    const bool use_sign = number_use_sign(input.min_value, input.max_value);
    auto column_count = [use_sign](std::size_t row) {
        return number_row_columns(row, use_sign);
    };

    if(key == InputKey::Up) {
        if(input.selected_row > 0) {
            input.selected_row--;
            const std::size_t columns = column_count(input.selected_row);
            if(input.selected_column > columns - 1) input.selected_column = columns - 1;
        }
        return true;
    }
    if(key == InputKey::Down) {
        if(input.selected_row < 1) {
            if(input.selected_column >= column_count(input.selected_row) - 1) {
                input.selected_column = column_count(input.selected_row + 1) - 1;
            }
            input.selected_row += 1;
        }
        return true;
    }
    if(key == InputKey::Left) {
        const std::size_t columns = column_count(input.selected_row);
        input.selected_column = input.selected_column == 0 ? columns - 1 : input.selected_column - 1;
        return true;
    }
    if(key == InputKey::Right) {
        const std::size_t columns = column_count(input.selected_row);
        input.selected_column = (input.selected_column + 1) % columns;
        return true;
    }

    // Ok: dispatch on the selected key.
    std::size_t count = 0;
    const NumberInputKeyPos* keys = number_row(input.selected_row, count);
    // Row arrays include the sign slot even when hidden; map the visible
    // column back to the raw key index.
    std::size_t raw_column = input.selected_column;
    if(!use_sign && input.selected_row == 1) {
        // Sign hidden: visible columns index digits 5-9 then enter directly.
        // Sign sits at raw index 5; visible columns >= 5 shift by one.
        if(raw_column >= 5) raw_column += 1;
    }
    if(raw_column >= count) return true;
    const char selected = keys[raw_column].glyph;

    if(selected == kNumberEnter) {
        // Firmware: out-of-range values simply cannot be saved — typing
        // through them is allowed because valid numbers may sit behind them.
        if(number_too_large(input.digits, input.max_value) || number_too_small(input.digits, input.min_value)) return true;
        input.current_number = number_parse(input.digits);
        if(input.result_callback != 0) {
            GuestWorkItem work;
            work.function = GuestPtr{input.result_callback};
            work.args = {input.context, static_cast<std::uint32_t>(input.current_number), 0, 0};
            work.arg_count = 2;
            work.debug_name = "number-input-result";
            work_queue_->push(std::move(work));
        }
        return true;
    }
    if(selected == kNumberBackspace) {
        const std::size_t length = input.digits.size();
        if(length < 1 || (length < 2 && input.current_number <= 0)) return true;
        input.digits.pop_back();
        input.current_number = number_parse(input.digits);
        return true;
    }
    if(selected == kNumberSign) {
        const std::int32_t number = number_parse(input.digits);
        if(number == 0 && input.digits != "-") {
            input.digits = "-";
            return true;
        }
        const std::int32_t negated = number * -1;
        input.digits = std::to_string(negated);
        if(number_too_large(input.digits, input.max_value) || number_too_small(input.digits, input.min_value)) {
            input.digits = std::to_string(input.current_number);
            return true;
        }
        input.current_number = number_parse(input.digits);
        if(input.current_number == 0) input.digits.clear();
        return true;
    }

    // Digit key.
    input.digits += selected;
    if((input.max_value >= 0 && number_too_large(input.digits, input.max_value)) ||
       (input.min_value < 0 && number_too_small(input.digits, input.min_value))) {
        input.digits = std::to_string(input.current_number);
        return true;
    }
    input.current_number = number_parse(input.digits);
    if(input.current_number == 0) input.digits.clear();
    return true;
}

Result<void> GuiService::file_browser_alloc(ApiInvocation& invocation) {
    auto result_path_handle = arg(invocation, 0);
    if(!result_path_handle) return Result<void>::failure(result_path_handle.error());
    auto browser = std::make_shared<FileBrowserObject>();
    browser->result_string_handle = result_path_handle.value();
    browser->base_path = "/ext";
    browser->current_path = "/ext";
    invocation.set_result_u32(handles_->insert(browser));
    return Result<void>::success();
}

Result<void> GuiService::file_browser_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::file_browser_get_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    if(!handles_->get<FileBrowserObject>(handle.value())) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid file browser"));
    }
    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = handle.value();
    view->host_widget_kind = 13;
    invocation.set_result_u32(publish_view(view, invocation));
    return Result<void>::success();
}

Result<void> GuiService::file_browser_configure(ApiInvocation& invocation) {
    // (browser, ext, base_path, skip_assets, hide_dot, file_icon, hide_ext)
    auto handle = arg(invocation, 0);
    auto ext_ptr = arg(invocation, 1);
    auto base_ptr = arg(invocation, 2);
    if(!handle || !ext_ptr || !base_ptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "browser configure args"));
    }
    auto browser = handles_->get<FileBrowserObject>(handle.value());
    if(!browser) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid file browser"));
    browser->extension_filter.clear();
    if(ext_ptr.value() != 0) {
        auto ext = read_guest_cstring(invocation.memory(), GuestPtr{ext_ptr.value()});
        if(ext) browser->extension_filter = std::move(ext.value());
    }
    if(base_ptr.value() != 0) {
        auto base = read_guest_cstring(invocation.memory(), GuestPtr{base_ptr.value()});
        if(base && !base.value().empty()) {
            browser->base_path = std::move(base.value());
            browser->current_path = browser->base_path;
        }
    }
    auto hide_dot = arg(invocation, 4);
    auto hide_ext = arg(invocation, 6);
    if(hide_dot) browser->hide_dot_files = hide_dot.value() != 0;
    if(hide_ext) browser->hide_ext = hide_ext.value() != 0;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::file_browser_start(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto path_handle = arg(invocation, 1);
    if(!handle || !path_handle) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "browser start args"));
    auto browser = handles_->get<FileBrowserObject>(handle.value());
    if(!browser) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid file browser"));
    if(string_reader_ && path_handle.value() != 0) {
        const std::string path = string_reader_(path_handle.value(), invocation.memory());
        if(!path.empty()) browser->current_path = path;
    }
    browser->completed = false;
    browser->picked = false;
    browser->callback_sent = false;
    refresh_file_browser_entries(*browser);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::file_browser_stop(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::file_browser_set_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    auto context = arg(invocation, 2);
    if(!handle || !callback || !context) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "browser callback args"));
    }
    auto browser = handles_->get<FileBrowserObject>(handle.value());
    if(!browser) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid file browser"));
    browser->select_callback = callback.value();
    browser->select_context = context.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::text_input_set_validator(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    auto context = arg(invocation, 2);
    if(!handle || !callback || !context) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "set validator args"));
    auto input = handles_->get<TextInputObject>(handle.value());
    if(!input) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid text input"));
    input->validator_callback = callback.value();
    input->validator_context = context.value();
    return Result<void>::success();
}

Result<void> GuiService::text_input_get_validator_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "get validator args"));
    auto input = handles_->get<TextInputObject>(handle.value());
    if(!input) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid text input"));
    invocation.set_result_u32(input->validator_callback);
    return Result<void>::success();
}

Result<void> GuiService::text_input_get_validator_callback_context(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "get validator context args"));
    auto input = handles_->get<TextInputObject>(handle.value());
    if(!input) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid text input"));
    invocation.set_result_u32(input->validator_context);
    return Result<void>::success();
}

Result<void> GuiService::validator_is_file_alloc_init(ApiInvocation& invocation) {
    auto object = std::make_shared<ValidatorIsFileObject>();
    for(int i = 0; i < 3; ++i) {
        auto ptr = arg(invocation, i);
        if(!ptr) return Result<void>::failure(ptr.error());
        std::string text;
        if(ptr.value() != 0) {
            auto read = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
            if(read) text = std::move(read.value());
        }
        if(i == 0) object->folder = std::move(text);
        else if(i == 1) object->extension = std::move(text);
        else object->current_name = std::move(text);
    }
    invocation.set_result_u32(handles_->insert(std::move(object)));
    return Result<void>::success();
}

Result<void> GuiService::validator_is_file_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(handle && handle.value() != 0) (void)handles_->remove(handle.value());
    return Result<void>::success();
}

Result<void> GuiService::validator_is_file_callback(ApiInvocation& invocation) {
    // Firmware signature: bool callback(const char* text, FuriString* error,
    // void* context). Validates the candidate filename against the folder:
    // empty names and names colliding with existing files are rejected, with
    // the reason written into the error string when one is provided.
    auto text_ptr = arg(invocation, 0);
    auto error_handle = arg(invocation, 1);
    auto context_handle = arg(invocation, 2);
    if(!text_ptr || !error_handle || !context_handle) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "validator callback args"));
    }
    auto validator = handles_->get<ValidatorIsFileObject>(context_handle.value());
    if(!validator) {
        invocation.set_result_u32(1);
        return Result<void>::success();
    }
    std::string text;
    if(text_ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(read) text = std::move(read.value());
    }

    std::string error_text;
    const bool valid = validate_file_name(vfs_, validator->folder, validator->extension, validator->current_name, text, error_text);
    if(!valid && error_handle.value() != 0 && heap_ != nullptr) {
        write_furi_string_object(*handles_, *heap_, error_handle.value(), error_text, invocation.memory());
    }
    invocation.set_result_u32(valid ? 1u : 0u);
    return Result<void>::success();
}

Result<void> GuiService::dialog_message_show_storage_error(ApiInvocation& invocation) {
    // Firmware dialogs.c convenience helper: build a one-button modal with the
    // storage error text and block until dismissed.
    auto error_ptr = arg(invocation, 1);
    if(!error_ptr) return Result<void>::failure(error_ptr.error());
    std::string error_text;
    if(error_ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{error_ptr.value()});
        if(read) error_text = std::move(read.value());
    }
    auto message = std::make_shared<DialogExObject>();
    message->header_layout.content = "Storage error";
    message->header_layout.x = 64;
    message->header_layout.y = 4;
    message->header_layout.horizontal = 4; // AlignCenter
    message->header_layout.vertical = 2;   // AlignTop
    message->text_layout.content = error_text;
    message->text_layout.x = 64;
    message->text_layout.y = 20;
    message->text_layout.horizontal = 4;
    message->text_layout.vertical = 2;
    message->right_button = "Back";
    modal_dialog_message_ = message;
    dialog_message_result_.reset();
    WaitDescriptor wait;
    wait.reason = WaitReason::DialogMessage;
    wait.object_handle = 0;
    invocation.request_block(wait, 0);
    return Result<void>::success();
}

} // namespace narval
