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
