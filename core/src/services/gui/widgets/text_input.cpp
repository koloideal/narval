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

Result<void> GuiService::text_input_show_illegal_symbols(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto show = arg(invocation, 1);
    if(!handle || !show) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "illegal symbols args"));
    auto input = handles_->get<TextInputObject>(handle.value());
    if(!input) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid text input"));
    input->show_illegal_symbols = show.value() != 0;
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

} // namespace narval
