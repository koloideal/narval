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

} // namespace narval
