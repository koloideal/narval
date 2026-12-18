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

} // namespace narval
