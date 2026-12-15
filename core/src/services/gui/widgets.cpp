#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <narval/services/gui_service.h>

#include <narval/services/furi_service.h>
#include <narval/storage/virtual_filesystem.h>

#include <narval/application/fap_image_loader.h>
#include <narval/services/firmware_assets.h>

#include <algorithm>
#include <cstdlib>
#include <narval/memory/guest_string.h>
#include <narval/services/u8g2_font.h>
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
        case 3: // string / string multiline
        case 4: // text box
        case 6: { // text scroll
            std::string remaining = element.text;
            std::int32_t line_y = element.y;
            const std::int32_t max_width = element.w > 0 ? element.w : 128 - element.x;
            while(!remaining.empty()) {
                std::size_t chars_per_line = static_cast<std::size_t>(std::max<std::int32_t>(max_width / 6, 1));
                std::string line = remaining.substr(0, chars_per_line);
                remaining = remaining.size() > chars_per_line ? remaining.substr(chars_per_line) : "";
                draw_text(canvas, element.x, line_y, line);
                line_y += 9;
                if(element.kind == 3 && remaining.empty()) break;
                if(element.h > 0 && line_y >= element.y + element.h) break;
            }
            break;
        }
        case 5: { // button
            const std::int32_t width = static_cast<std::int32_t>(element.text.size()) * 6 + 8;
            std::int32_t x = 0;
            if(element.aux == 0) x = 4;                     // left
            else if(element.aux == 1) x = 128 - width - 4;  // right
            else x = (128 - width) / 2;                     // center
            fill_rect(canvas, x, 54, width, 10, true);
            canvas.color = 0;
            draw_text(canvas, x + 4, 56, element.text);
            canvas.color = 1;
            break;
        }
        case 7: // icon — placeholder box until compressed icons decode
            fill_rect(canvas, element.x, element.y, 8, 1, true);
            fill_rect(canvas, element.x, element.y + 7, 8, 1, true);
            fill_rect(canvas, element.x, element.y, 1, 8, true);
            fill_rect(canvas, element.x + 7, element.y, 1, 8, true);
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
    // args 3,4 alignment; arg 5 font; text at arg 6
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
    return widget_add_string_element(invocation);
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
    if(icon) element.icon_ptr = icon.value();
    widget->elements.push_back(std::move(element));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::draw_variable_item_list_host(VariableItemListObject& list) {
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.orientation = 0;

    const std::int32_t line_height = 12;
    std::int32_t y = 2;
    for(std::size_t row = 0; row < list.items.size() && y + line_height <= 64; ++row) {
        auto item = handles_->get<VariableItemObject>(list.items[row]);
        if(!item) continue;
        if(row == list.selected) {
            fill_rect(canvas, 0, y, 128, line_height, true);
            canvas.color = 0;
        }
        draw_text(canvas, 3, y + 2, item->label);
        std::string value = item->value_text;
        if(value.empty() && item->values_count > 0) {
            value = std::to_string(item->current_index);
        }
        if(!value.empty()) {
            const std::int32_t vx = 128 - static_cast<std::int32_t>(value.size()) * 6 - 10;
            draw_text(canvas, vx, y + 2, value);
        }
        canvas.color = 1;
        y += line_height;
    }
}

bool GuiService::handle_variable_item_list_input_host(VariableItemListObject& list, InputKey key, InputType type) {
    if(type != InputType::Short && type != InputType::Repeat) return false;
    if(list.items.empty()) return false;

    if(key == InputKey::Up) {
        list.selected = list.selected == 0
            ? static_cast<std::uint32_t>(list.items.size()) - 1
            : list.selected - 1;
        return true;
    }
    if(key == InputKey::Down) {
        list.selected = (list.selected + 1) % static_cast<std::uint32_t>(list.items.size());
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

constexpr std::array<const char*, 4> kKeyboardRows{
    "1234567890",
    "qwertyuiop",
    "asdfghjkl;",
    "zxcvbnm<>_",
};

char keyboard_key_at(std::uint32_t x, std::uint32_t y, bool uppercase) {
    if(y >= kKeyboardRows.size()) return '\0';
    const char* row = kKeyboardRows[y];
    const std::size_t len = std::strlen(row);
    if(x >= len) return '\0';
    char c = row[x];
    if(uppercase && c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return c;
}

} // namespace

void GuiService::draw_text_input_host(TextInputObject& input) {
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.orientation = 0;

    if(!input.validator_error.empty()) {
        std::string first_line = input.validator_error.substr(0, input.validator_error.find('\n'));
        draw_text(canvas, 2, 0, first_line);
    } else if(!input.header.empty()) {
        draw_text(canvas, 2, 0, input.header);
    }
    fill_rect(canvas, 2, 12, 124, 11, true);
    canvas.color = 0;
    std::string shown = input.text.empty() ? std::string(" ") : input.text;
    if(shown.size() > 19) shown = shown.substr(shown.size() - 19);
    draw_text(canvas, 4, 14, shown);
    canvas.color = 1;

    const std::int32_t key_w = 12;
    const std::int32_t key_h = 9;
    const std::int32_t origin_y = 28;
    for(std::uint32_t row = 0; row < kKeyboardRows.size(); ++row) {
        const char* keys = kKeyboardRows[row];
        for(std::uint32_t col = 0; col < std::strlen(keys); ++col) {
            const std::int32_t x = static_cast<std::int32_t>(col) * key_w + 2;
            const std::int32_t y = origin_y + static_cast<std::int32_t>(row) * key_h;
            char c = keyboard_key_at(col, row, input.uppercase);
            const bool selected = input.cursor_x == col && input.cursor_y == row;
            if(selected) {
                fill_rect(canvas, x, y, key_w - 1, key_h - 1, true);
                canvas.color = 0;
            }
            draw_text(canvas, x + 3, y + 1, std::string(1, c));
            canvas.color = 1;
        }
    }
}

bool GuiService::handle_text_input_key(TextInputObject& input, InputKey key, InputType type, GuestMemory& memory) {
    if(type != InputType::Short && type != InputType::Repeat && type != InputType::Long) return false;

    auto write_buffer = [&]() {
        if(input.buffer_ptr == 0 || input.buffer_size == 0) return;
        const std::size_t capacity = input.buffer_size - 1;
        std::string clipped = input.text.substr(0, capacity);
        std::vector<std::byte> bytes(clipped.size() + 1, std::byte{0});
        for(std::size_t i = 0; i < clipped.size(); ++i) bytes[i] = static_cast<std::byte>(clipped[i]);
        (void)memory.write(GuestPtr{input.buffer_ptr}, std::span<const std::byte>(bytes.data(), bytes.size()));
    };

    if(type == InputType::Long && key == InputKey::Back) {
        // Host-side validation mirror: the corpus-wide usage pattern passes
        // validator_is_file_callback with a ValidatorIsFileObject context, so
        // validating that object host-side covers file-save flows without a
        // round-trip through guest code. Custom guest validators are not
        // invoked (rare); input completes unvalidated for them.
        if(input.validator_context != 0) {
            if(auto validator = handles_->get<ValidatorIsFileObject>(input.validator_context)) {
                std::string error_text;
                if(!validate_file_name(vfs_, validator->folder, validator->extension, validator->current_name, input.text, error_text)) {
                    input.validator_error = error_text;
                    return true;
                }
                input.validator_error.clear();
            }
        }
        if(input.result_callback != 0) {
            write_buffer();
            GuestWorkItem work;
            work.function = GuestPtr{input.result_callback};
            work.args = {input.context, 0, 0, 0};
            work.arg_count = 1;
            work.debug_name = "text-input-result";
            work_queue_->push(std::move(work));
        }
        return true;
    }

    if(key == InputKey::Back) {
        if(!input.text.empty()) {
            input.text.pop_back();
            write_buffer();
        }
        return true;
    }
    if(key == InputKey::Left && input.cursor_x > 0) {
        --input.cursor_x;
        return true;
    }
    if(key == InputKey::Right) {
        const char* row = kKeyboardRows[input.cursor_y];
        if(input.cursor_x + 1 < std::strlen(row)) ++input.cursor_x;
        return true;
    }
    if(key == InputKey::Up && input.cursor_y > 0) {
        --input.cursor_y;
        const char* row = kKeyboardRows[input.cursor_y];
        if(input.cursor_x >= std::strlen(row)) input.cursor_x = static_cast<std::uint32_t>(std::strlen(row)) - 1;
        return true;
    }
    if(key == InputKey::Down && input.cursor_y + 1 < kKeyboardRows.size()) {
        ++input.cursor_y;
        const char* row = kKeyboardRows[input.cursor_y];
        if(input.cursor_x >= std::strlen(row)) input.cursor_x = static_cast<std::uint32_t>(std::strlen(row)) - 1;
        return true;
    }
    if(key == InputKey::Ok) {
        const char c = keyboard_key_at(input.cursor_x, input.cursor_y, input.uppercase);
        if(c == '<') {
            if(!input.text.empty()) input.text.pop_back();
        } else if(c == '>') {
            input.uppercase = !input.uppercase;
        } else if(c == '_') {
            input.text.push_back(' ');
        } else if(c != '\0') {
            input.text.push_back(c);
        }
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
    auto clear_default = arg(invocation, 5);
    if(clear_default && clear_default.value() == 0 && buffer.value() != 0) {
        auto existing = read_guest_cstring(invocation.memory(), GuestPtr{buffer.value()});
        if(existing) input->text = existing.value();
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::text_input_set_minimum_length(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::refresh_file_browser_entries(FileBrowserObject& browser) {
    browser.entries.clear();
    if(directory_lister_) {
        browser.entries = directory_lister_(browser.current_path);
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
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.orientation = 0;

    draw_text(canvas, 2, 0, browser.current_path);
    const std::int32_t line_height = 10;
    const std::int32_t visible = 5;
    std::size_t first = 0;
    if(browser.selected >= static_cast<std::uint32_t>(visible)) {
        first = browser.selected - visible + 1;
    }
    std::int32_t y = 12;
    for(std::size_t row = first; row < browser.entries.size() && row < first + visible; ++row) {
        const auto& entry = browser.entries[row];
        if(row == browser.selected) {
            fill_rect(canvas, 0, y, 128, line_height, true);
            canvas.color = 0;
        }
        std::string label = entry.is_directory ? "[" + entry.name + "]" : entry.name;
        if(!entry.is_directory && browser.hide_ext) {
            const auto dot = label.rfind('.');
            if(dot != std::string::npos) label = label.substr(0, dot);
        }
        if(label.size() > 20) label = label.substr(0, 20);
        draw_text(canvas, 4, y + 1, label);
        canvas.color = 1;
        y += line_height;
    }
    if(browser.entries.empty()) {
        draw_text(canvas, 4, 24, "(empty)");
    }
}

bool GuiService::handle_file_browser_key(FileBrowserObject& browser, InputKey key, InputType type, GuestMemory& memory) {
    if(type != InputType::Short && type != InputType::Press) return false;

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
        }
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

    if(!popup.header.empty()) {
        std::int32_t x = static_cast<std::int32_t>(popup.header_x) -
            static_cast<std::int32_t>(popup.header.size()) * 6 / 2;
        if(x < 0) x = 0;
        draw_text(canvas, x, static_cast<std::int32_t>(popup.header_y), popup.header);
    }
    if(!popup.text.empty()) {
        std::int32_t x = static_cast<std::int32_t>(popup.text_x) -
            static_cast<std::int32_t>(popup.text.size()) * 6 / 2;
        if(x < 0) x = 0;
        draw_text(canvas, x, static_cast<std::int32_t>(popup.text_y), popup.text);
    }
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
        if(icon) popup->icon_ptr = icon.value();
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

void GuiService::draw_dialog_ex_host(DialogExObject& dialog) {
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.orientation = 0;

    if(!dialog.header.empty()) {
        std::int32_t x = 64 - static_cast<std::int32_t>(dialog.header.size()) * 6 / 2;
        if(x < 0) x = 2;
        draw_text(canvas, x, 4, dialog.header);
    }
    if(!dialog.text.empty()) {
        std::string remaining = dialog.text;
        std::int32_t y = 18;
        while(!remaining.empty() && y < 48) {
            std::string line = remaining.substr(0, 21);
            remaining = remaining.size() > 21 ? remaining.substr(21) : "";
            std::int32_t x = 64 - static_cast<std::int32_t>(line.size()) * 6 / 2;
            if(x < 0) x = 2;
            draw_text(canvas, x, y, line);
            y += 10;
        }
    }

    struct ButtonRow {
        const std::string* label;
        std::int32_t x;
    };
    const std::int32_t y = 54;
    if(!dialog.left_button.empty()) {
        const std::int32_t width = static_cast<std::int32_t>(dialog.left_button.size()) * 6 + 6;
        fill_rect(canvas, 2, y, width, 10, true);
        canvas.color = 0;
        draw_text(canvas, 5, y + 2, dialog.left_button);
        canvas.color = 1;
    }
    if(!dialog.center_button.empty()) {
        const std::int32_t width = static_cast<std::int32_t>(dialog.center_button.size()) * 6 + 6;
        const std::int32_t x = (128 - width) / 2;
        fill_rect(canvas, x, y, width, 10, true);
        canvas.color = 0;
        draw_text(canvas, x + 3, y + 2, dialog.center_button);
        canvas.color = 1;
    }
    if(!dialog.right_button.empty()) {
        const std::int32_t width = static_cast<std::int32_t>(dialog.right_button.size()) * 6 + 6;
        const std::int32_t x = 128 - width - 2;
        fill_rect(canvas, x, y, width, 10, true);
        canvas.color = 0;
        draw_text(canvas, x + 3, y + 2, dialog.right_button);
        canvas.color = 1;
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
    dialog->header.clear();
    if(ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(text) dialog->header = std::move(text.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::dialog_ex_set_text(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto ptr = arg(invocation, 1);
    if(!handle || !ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "text args"));
    auto dialog = handles_->get<DialogExObject>(handle.value());
    if(!dialog) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid dialog"));
    dialog->text.clear();
    if(ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(text) dialog->text = std::move(text.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::dialog_ex_set_icon(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dialog = handles_->get<DialogExObject>(handle.value());
    if(dialog) {
        auto icon = arg(invocation, 3);
        if(icon) dialog->icon_ptr = icon.value();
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

void GuiService::draw_byte_input_host(ByteInputObject& input) {
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.font = 0;
    canvas.orientation = 0;

    if(!input.header.empty()) {
        draw_text(canvas, 3, 9, input.header);
    }
    // Firmware: centered rows of up to 8 bytes, "XX" 2px apart per group of
    // 2 bytes; selected byte boxed, edited nibble inverted.
    constexpr std::uint32_t bytes_per_row = 4;
    const std::uint32_t rows = (input.bytes_count + bytes_per_row - 1) / bytes_per_row;
    std::uint32_t index = 0;
    for(std::uint32_t row = 0; row < rows; ++row) {
        const std::uint32_t in_row = std::min<std::uint32_t>(bytes_per_row, input.bytes_count - index);
        const std::int32_t row_width = static_cast<std::int32_t>(in_row) * 22;
        const std::int32_t row_x = (128 - row_width) / 2;
        const std::int32_t row_y = 14 + static_cast<std::int32_t>(row) * 20;
        for(std::uint32_t col = 0; col < in_row; ++col, ++index) {
            const std::int32_t bx = row_x + static_cast<std::int32_t>(col) * 22;
            char hex[3];
            std::snprintf(hex, sizeof(hex), "%02X", input.bytes[index]);
            const bool selected = index == input.selected_byte;
            if(selected) {
                fill_rect_rounded(canvas, bx - 2, row_y - 9, 18, 12, 2);
                canvas.color = 0;
            }
            draw_text(canvas, bx, row_y, hex);
            canvas.color = 1;
            if(selected) {
                // Mark the nibble under edit with a 1px underline.
                const std::int32_t nib_x = bx + (input.high_nibble ? 0 : 7);
                for(std::int32_t xx = 0; xx < 6; ++xx) {
                    set_canvas_pixel(canvas, nib_x + xx, row_y + 2);
                }
            }
        }
    }
}

bool GuiService::handle_byte_input_key(ByteInputObject& input, InputKey key, InputType type, GuestMemory& memory) {
    if(type != InputType::Short && type != InputType::Repeat) return false;
    auto nibble_shift = [&]() { return input.high_nibble ? 4 : 0; };
    auto changed = [&]() {
        if(input.buffer_ptr != 0) {
            std::vector<std::byte> raw(input.bytes.size());
            for(std::size_t i = 0; i < input.bytes.size(); ++i) raw[i] = static_cast<std::byte>(input.bytes[i]);
            (void)memory.write(GuestPtr{input.buffer_ptr}, raw);
        }
        if(input.changed_callback != 0) {
            GuestWorkItem work;
            work.function = GuestPtr{input.changed_callback};
            work.args = {input.context, 0, 0, 0};
            work.arg_count = 1;
            work.debug_name = "byte-input-changed";
            work_queue_->push(std::move(work));
        }
    };
    if(key == InputKey::Up || key == InputKey::Down) {
        if(input.bytes.empty()) return false;
        auto& byte = input.bytes[input.selected_byte];
        const int step = key == InputKey::Up ? 1 : -1;
        const auto shift = nibble_shift();
        int nib = (byte >> shift) & 0xf;
        nib = (nib + step + 16) & 0xf;
        byte = static_cast<std::uint8_t>((byte & ~(0xf << shift)) | (nib << shift));
        changed();
        // Firmware moves the cursor right after an edit.
        if(!input.high_nibble) {
            if(input.selected_byte + 1 < input.bytes.size()) {
                ++input.selected_byte;
                input.high_nibble = true;
            }
        } else {
            input.high_nibble = false;
        }
        return true;
    }
    if(key == InputKey::Left) {
        if(!input.high_nibble) {
            input.high_nibble = true;
        } else if(input.selected_byte > 0) {
            --input.selected_byte;
        } else if(!input.bytes.empty()) {
            input.selected_byte = static_cast<std::uint32_t>(input.bytes.size()) - 1;
            input.high_nibble = false;
        }
        return true;
    }
    if(key == InputKey::Right) {
        if(input.high_nibble) {
            input.high_nibble = false;
        } else if(input.selected_byte + 1 < input.bytes.size()) {
            ++input.selected_byte;
            input.high_nibble = true;
        } else {
            input.selected_byte = 0;
        }
        return true;
    }
    if(key == InputKey::Ok) {
        changed();
        if(input.result_callback != 0) {
            GuestWorkItem work;
            work.function = GuestPtr{input.result_callback};
            work.args = {input.context, 0, 0, 0};
            work.arg_count = 1;
            work.debug_name = "byte-input-result";
            work_queue_->push(std::move(work));
        }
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
    input->digits = std::to_string(static_cast<std::int32_t>(current.value()));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

namespace {
constexpr char number_keys[] = "0123456789-.";
constexpr std::uint32_t number_key_count = sizeof(number_keys) - 1;
} // namespace

void GuiService::draw_number_input_host(NumberInputObject& input) {
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.orientation = 0;
    canvas.font = 0;
    if(!input.header.empty()) {
        draw_text(canvas, 3, 9, input.header);
    }
    // Current value centered.
    canvas.font = 0;
    const std::string shown = input.digits.empty() ? std::string("0") : input.digits;
    draw_aligned_line(canvas, 64, 30, 4 /*AlignCenter*/, 3 /*AlignBottom*/, shown);
    // Keyboard: one row of digit keys, save = last key after '.'.
    const std::int32_t key_y = 52;
    const std::int32_t cell = 10;
    const std::int32_t total = static_cast<std::int32_t>(number_key_count + 2) * cell;
    const std::int32_t start_x = (128 - total) / 2;
    for(std::uint32_t i = 0; i < number_key_count; ++i) {
        const std::int32_t kx = start_x + static_cast<std::int32_t>(i) * cell;
        const bool selected = input.selected_key == i;
        if(selected) {
            fill_rect_rounded(canvas, kx - 1, key_y - 8, cell - 1, 11, 2);
            canvas.color = 0;
        }
        char glyph[2] = {number_keys[i], 0};
        draw_text(canvas, kx + 1, key_y, glyph);
        canvas.color = 1;
    }
    // Save key: "OK" cell.
    {
        const std::int32_t kx = start_x + static_cast<std::int32_t>(number_key_count) * cell;
        const bool selected = input.selected_key == number_key_count;
        if(selected) {
            fill_rect_rounded(canvas, kx - 1, key_y - 8, cell + 3, 11, 2);
            canvas.color = 0;
        }
        draw_text(canvas, kx + 1, key_y, ">");
        canvas.color = 1;
    }
    {
        const std::int32_t kx = start_x + static_cast<std::int32_t>(number_key_count + 1) * cell;
        const bool selected = input.selected_key == number_key_count + 1;
        if(selected) {
            fill_rect_rounded(canvas, kx - 1, key_y - 8, cell - 1, 11, 2);
            canvas.color = 0;
        }
        draw_text(canvas, kx + 1, key_y, "<");
        canvas.color = 1;
    }
}

bool GuiService::handle_number_input_key(NumberInputObject& input, InputKey key, InputType type) {
    if(type != InputType::Short && type != InputType::Repeat) return false;
    const std::uint32_t total_keys = number_key_count + 2; // digits + save + del
    if(key == InputKey::Left) {
        input.selected_key = input.selected_key == 0 ? total_keys - 1 : input.selected_key - 1;
        return true;
    }
    if(key == InputKey::Right) {
        input.selected_key = (input.selected_key + 1) % total_keys;
        return true;
    }
    if(key == InputKey::Ok) {
        if(input.selected_key < number_key_count) {
            const char c = number_keys[input.selected_key];
            // Reject a second '-' or '.' and '-' not at position 0.
            if(c == '-' && !input.digits.empty()) return true;
            if(c == '.' && input.digits.find('.') != std::string::npos) return true;
            input.digits += c;
        } else if(input.selected_key == number_key_count) {
            // save
            std::int32_t value = input.digits.empty() ? 0 : static_cast<std::int32_t>(std::strtol(input.digits.c_str(), nullptr, 10));
            if(value < input.min_value) value = input.min_value;
            if(value > input.max_value) value = input.max_value;
            if(input.result_callback != 0) {
                GuestWorkItem work;
                work.function = GuestPtr{input.result_callback};
                work.args = {input.context, static_cast<std::uint32_t>(value), 0, 0};
                work.arg_count = 2;
                work.debug_name = "number-input-result";
                work_queue_->push(std::move(work));
            }
        } else {
            if(!input.digits.empty()) input.digits.pop_back();
        }
        return true;
    }
    if(key == InputKey::Up || key == InputKey::Down) {
        // Increment/decrement whole value as firmware does on the number row.
        std::int32_t value = input.digits.empty() ? 0 : static_cast<std::int32_t>(std::strtol(input.digits.c_str(), nullptr, 10));
        value += key == InputKey::Up ? 1 : -1;
        if(value < input.min_value) value = input.min_value;
        if(value > input.max_value) value = input.max_value;
        input.digits = std::to_string(value);
        return true;
    }
    return false;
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
    message->header = "Storage error";
    message->text = error_text;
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
