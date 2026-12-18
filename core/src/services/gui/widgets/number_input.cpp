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

} // namespace narval
