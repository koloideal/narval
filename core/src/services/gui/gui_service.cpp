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
#include <cstdlib>
#include <narval/memory/guest_string.h>
#include <narval/services/gui/u8g2_font.h>
#include <utility>


/** Root orchestration: construction, handler registration, input pump, wait satisfaction, framebuffer plumbing. The per-firmware-module implementations live in the gui/ module files — same class, split along the firmware's own module seams (canvas.c, view_port.c, view_dispatcher_i.c, scene_manager.c, the widgets/ set, elements.c); each file maps to an upstream reference. */
#include "gui_internal.h"

namespace narval {
MonoFramebuffer::MonoFramebuffer() = default;

void MonoFramebuffer::clear() {
    bytes_.fill(std::byte{0});
}

void MonoFramebuffer::or_from(const MonoFramebuffer& other) {
    for(std::size_t i = 0; i < byte_size; ++i) bytes_[i] |= other.bytes_[i];
}

void MonoFramebuffer::set_pixel(std::int32_t x, std::int32_t y, std::uint32_t color) {
    if(x < 0 || y < 0 || x >= static_cast<std::int32_t>(width) || y >= static_cast<std::int32_t>(height)) return;
    const std::size_t index = static_cast<std::size_t>(x) + static_cast<std::size_t>(y / 8) * width;
    const auto mask = static_cast<std::byte>(1u << (static_cast<std::uint32_t>(y) % 8u));
    if(color == 0) {
        bytes_[index] &= ~mask;
    } else if(color == 2) {
        bytes_[index] ^= mask;
    } else {
        bytes_[index] |= mask;
    }
}

bool MonoFramebuffer::pixel(std::uint32_t x, std::uint32_t y) const {
    const std::size_t index = static_cast<std::size_t>(x) + static_cast<std::size_t>(y / 8) * width;
    return (static_cast<std::uint8_t>(bytes_[index]) & (1u << (y % 8u))) != 0;
}

const std::array<std::byte, MonoFramebuffer::byte_size>& MonoFramebuffer::bytes() const {
    return bytes_;
}

GuiService::GuiService(HandleTable& handles, GuestWorkQueue& work_queue, GuestHeap& heap)
    : handles_(&handles), work_queue_(&work_queue), heap_(&heap) {
    auto canvas = std::make_shared<CanvasObject>();
    canvas->framebuffer = &framebuffer_;
    canvas_handle_ = handles.insert(canvas);
}

void GuiService::set_vfs(const VirtualFilesystem* vfs) {
    vfs_ = vfs;
}

Result<void> GuiService::register_handlers(ApiDispatcher& dispatcher) {
    const std::pair<const char*, Result<void> (GuiService::*)(ApiInvocation&)> handlers[] = {
        {"view_port_alloc", &GuiService::view_port_alloc},
        {"view_port_free", &GuiService::view_port_free},
        {"view_port_set_orientation", &GuiService::view_port_set_orientation},
        {"view_port_draw_callback_set", &GuiService::view_port_draw_callback_set},
        {"view_port_input_callback_set", &GuiService::view_port_input_callback_set},
        {"view_port_enabled_set", &GuiService::view_port_enabled_set},
        {"view_port_is_enabled", &GuiService::view_port_is_enabled},
        {"view_port_update", &GuiService::view_port_update},
        {"gui_add_view_port", &GuiService::gui_add_view_port},
        {"gui_remove_view_port", &GuiService::gui_remove_view_port},
        {"canvas_set_color", &GuiService::canvas_set_color},
        {"canvas_set_font", &GuiService::canvas_set_font},
        {"canvas_draw_dot", &GuiService::canvas_draw_dot},
        {"canvas_draw_box", &GuiService::canvas_draw_box},
        {"canvas_draw_frame", &GuiService::canvas_draw_frame},
        {"canvas_draw_rframe", &GuiService::canvas_draw_rframe},
        {"canvas_draw_line", &GuiService::canvas_draw_line},
        {"canvas_draw_str", &GuiService::canvas_draw_str},
        {"canvas_draw_str_aligned", &GuiService::canvas_draw_str_aligned},
        {"view_alloc", &GuiService::view_alloc},
        {"view_free", &GuiService::view_free},
        {"view_set_draw_callback", &GuiService::view_set_draw_callback},
        {"view_set_input_callback", &GuiService::view_set_input_callback},
        {"view_set_context", &GuiService::view_set_context},
        {"view_holder_alloc", &GuiService::view_holder_alloc},
        {"view_holder_free", &GuiService::view_holder_free},
        {"view_holder_set_view", &GuiService::view_holder_set_view},
        {"view_holder_set_back_callback", &GuiService::view_holder_set_back_callback},
        {"view_holder_attach_to_gui", &GuiService::view_holder_attach_to_gui},
        {"view_holder_send_to_front", &GuiService::accept_noop_void},
        {"view_holder_send_to_back", &GuiService::accept_noop_void},
        {"dialog_message_set_icon", &GuiService::dialog_message_set_icon},
        {"submenu_get_selected_item", &GuiService::submenu_get_selected_item},
        {"submenu_add_item_ex", &GuiService::submenu_add_item_ex},
        {"submenu_add_lockable_item", &GuiService::submenu_add_lockable_item},
        {"submenu_change_item_label", &GuiService::submenu_change_item_label},
        {"submenu_remove_item", &GuiService::submenu_remove_item},
        {"canvas_reset", &GuiService::canvas_reset},
        {"icon_get_width", &GuiService::icon_get_width},
        {"icon_get_height", &GuiService::icon_get_width},
        {"icon_get_frame_count", &GuiService::icon_get_frame_count},
        {"icon_get_frame_data", &GuiService::icon_get_frame_data},
        {"icon_get_data", &GuiService::icon_get_frame_data},
        {"elements_string_fit_width", &GuiService::elements_string_fit_width},
        {"elements_text_box", &GuiService::elements_text_box},
        {"button_menu_alloc", &GuiService::button_menu_alloc},
        {"button_menu_free", &GuiService::button_menu_free},
        {"button_menu_get_view", &GuiService::button_menu_get_view},
        {"button_menu_add_item", &GuiService::button_menu_add_item},
        {"button_menu_set_header", &GuiService::button_menu_set_header},
        {"button_menu_set_selected_item", &GuiService::button_menu_set_selected_item},
        {"button_menu_reset", &GuiService::button_menu_reset},
        {"empty_screen_alloc", &GuiService::empty_screen_alloc},
        {"empty_screen_free", &GuiService::empty_screen_free},
        {"empty_screen_get_view", &GuiService::empty_screen_get_view},
        {"view_dispatcher_get_event_loop", &GuiService::view_dispatcher_get_event_loop},
        {"view_dispatcher_show_loading", &GuiService::accept_noop_void},
        {"view_tie_icon_animation", &GuiService::accept_noop_void},
        {"scene_manager_get_current_scene", &GuiService::scene_manager_get_current_scene},
        {"view_allocate_model", &GuiService::view_allocate_model},
        {"view_get_model", &GuiService::view_get_model},
        {"view_commit_model", &GuiService::view_commit_model},
        {"view_set_orientation", &GuiService::view_set_orientation},
        {"view_dispatcher_alloc", &GuiService::view_dispatcher_alloc},
        {"view_dispatcher_free", &GuiService::view_dispatcher_free},
        {"view_dispatcher_attach_to_gui", &GuiService::view_dispatcher_attach_to_gui},
        {"view_dispatcher_add_view", &GuiService::view_dispatcher_add_view},
        {"view_dispatcher_remove_view", &GuiService::view_dispatcher_remove_view},
        {"view_dispatcher_switch_to_view", &GuiService::view_dispatcher_switch_to_view},
        {"view_dispatcher_run", &GuiService::view_dispatcher_run},
        {"view_dispatcher_enable_queue", &GuiService::view_dispatcher_enable_queue},
        {"view_dispatcher_stop", &GuiService::view_dispatcher_stop},
        {"view_dispatcher_set_event_callback_context", &GuiService::view_dispatcher_set_event_callback_context},
        {"view_dispatcher_set_navigation_event_callback", &GuiService::view_dispatcher_set_navigation_event_callback},
        {"view_dispatcher_set_custom_event_callback", &GuiService::view_dispatcher_set_custom_event_callback},
        {"view_dispatcher_set_input_event_callback", &GuiService::view_dispatcher_set_input_event_callback},
        {"view_dispatcher_send_custom_event", &GuiService::view_dispatcher_send_custom_event},
        {"view_set_previous_callback", &GuiService::view_set_previous_callback},
        {"view_set_custom_callback", &GuiService::view_set_custom_callback},
        {"view_set_update_callback", &GuiService::view_set_update_callback},
        {"submenu_alloc", &GuiService::submenu_alloc},
        {"submenu_free", &GuiService::submenu_free},
        {"submenu_add_item", &GuiService::submenu_add_item},
        {"submenu_get_view", &GuiService::submenu_get_view},
        {"submenu_reset", &GuiService::submenu_reset},
        {"submenu_set_header", &GuiService::submenu_set_header},
        {"submenu_set_selected_item", &GuiService::submenu_set_selected_item},
        {"scene_manager_alloc", &GuiService::scene_manager_alloc},
        {"scene_manager_free", &GuiService::scene_manager_free},
        {"scene_manager_next_scene", &GuiService::scene_manager_next_scene},
        {"scene_manager_previous_scene", &GuiService::scene_manager_previous_scene},
        {"scene_manager_handle_custom_event", &GuiService::scene_manager_handle_custom_event},
        {"scene_manager_handle_back_event", &GuiService::scene_manager_handle_back_event},
        {"scene_manager_handle_tick_event", &GuiService::scene_manager_handle_tick_event},
        {"scene_manager_set_scene_state", &GuiService::scene_manager_set_scene_state},
        {"scene_manager_get_scene_state", &GuiService::scene_manager_get_scene_state},
        {"scene_manager_has_previous_scene", &GuiService::scene_manager_has_previous_scene},
        {"scene_manager_search_and_switch_to_previous_scene", &GuiService::scene_manager_search_and_switch_to_previous_scene},
        {"scene_manager_search_and_switch_to_another_scene", &GuiService::scene_manager_search_and_switch_to_previous_scene},
        {"scene_manager_stop", &GuiService::scene_manager_stop},
        {"widget_alloc", &GuiService::widget_alloc},
        {"widget_free", &GuiService::widget_free},
        {"widget_reset", &GuiService::widget_reset},
        {"widget_get_view", &GuiService::widget_get_view},
        {"widget_add_rect_element", &GuiService::widget_add_rect_element},
        {"widget_add_string_element", &GuiService::widget_add_string_element},
        {"widget_add_string_multiline_element", &GuiService::widget_add_string_multiline_element},
        {"widget_add_text_box_element", &GuiService::widget_add_text_box_element},
        {"widget_add_button_element", &GuiService::widget_add_button_element},
        {"widget_add_text_scroll_element", &GuiService::widget_add_text_scroll_element},
        {"widget_add_icon_element", &GuiService::widget_add_icon_element},
        {"widget_add_line_element", &GuiService::widget_add_line_element},
        {"widget_add_circle_element", &GuiService::widget_add_circle_element},
        {"variable_item_list_alloc", &GuiService::variable_item_list_alloc},
        {"variable_item_list_free", &GuiService::variable_item_list_free},
        {"variable_item_list_reset", &GuiService::variable_item_list_reset},
        {"variable_item_list_get_view", &GuiService::variable_item_list_get_view},
        {"variable_item_list_add", &GuiService::variable_item_list_add},
        {"variable_item_list_get_selected_item_index", &GuiService::variable_item_list_get_selected_item_index},
        {"variable_item_list_get", &GuiService::variable_item_list_get},
        {"canvas_set_bitmap_mode", &GuiService::canvas_set_bitmap_mode},
        {"variable_item_list_set_enter_callback", &GuiService::variable_item_list_set_enter_callback},
        {"variable_item_set_current_value_index", &GuiService::variable_item_set_current_value_index},
        {"variable_item_get_current_value_index", &GuiService::variable_item_get_current_value_index},
        {"variable_item_set_current_value_text", &GuiService::variable_item_set_current_value_text},
        {"variable_item_get_context", &GuiService::variable_item_get_context},
        {"variable_item_set_values_count", &GuiService::variable_item_set_values_count},
        {"text_input_alloc", &GuiService::text_input_alloc},
        {"text_input_free", &GuiService::text_input_free},
        {"text_input_reset", &GuiService::text_input_reset},
        {"text_input_get_view", &GuiService::text_input_get_view},
        {"text_input_set_header_text", &GuiService::text_input_set_header_text},
        {"text_input_set_result_callback", &GuiService::text_input_set_result_callback},
        {"text_input_set_minimum_length", &GuiService::text_input_set_minimum_length},
        {"text_input_show_illegal_symbols", &GuiService::text_input_show_illegal_symbols},
        {"text_input_set_validator", &GuiService::text_input_set_validator},
        {"text_input_get_validator_callback", &GuiService::text_input_get_validator_callback},
        {"text_input_get_validator_callback_context", &GuiService::text_input_get_validator_callback_context},
        {"validator_is_file_alloc_init", &GuiService::validator_is_file_alloc_init},
        {"validator_is_file_free", &GuiService::validator_is_file_free},
        {"validator_is_file_callback", &GuiService::validator_is_file_callback},
        {"dialog_file_browser_show", &GuiService::dialog_file_browser_show},
        {"dialog_file_browser_set_basic_options", &GuiService::dialog_file_browser_set_basic_options},
        {"popup_alloc", &GuiService::popup_alloc},
        {"popup_free", &GuiService::popup_free},
        {"popup_reset", &GuiService::popup_reset},
        {"popup_get_view", &GuiService::popup_get_view},
        {"popup_set_callback", &GuiService::popup_set_callback},
        {"popup_set_context", &GuiService::popup_set_context},
        {"popup_set_header", &GuiService::popup_set_header},
        {"popup_set_text", &GuiService::popup_set_text},
        {"popup_set_icon", &GuiService::popup_set_icon},
        {"popup_set_timeout", &GuiService::popup_set_timeout},
        {"popup_enable_timeout", &GuiService::popup_enable_timeout},
        {"popup_disable_timeout", &GuiService::popup_disable_timeout},
        {"elements_button_center", &GuiService::elements_button_center},
        {"elements_button_left", &GuiService::elements_button_left},
        {"elements_button_right", &GuiService::elements_button_right},
        {"view_set_enter_callback", &GuiService::view_set_enter_callback},
        {"view_set_exit_callback", &GuiService::view_set_exit_callback},
        {"variable_item_list_set_selected_item", &GuiService::variable_item_list_set_selected_item},
        {"text_box_alloc", &GuiService::text_box_alloc},
        {"text_box_free", &GuiService::text_box_free},
        {"text_box_reset", &GuiService::text_box_reset},
        {"text_box_get_view", &GuiService::text_box_get_view},
        {"text_box_set_text", &GuiService::text_box_set_text},
        {"text_box_set_font", &GuiService::text_box_set_font},
        {"dialog_ex_alloc", &GuiService::dialog_ex_alloc},
        {"dialog_ex_free", &GuiService::dialog_ex_free},
        {"dialog_ex_reset", &GuiService::dialog_ex_reset},
        {"dialog_ex_get_view", &GuiService::dialog_ex_get_view},
        {"dialog_ex_set_header", &GuiService::dialog_ex_set_header},
        {"dialog_ex_set_text", &GuiService::dialog_ex_set_text},
        {"dialog_ex_set_icon", &GuiService::dialog_ex_set_icon},
        {"dialog_ex_set_left_button_text", &GuiService::dialog_ex_set_left_button_text},
        {"dialog_ex_set_center_button_text", &GuiService::dialog_ex_set_center_button_text},
        {"dialog_ex_set_right_button_text", &GuiService::dialog_ex_set_right_button_text},
        {"dialog_ex_set_result_callback", &GuiService::dialog_ex_set_result_callback},
        {"dialog_ex_set_context", &GuiService::dialog_ex_set_context},
        {"dialog_message_alloc", &GuiService::dialog_message_alloc},
        {"dialog_message_free", &GuiService::dialog_message_free},
        {"dialog_message_set_header", &GuiService::dialog_message_set_header},
        {"dialog_message_set_text", &GuiService::dialog_message_set_text},
        {"dialog_message_set_buttons", &GuiService::dialog_message_set_buttons},
        {"dialog_message_show", &GuiService::dialog_message_show},
        {"dialog_message_show_storage_error", &GuiService::dialog_message_show_storage_error},
        {"loading_alloc", &GuiService::loading_alloc},
        {"loading_free", &GuiService::loading_free},
        {"loading_get_view", &GuiService::loading_get_view},
        {"text_box_set_focus", &GuiService::text_box_set_focus},
        {"canvas_invert_color", &GuiService::canvas_invert_color},
        {"canvas_draw_glyph", &GuiService::canvas_draw_glyph},
        {"elements_multiline_text_aligned", &GuiService::elements_multiline_text_aligned},
        {"elements_multiline_text", &GuiService::elements_multiline_text},
        {"elements_slightly_rounded_frame", &GuiService::elements_slightly_rounded_frame},
        {"elements_bold_rounded_frame", &GuiService::elements_bold_rounded_frame},
        {"elements_slightly_rounded_box", &GuiService::elements_slightly_rounded_box},
        {"elements_scrollbar_pos", &GuiService::elements_scrollbar_pos},
        {"elements_scrollbar", &GuiService::elements_scrollbar},
        {"elements_frame", &GuiService::elements_frame},
        {"elements_progress_bar", &GuiService::elements_progress_bar},
        {"elements_progress_bar_with_text", &GuiService::elements_progress_bar_with_text},
        {"elements_bubble", &GuiService::elements_bubble},
        {"elements_bubble_str", &GuiService::elements_bubble_str},
        {"elements_scrollable_text_line", &GuiService::elements_scrollable_text_line},
        {"elements_scrollable_text_line_centered", &GuiService::elements_scrollable_text_line},
        {"canvas_get_buffer", &GuiService::canvas_get_buffer},
        {"canvas_get_buffer_size", &GuiService::canvas_get_buffer_size},
        {"canvas_draw_icon_animation", &GuiService::canvas_draw_icon_animation},
        {"byte_input_alloc", &GuiService::byte_input_alloc},
        {"byte_input_free", &GuiService::byte_input_free},
        {"byte_input_get_view", &GuiService::byte_input_get_view},
        {"byte_input_set_header_text", &GuiService::byte_input_set_header_text},
        {"byte_input_set_result_callback", &GuiService::byte_input_set_result_callback},
        {"number_input_alloc", &GuiService::number_input_alloc},
        {"number_input_free", &GuiService::number_input_free},
        {"number_input_get_view", &GuiService::number_input_get_view},
        {"number_input_set_header_text", &GuiService::number_input_set_header_text},
        {"number_input_set_result_callback", &GuiService::number_input_set_result_callback},
        {"menu_alloc", &GuiService::menu_alloc},
        {"menu_free", &GuiService::menu_free},
        {"menu_get_view", &GuiService::menu_get_view},
        {"menu_add_item", &GuiService::menu_add_item},
        {"menu_reset", &GuiService::menu_reset},
        {"menu_set_selected_item", &GuiService::menu_set_selected_item},
        {"file_browser_alloc", &GuiService::file_browser_alloc},
        {"file_browser_free", &GuiService::file_browser_free},
        {"file_browser_get_view", &GuiService::file_browser_get_view},
        {"file_browser_configure", &GuiService::file_browser_configure},
        {"file_browser_start", &GuiService::file_browser_start},
        {"file_browser_stop", &GuiService::file_browser_stop},
        {"file_browser_set_callback", &GuiService::file_browser_set_callback},
        {"file_browser_set_item_callback", &GuiService::accept_noop_void},
        {"view_stack_alloc", &GuiService::view_stack_alloc},
        {"view_stack_free", &GuiService::view_stack_free},
        {"view_stack_get_view", &GuiService::view_stack_get_view},
        {"view_stack_add_view", &GuiService::view_stack_add_view},
        {"view_stack_remove_view", &GuiService::view_stack_remove_view},
        {"icon_animation_alloc", &GuiService::icon_animation_alloc},
        {"icon_animation_free", &GuiService::icon_animation_free},
        {"icon_animation_set_update_callback", &GuiService::icon_animation_set_update_callback},
        {"icon_animation_get_width", &GuiService::icon_animation_get_width},
        {"icon_animation_get_height", &GuiService::icon_animation_get_height},
        {"icon_animation_start", &GuiService::icon_animation_start},
        {"icon_animation_stop", &GuiService::icon_animation_stop},
        {"icon_animation_is_last_frame", &GuiService::icon_animation_is_last_frame},
        {"view_dispatcher_set_tick_event_callback", &GuiService::view_dispatcher_set_tick_event_callback},
        {"canvas_draw_icon", &GuiService::canvas_draw_icon},
        {"canvas_draw_icon_ex", &GuiService::canvas_draw_icon_ex},
        {"canvas_draw_triangle", &GuiService::canvas_draw_triangle},
        {"canvas_set_font_direction", &GuiService::canvas_set_font_direction},
        {"canvas_set_custom_u8g2_font", &GuiService::canvas_set_custom_u8g2_font},
        {"canvas_clear", &GuiService::canvas_clear},
        {"canvas_commit", &GuiService::canvas_commit},
        {"gui_direct_draw_acquire", &GuiService::direct_draw_acquire},
        {"gui_direct_draw_release", &GuiService::direct_draw_release},
        {"gui_add_framebuffer_callback", &GuiService::add_framebuffer_callback},
        {"gui_remove_framebuffer_callback", &GuiService::remove_framebuffer_callback},
        {"canvas_width", &GuiService::canvas_width},
        {"canvas_height", &GuiService::canvas_height},
        {"canvas_current_font_height", &GuiService::canvas_current_font_height},
        {"canvas_draw_circle", &GuiService::canvas_draw_circle},
        {"canvas_draw_disc", &GuiService::canvas_draw_disc},
        {"canvas_draw_rbox", &GuiService::canvas_draw_rbox},
        {"canvas_draw_xbm", &GuiService::canvas_draw_xbm},
        // Firmware canvas_draw_bitmap decompresses its input via
        // compress_icon_decode (same flag+heatshrink format as icon frames)
        // before blitting — NOT the same as canvas_draw_xbm.
        {"canvas_draw_bitmap", &GuiService::canvas_draw_bitmap},
        {"canvas_get_font_params", &GuiService::canvas_get_font_params},
        {"canvas_glyph_width", &GuiService::canvas_glyph_width},
        {"canvas_string_width", &GuiService::canvas_string_width},
    };
    for(const auto& [name, method] : handlers) {
        auto registered = dispatcher.register_handler(name, [this, method](ApiInvocation& invocation) {
            return (this->*method)(invocation);
        });
        if(!registered) return registered;
    }
    // Firmware-internal callbacks planted inside materialized ViewDispatcher
    // structs: apps that hook the dispatcher's viewport save the existing
    // draw/input callback from the struct and chain to it. These addresses
    // route back to host dispatch, mirroring view_dispatcher_draw_callback /
    // view_dispatcher_input_callback from view_dispatcher_i.h.
    dispatcher_draw_thunk_ = dispatcher.register_synthetic_thunk(
        "view_dispatcher_draw_callback",
        [this](ApiInvocation& i) { return dispatcher_view_port_draw_thunk(i); }).value;
    dispatcher_input_thunk_ = dispatcher.register_synthetic_thunk(
        "view_dispatcher_input_callback",
        [this](ApiInvocation& i) { return dispatcher_view_port_input_thunk(i); }).value;
    return Result<void>::success();
}

MonoFramebuffer& GuiService::framebuffer() {
    return has_published_frame_ ? published_frame_ : framebuffer_;
}

const MonoFramebuffer& GuiService::framebuffer() const {
    return has_published_frame_ ? published_frame_ : framebuffer_;
}

Result<bool> GuiService::handle_dispatcher_input(std::shared_ptr<ViewDispatcherObject> dispatcher,
                                                 InputKey key, InputType type, GuestMemory& memory) {
        auto view_it = dispatcher->views.find(dispatcher->current_view);
        if(std::getenv("NARVAL_TRACE_INPUT") != nullptr) {
            fprintf(stderr, "[input] dispatcher route current=%u found=%d nviews=%zu\n",
                dispatcher->current_view, view_it != dispatcher->views.end() ? 1 : 0,
                dispatcher->views.size());
        }
        if(view_it != dispatcher->views.end()) {
            auto view = resolve_view(view_it->second);
            if(std::getenv("NARVAL_TRACE_INPUT") != nullptr) {
                fprintf(stderr, "[input] view kind=%d cb=%x\n",
                    view ? view->host_widget_kind : -1, view ? view->input_callback : 0);
            }
            if(view && view->host_widget_kind == 14) {
                auto stack = handles_->get<ViewStackObject>(view->host_widget_handle);
                if(stack) {
                    if(handle_view_stack_key(*stack, view->host_widget_handle, key, type, memory, -1)) {
                        dispatcher->redraw_pending = true;
                        return Result<bool>::success(true);
                    }
                }
            }
            if(view && view->host_widget_kind == 13) {
                auto browser = handles_->get<FileBrowserObject>(view->host_widget_handle);
                if(browser) {
                    handle_file_browser_key(*browser, key, type, memory);
                    dispatcher->redraw_pending = true;
                    if(browser->completed && !browser->callback_sent) {
                        browser->callback_sent = true;
                        if(browser->select_callback != 0) {
                            GuestWorkItem work;
                            work.function = GuestPtr{browser->select_callback};
                            work.args = {browser->select_context, 0, 0, 0};
                            work.arg_count = 1;
                            work.debug_name = "file-browser-select";
                            work_queue_->push(std::move(work));
                        }
                        emit_back_navigation(dispatcher);
                    }
                    return Result<bool>::success(true);
                }
            }
            if(view && view->host_widget_kind == 15) {
                auto menu = handles_->get<ButtonMenuObject>(view->host_widget_handle);
                if(menu) {
                    handle_button_menu_key(*menu, key, type);
                    dispatcher->redraw_pending = true;
                    if(key == InputKey::Back && (type == InputType::Short || type == InputType::Long)) {
                        emit_back_navigation(dispatcher);
                    }
                    return Result<bool>::success(true);
                }
            }
            if(view && view->host_widget_kind == 16) {
                if(key == InputKey::Back) {
                    emit_back_navigation(dispatcher);
                }
                return Result<bool>::success(true);
            }
            if(view && view->host_widget_kind == 12) {
                auto menu = handles_->get<MenuObject>(view->host_widget_handle);
                if(menu) {
                    handle_menu_input_host(*menu, key, type);
                    dispatcher->redraw_pending = true;
                    if(key == InputKey::Back && (type == InputType::Short || type == InputType::Long)) {
                        emit_back_navigation(dispatcher);
                    }
                    return Result<bool>::success(true);
                }
            }
            if(view && view->host_widget_kind == 11) {
                auto input = handles_->get<NumberInputObject>(view->host_widget_handle);
                if(input) {
                    // Same firmware routing as the text input: the widget
                    // reports consumption and unconsumed back bubbles into
                    // dispatcher navigation.
                    const bool consumed = handle_number_input_key(*input, key, type);
                    dispatcher->redraw_pending = true;
                    if(!consumed && key == InputKey::Back && type == InputType::Short) {
                        emit_back_navigation(dispatcher);
                    }
                    return Result<bool>::success(true);
                }
            }
            if(view && view->host_widget_kind == 10) {
                auto input = handles_->get<ByteInputObject>(view->host_widget_handle);
                if(input) {
                    // Firmware routing: long/repeat back is the clear-byte
                    // gesture consumed inside the widget, short back bubbles
                    // into navigation unless the mini editor eats it.
                    const bool consumed = handle_byte_input_key(*input, key, type, memory);
                    dispatcher->redraw_pending = true;
                    if(!consumed && key == InputKey::Back && type == InputType::Short) {
                        emit_back_navigation(dispatcher);
                    }
                    return Result<bool>::success(true);
                }
            }
            if(view && view->host_widget_kind == 8) {
                auto dialog = handles_->get<DialogExObject>(view->host_widget_handle);
                if(dialog) {
                    if(type == InputType::Short || type == InputType::Repeat) {
                        handle_dialog_ex_key(*dialog, key);
                    }
                    dispatcher->redraw_pending = true;
                    return Result<bool>::success(true);
                }
            }
            if(view && view->host_widget_kind == 7) {
                auto box = handles_->get<TextBoxObjectT>(view->host_widget_handle);
                if(box) {
                    // Firmware text_box input: up/down scroll one line on
                    // short/repeat; everything else (including back) is
                    // unconsumed. Back specifically must bubble into the
                    // dispatcher navigation or the user is trapped.
                    if(type == InputType::Short || type == InputType::Repeat) {
                        const std::int32_t total_lines =
                            static_cast<std::int32_t>((box->text.size() + 20) / 21);
                        const std::int32_t max_scroll = total_lines > 6 ? total_lines - 6 : 0;
                        if(key == InputKey::Down && box->scroll_lines < max_scroll) box->scroll_lines++;
                        if(key == InputKey::Up && box->scroll_lines > 0) box->scroll_lines--;
                    }
                    dispatcher->redraw_pending = true;
                    if(key == InputKey::Back && type == InputType::Short) {
                        emit_back_navigation(dispatcher);
                    }
                    return Result<bool>::success(true);
                }
            }
            if(view && view->host_widget_kind == 6) {
                auto popup = handles_->get<PopupObject>(view->host_widget_handle);
                if(popup) {
                    if(type == InputType::Short || type == InputType::Long) {
                        handle_popup_key(*popup);
                    }
                    if(key == InputKey::Back) {
                        if(dispatcher->navigation_callback != 0) {
                            GuestWorkItem nav;
                            nav.function = GuestPtr{dispatcher->navigation_callback};
                            nav.args = {dispatcher->event_context, 0, 0, 0};
                            nav.arg_count = 1;
                            nav.debug_name = "view-navigation";
                            nav.result = std::make_shared<CallbackResult>();
                            navigation_result_meta_[nav.result.get()] = attached_dispatcher_;
                            pending_navigation_results_.push_back(nav.result);
                            work_queue_->push(std::move(nav));
                        }
                    }
                    dispatcher->redraw_pending = true;
                    return Result<bool>::success(true);
                }
            }
            if(view && view->host_widget_kind == 5) {
                auto browser = handles_->get<FileBrowserObject>(view->host_widget_handle);
                if(browser) {
                    handle_file_browser_key(*browser, key, type, memory);
                    dispatcher->redraw_pending = true;
                    return Result<bool>::success(true);
                }
            }
            if(view && view->host_widget_kind == 4) {
                auto input = handles_->get<TextInputObject>(view->host_widget_handle);
                if(input) {
                    // Firmware routing semantics: the widget reports consumption
                    // and only an unconsumed back bubbles into dispatcher
                    // navigation — that is how short-back exits the keyboard
                    // while long/repeat back stay inside as backspace.
                    const bool consumed = handle_text_input_key(*input, key, type, memory);
                    dispatcher->redraw_pending = true;
                    if(!consumed && key == InputKey::Back && type == InputType::Short) {
                        emit_back_navigation(dispatcher);
                    }
                    return Result<bool>::success(true);
                }
            }
        if(view && view->host_widget_kind == 3) {
                auto list = handles_->get<VariableItemListObject>(view->host_widget_handle);
                if(list) {
                    handle_variable_item_list_input_host(*list, key, type);
                    dispatcher->redraw_pending = true;
                    if(key == InputKey::Back && (type == InputType::Short || type == InputType::Long)) {
                        if(dispatcher->navigation_callback != 0) {
                            GuestWorkItem nav;
                            nav.function = GuestPtr{dispatcher->navigation_callback};
                            nav.args = {dispatcher->event_context, 0, 0, 0};
                            nav.arg_count = 1;
                            nav.debug_name = "view-navigation";
                            nav.result = std::make_shared<CallbackResult>();
                            navigation_result_meta_[nav.result.get()] = attached_dispatcher_;
                            pending_navigation_results_.push_back(nav.result);
                            work_queue_->push(std::move(nav));
                        } else {
                            dispatcher->should_exit = true;
                        }
                    }
                    return Result<bool>::success(true);
                }
            }
            if(view && view->host_widget_kind == 2) {
                auto widget = handles_->get<WidgetObject>(view->host_widget_handle);
                if(widget) {
                    handle_widget_input_host(*widget, key, type);
                    dispatcher->redraw_pending = true;
                    if(key == InputKey::Back && (type == InputType::Short || type == InputType::Long)) {
                        if(dispatcher->navigation_callback != 0) {
                            GuestWorkItem nav;
                            nav.function = GuestPtr{dispatcher->navigation_callback};
                            nav.args = {dispatcher->event_context, 0, 0, 0};
                            nav.arg_count = 1;
                            nav.debug_name = "view-navigation";
                            nav.result = std::make_shared<CallbackResult>();
                            navigation_result_meta_[nav.result.get()] = attached_dispatcher_;
                            pending_navigation_results_.push_back(nav.result);
                            work_queue_->push(std::move(nav));
                        } else {
                            dispatcher->should_exit = true;
                        }
                    }
                    return Result<bool>::success(true);
                }
            }
            if(view && view->host_widget_kind == 1) {
                auto submenu = handles_->get<SubmenuObject>(view->host_widget_handle);
                if(submenu) {
                    handle_submenu_input_host(*submenu, key, type);
                    dispatcher->redraw_pending = true;
                    if(key == InputKey::Back && (type == InputType::Short || type == InputType::Long)) {
                        if(dispatcher->navigation_callback != 0) {
                            GuestWorkItem nav;
                            nav.function = GuestPtr{dispatcher->navigation_callback};
                            nav.args = {dispatcher->event_context, 0, 0, 0};
                            nav.arg_count = 1;
                            nav.debug_name = "view-navigation";
                            nav.result = std::make_shared<CallbackResult>();
                            navigation_result_meta_[nav.result.get()] = attached_dispatcher_;
                            pending_navigation_results_.push_back(nav.result);
                            work_queue_->push(std::move(nav));
                        } else {
                            dispatcher->should_exit = true;
                        }
                    }
                    return Result<bool>::success(true);
                }
            }
            if(view && view->input_callback != 0) {
                std::vector<std::byte> payload(8, std::byte{0});
                const std::uint32_t sequence = input_sequence_++;
                for(std::size_t i = 0; i < 4; ++i) {
                    payload[i] = static_cast<std::byte>((sequence >> (i * 8u)) & 0xffu);
                }
                payload[4] = static_cast<std::byte>(static_cast<std::uint32_t>(key) & 0xffu);
                payload[5] = static_cast<std::byte>(static_cast<std::uint32_t>(type) & 0xffu);

                GuestWorkItem item;
                item.function = GuestPtr{view->input_callback};
                item.args = {GuestWorkItem::payload_arg_marker, view->context, 0, 0};
                item.arg_count = 2;
                item.stack_payload = std::move(payload);
                item.debug_name = "view-input";
                item.result = std::make_shared<CallbackResult>();
                // Remember which key/type this result belongs to: encode in args spare slot
                item.args[2] = static_cast<std::uint32_t>(key);
                item.args[3] = static_cast<std::uint32_t>(type);
                input_result_meta_[item.result.get()] = {key, type, attached_dispatcher_};
                pending_input_results_.push_back(item.result);
                work_queue_->push(std::move(item));
                return Result<bool>::success(true);
            }
        }
    return Result<bool>::success(false);
}

Result<bool> GuiService::inject_input(InputKey key, InputType type, GuestMemory& memory) {
    if(std::getenv("NARVAL_TRACE_INPUT") != nullptr) {
        fprintf(stderr, "[input] inject key=%u type=%u dispatcher=%u attached_vp=%d\n",
            static_cast<unsigned>(key), static_cast<unsigned>(type),
            attached_dispatcher_, active_input_viewport_ != 0 ? 1 : 0);
    }
    if(modal_dialog_message_ && !dialog_message_result_ && type == InputType::Short) {
        if(auto result = dialog_key_result(*modal_dialog_message_, key)) {
            dialog_message_result_ = *result;
        }
        return Result<bool>::success(true);
    }
    if(modal_file_browser_ && !active_dispatcher()) {
        handle_file_browser_key(*modal_file_browser_, key, type, memory);
        return Result<bool>::success(true);
    }
    if(view_holder_ && view_holder_->attached && !active_dispatcher() &&
       type == InputType::Short) {
        auto view = resolve_view(view_holder_->view_handle);
        if(view && view->host_widget_kind != 0) {
            // Host-backed module views inside a view holder consume input
            // through the same host handlers the dispatcher path uses; the
            // render side already mirrored this split (blank-fix), the input
            // side is what lets view_holder submenu/widget UIs act.
            bool consumed = false;
            if(view->host_widget_kind == 1) {
                if(auto submenu = handles_->get<SubmenuObject>(view->host_widget_handle)) {
                    consumed = handle_submenu_input_host(*submenu, key, type);
                }
            } else if(view->host_widget_kind == 2) {
                if(auto widget = handles_->get<WidgetObject>(view->host_widget_handle)) {
                    consumed = handle_widget_input_host(*widget, key, type);
                }
            } else if(view->host_widget_kind == 12) {
                if(auto menu = handles_->get<MenuObject>(view->host_widget_handle)) {
                    consumed = handle_menu_input_host(*menu, key, type);
                }
            }
            view_holder_->dirty = true;
            if(!consumed && key == InputKey::Back && view_holder_->back_callback != 0) {
                GuestWorkItem work;
                work.function = GuestPtr{view_holder_->back_callback};
                work.args = {view_holder_->back_context, 0, 0, 0};
                work.arg_count = 1;
                work.debug_name = "view-holder-back";
                work_queue_->push(std::move(work));
            }
            return Result<bool>::success(true);
        }
        if(view && view->input_callback != 0) {
            std::vector<std::byte> payload(8, std::byte{0});
            const std::uint32_t sequence = input_sequence_++;
            for(std::size_t i = 0; i < 4; ++i) {
                payload[i] = static_cast<std::byte>((sequence >> (i * 8u)) & 0xffu);
            }
            payload[4] = static_cast<std::byte>(static_cast<std::uint32_t>(key) & 0xffu);
            payload[5] = static_cast<std::byte>(static_cast<std::uint32_t>(type) & 0xffu);

            GuestWorkItem item;
            item.function = GuestPtr{view->input_callback};
            item.args = {GuestWorkItem::payload_arg_marker, view->context, 0, 0};
            item.arg_count = 2;
            item.stack_payload = std::move(payload);
            item.debug_name = "view-holder-input";
            item.result = std::make_shared<CallbackResult>();
            input_result_meta_[item.result.get()] = {key, type, 0};
            pending_input_results_.push_back(item.result);
            work_queue_->push(std::move(item));
        } else if(key == InputKey::Back && view_holder_->back_callback != 0) {
            GuestWorkItem work;
            work.function = GuestPtr{view_holder_->back_callback};
            work.args = {view_holder_->back_context, 0, 0, 0};
            work.arg_count = 1;
            work.debug_name = "view-holder-back";
            work_queue_->push(std::move(work));
        }
        return Result<bool>::success(true);
    }
    if(auto dispatcher = active_dispatcher()) {
        if(dispatcher->vp_input_callback != 0) {
            // App hooked the dispatcher viewport input: enqueue its callback
            // with a real InputEvent; chaining to the saved callback lands in
            // dispatcher_view_port_input_thunk -> handle_dispatcher_input.
            std::vector<std::byte> payload(8, std::byte{0});
            const std::uint32_t sequence = input_sequence_++;
            for(std::size_t i = 0; i < 4; ++i) {
                payload[i] = static_cast<std::byte>((sequence >> (i * 8u)) & 0xffu);
            }
            payload[4] = static_cast<std::byte>(static_cast<std::uint32_t>(key) & 0xffu);
            payload[5] = static_cast<std::byte>(static_cast<std::uint32_t>(type) & 0xffu);
            GuestWorkItem item;
            item.function = GuestPtr{dispatcher->vp_input_callback};
            item.args = {GuestWorkItem::payload_arg_marker, dispatcher->vp_input_context, 0, 0};
            item.arg_count = 2;
            item.stack_payload = std::move(payload);
            item.debug_name = "view-port-hooked-input";
            work_queue_->push(std::move(item));
            return Result<bool>::success(true);
        }
        return handle_dispatcher_input(dispatcher, key, type, memory);
    }
    auto view_port = handles_->get<ViewPortObject>(active_input_viewport_);
    if(view_port == nullptr || view_port->input_callback == 0 || !view_port->enabled) {
        // No consumer attached yet: firmware queues the event in the gui
        // input queue regardless (gui_input_events_callback puts before any
        // routing decision), so boot-time keypresses are replayed once a
        // dispatcher/viewport attaches instead of vanishing.
        if(!draining_input_ && pending_input_events_.size() < 8) {
            pending_input_events_.emplace_back(key, type);
            return Result<bool>::success(true);
        }
        return Result<bool>::success(false);
    }

    // InputEvent layout with -fshort-enums: u32 sequence @0, u8 key @4, u8 type @5, padded to 8.
    std::vector<std::byte> payload(8, std::byte{0});
    const std::uint32_t sequence = input_sequence_++;
    for(std::size_t i = 0; i < 4; ++i) {
        payload[i] = static_cast<std::byte>((sequence >> (i * 8u)) & 0xffu);
    }
    payload[4] = static_cast<std::byte>(static_cast<std::uint32_t>(key) & 0xffu);
    payload[5] = static_cast<std::byte>(static_cast<std::uint32_t>(type) & 0xffu);

    GuestWorkItem item;
    item.function = GuestPtr{view_port->input_callback};
    item.args = {GuestWorkItem::payload_arg_marker, view_port->input_context, 0, 0};
    item.arg_count = 2;
    item.stack_payload = std::move(payload);
    item.debug_name = "view-port-input";
    // Same lifetime gate as draws: back-press teardown is the commonest
    // free-with-input-queued sequence there is.
    const std::uint32_t vp_handle = active_input_viewport_;
    item.validate = [this, vp_handle]() {
        auto live = handles_->get<ViewPortObject>(vp_handle);
        return live && live->enabled;
    };
    work_queue_->push(std::move(item));
    // Firmware gui redraws the viewport after every input event it consumes:
    // games whose state advanced inside the input callback paint the result
    // without calling view_port_update themselves. The redraw work queues
    // behind the input callback, so ordering is preserved.
    enqueue_view_port_draw(active_input_viewport_, view_port);
    return Result<bool>::success(true);
}

GuiService::IconFrameInfo GuiService::read_icon_info(GuestMemory& memory, std::uint32_t icon_ptr) {
    IconFrameInfo info;
    if(icon_ptr == 0) return info;
    auto header = memory.read(GuestPtr{icon_ptr}, 12);
    if(!header) return info;
    const auto& bytes = header.value();
    info.width = static_cast<std::uint8_t>(bytes[0]) |
        (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[1])) << 8u);
    info.height = static_cast<std::uint8_t>(bytes[2]) |
        (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[3])) << 8u);
    info.frame_count = static_cast<std::uint8_t>(bytes[4]);
    info.frame_rate = static_cast<std::uint8_t>(bytes[5]);
    if(info.frame_count == 0) info.frame_count = 1;
    return info;
}

void GuiService::attach_framebuffer_mirror(GuestWorkItem& item) {
    canvas_arg();
    if(canvas_struct_.value == 0) return;
    auto previous = std::move(item.prepare);
    item.prepare = [this, previous = std::move(previous)]() {
        if(previous) previous();
        // gui_draw_view_port resets the compositor canvas (color/font) before
        // every draw — guest callbacks rely on that rather than re-setting
        // color each frame.
        if(auto canvas = handles_->get<CanvasObject>(canvas_handle_)) {
            canvas->color = 1;
            canvas->font = 0;
        }
        sync_guest_canvas_buffer(heap_->memory(), true);
    };
    item.finish = [this](GuestMemory& memory) {
        merge_framebuffer_source(memory);
    };
}

Result<void> GuiService::accept_noop_void(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

std::shared_ptr<GuiService::ViewDispatcherObject> GuiService::active_dispatcher() {
    if(attached_dispatcher_ == 0) return nullptr;
    auto dispatcher = resolve_dispatcher(attached_dispatcher_);
    if(dispatcher == nullptr || !dispatcher->attached) return nullptr;
    return dispatcher;
}

void GuiService::push_active_view_draw() {
    auto dispatcher = active_dispatcher();
    if(!dispatcher) return;
    auto view_it = dispatcher->views.find(dispatcher->current_view);
    if(view_it == dispatcher->views.end()) return;
    auto view = resolve_view(view_it->second);
    if(!view || view->draw_callback == 0) return;
    if(!work_queue_->empty()) return;

    const std::uint32_t orientation = view->orientation;
    GuestWorkItem item;
    item.function = GuestPtr{view->draw_callback};
    item.args = {canvas_arg(), view->model_ptr, 0, 0};
    item.arg_count = 2;
    item.debug_name = "view-draw";
    item.prepare = [this, orientation]() {
        framebuffer_.clear();
        if(auto canvas = handles_->get<CanvasObject>(canvas_handle_)) {
            canvas->orientation = orientation;
        }
    };
    attach_framebuffer_mirror(item);
    work_queue_->push(std::move(item));
}

// Draws one view through whichever path it uses: host-side widget renderer
// for module views (submenu, text_input, ...) or a queued guest draw callback
// for plain Views. Returns true when something was drawn or queued — and on
// false the framebuffer is left untouched (a missing view must not erase the
// last completed frame). composite=false gives the view sole-frame semantics
// (host draws self-clear; queued guest items clear in prepare); composite=true
// layers the view over the existing frame for view-stack bottom-to-top
// rendering — host draws run on a scratch then OR-merge back, queued items
// skip the prepare clear.
bool GuiService::dispatch_view_draw(const std::shared_ptr<ViewObject>& view, bool composite) {
    if(!view) return false;
    if(std::getenv("NARVAL_DEBUG_VDRAW")) {
        fprintf(stderr, "[vdraw] kind=%u wh=%08x cb=%08x comp=%d\n",
            view->host_widget_kind, view->host_widget_handle, view->draw_callback, composite ? 1 : 0);
    }
    auto run_host_draw = [&](auto&& draw_fn) -> bool {
        if(!composite) {
            draw_fn();
            return true;
        }
        MonoFramebuffer below = framebuffer_;
        draw_fn(); // draw_*_host fns self-clear, leaving only this layer
        framebuffer_.or_from(below);
        return true;
    };
    if(view->host_widget_kind == 14) {
        auto stack = handles_->get<ViewStackObject>(view->host_widget_handle);
        if(stack) {
            dispatch_view_stack_draw(*stack, composite);
            return true;
        }
    }
    if(view->host_widget_kind == 13) {
        auto browser = handles_->get<FileBrowserObject>(view->host_widget_handle);
        if(browser) return run_host_draw([&] { draw_file_browser_host(*browser); });
    }
    if(view->host_widget_kind == 12) {
        auto menu = handles_->get<MenuObject>(view->host_widget_handle);
        if(menu) return run_host_draw([&] { draw_menu_host(*menu); });
    }
    if(view->host_widget_kind == 15) {
        auto menu = handles_->get<ButtonMenuObject>(view->host_widget_handle);
        if(menu) return run_host_draw([&] { draw_button_menu_host(*menu); });
    }
    if(view->host_widget_kind == 16) {
        if(!composite) framebuffer_.clear();
        return true;
    }
    if(view->host_widget_kind == 11) {
        auto input = handles_->get<NumberInputObject>(view->host_widget_handle);
        if(input) return run_host_draw([&] { draw_number_input_host(*input); });
    }
    if(view->host_widget_kind == 10) {
        auto input = handles_->get<ByteInputObject>(view->host_widget_handle);
        if(input) return run_host_draw([&] { draw_byte_input_host(*input); });
    }
    if(view->host_widget_kind == 9) {
        return run_host_draw([&] { draw_loading_host(); });
    }
    if(view->host_widget_kind == 8) {
        auto dialog = handles_->get<DialogExObject>(view->host_widget_handle);
        if(dialog) return run_host_draw([&] { draw_dialog_ex_host(*dialog); });
    }
    if(view->host_widget_kind == 7) {
        auto box = handles_->get<TextBoxObjectT>(view->host_widget_handle);
        if(box) return run_host_draw([&] { draw_text_box_host(*box); });
    }
    if(view->host_widget_kind == 6) {
        auto popup = handles_->get<PopupObject>(resolve_popup_handle(view->host_widget_handle));
        if(popup) return run_host_draw([&] { draw_popup_host(*popup); });
    }
    if(view->host_widget_kind == 5) {
        auto browser = handles_->get<FileBrowserObject>(view->host_widget_handle);
        if(browser) return run_host_draw([&] { draw_file_browser_host(*browser); });
    }
    if(view->host_widget_kind == 4) {
        auto input = handles_->get<TextInputObject>(view->host_widget_handle);
        if(input) return run_host_draw([&] { draw_text_input_host(*input); });
    }
    if(view->host_widget_kind == 3) {
        auto list = handles_->get<VariableItemListObject>(view->host_widget_handle);
        if(list) return run_host_draw([&] { draw_variable_item_list_host(*list); });
    }
    if(view->host_widget_kind == 2) {
        auto widget = handles_->get<WidgetObject>(view->host_widget_handle);
        if(widget) return run_host_draw([&] { draw_widget_host(*widget); });
    }
    if(view->host_widget_kind == 1) {
        auto submenu = handles_->get<SubmenuObject>(resolve_submenu_handle(view->host_widget_handle));
        if(submenu) return run_host_draw([&] { draw_submenu_host(*submenu); });
    }
    if(view->draw_callback == 0) return false;
    const std::uint32_t orientation = view->orientation;
    GuestWorkItem item;
    item.function = GuestPtr{view->draw_callback};
    item.args = {canvas_arg(), view->model_ptr, 0, 0};
    item.arg_count = 2;
    item.debug_name = "view-draw";
    item.prepare = [this, composite, orientation]() {
        if(!composite) framebuffer_.clear();
        if(auto canvas = handles_->get<CanvasObject>(canvas_handle_)) {
            canvas->orientation = orientation;
        }
    };
    attach_framebuffer_mirror(item);
    work_queue_->push(std::move(item));
    return true;
}

void GuiService::dispatch_current_view_draw(const std::shared_ptr<ViewDispatcherObject>& dispatcher) {
    auto view_it = dispatcher->views.find(dispatcher->current_view);
    if(view_it != dispatcher->views.end()) {
        if(dispatch_view_draw(resolve_view(view_it->second), /*composite=*/false)) return;
    }
    push_active_view_draw();
}

void GuiService::pump_redraw(std::uint32_t current_tick, GuestMemory& memory) {
    current_tick_ = current_tick;
    if(!pending_input_events_.empty() && !draining_input_) {
        draining_input_ = true;
        std::deque<std::pair<InputKey, InputType>> remaining;
        while(!pending_input_events_.empty()) {
            auto [key, type] = pending_input_events_.front();
            pending_input_events_.pop_front();
            auto consumed = inject_input(key, type, memory);
            if(!consumed || !consumed.value()) remaining.emplace_back(key, type);
        }
        pending_input_events_ = std::move(remaining);
        draining_input_ = false;
    }
    auto dispatcher = active_dispatcher();
    if(view_holder_ && view_holder_->attached && (!dispatcher || !dispatcher->running) &&
       !modal_file_browser_ && !modal_dialog_message_ && work_queue_->empty()) {
        auto view = resolve_view(view_holder_->view_handle);
        if(view && view_holder_->dirty) {
            if(view->host_widget_kind != 0) {
                // Host-backed module views (submenu, widget, ...) render
                // synchronously through the same path the dispatcher uses;
                // requiring a guest draw callback here left view_holder apps
                // with module UIs permanently blank.
                if(dispatch_view_draw(view, false)) {
                    published_frame_ = framebuffer_;
                    has_published_frame_ = true;
                }
                view_holder_->dirty = false;
            } else if(view->draw_callback != 0) {
                const std::uint32_t orientation = view->orientation;
                GuestWorkItem item;
                item.function = GuestPtr{view->draw_callback};
                item.args = {canvas_arg(), view->model_ptr, 0, 0};
                item.arg_count = 2;
                item.debug_name = "view-holder-draw";
                item.prepare = [this, orientation]() {
                    framebuffer_.clear();
                    if(auto canvas = handles_->get<CanvasObject>(canvas_handle_)) {
                        canvas->orientation = orientation;
                    }
                };
                attach_framebuffer_mirror(item);
                work_queue_->push(std::move(item));
                view_holder_->dirty = false;
            }
        }
    }
    if((!dispatcher || !dispatcher->running) && modal_file_browser_) {
        framebuffer_.clear();
        draw_file_browser_host(*modal_file_browser_);
        published_frame_ = framebuffer_;
        has_published_frame_ = true;
    }
    if(modal_dialog_message_) {
        framebuffer_.clear();
        draw_dialog_ex_host(*modal_dialog_message_);
        published_frame_ = framebuffer_;
        has_published_frame_ = true;
        return;
    }
    if(gui_pass_requested_ && work_queue_->empty() && !attached_view_ports_.empty()) {
        // One compositor pass: clear once, then every enabled viewport draws
        // onto the same canvas in layer order — matching firmware gui.
        bool first = true;
        for(const auto& [layer, handle] : attached_view_ports_) {
            auto vp = handles_->get<ViewPortObject>(handle);
            if(!vp || !vp->enabled || vp->draw_callback == 0) continue;
            const std::uint32_t orientation = vp->orientation;
            GuestWorkItem item;
            item.function = GuestPtr{vp->draw_callback};
            item.args = {canvas_arg(), vp->draw_context, 0, 0};
            item.arg_count = 2;
            item.debug_name = "view-port-draw";
            // The queue outlives teardown: an app freeing the port with this
            // draw still queued must not execute it — the draw callback runs
            // guest code that touches the freed object graph (the mutex
            // acquire crash in f0_claude_remote was exactly this). Validate
            // against live attachment state at dispatch time.
            item.validate = [this, handle]() {
                auto live = handles_->get<ViewPortObject>(handle);
                if(!live || !live->enabled) return false;
                return std::any_of(attached_view_ports_.begin(), attached_view_ports_.end(),
                    [handle](const auto& e) { return e.second == handle; });
            };
            const bool clear = first;
            item.prepare = [this, clear, orientation]() {
                if(clear) framebuffer_.clear();
                if(auto canvas = handles_->get<CanvasObject>(canvas_handle_)) {
                    canvas->orientation = orientation;
                }
            };
            attach_framebuffer_mirror(item);
            work_queue_->push(std::move(item));
            first = false;
        }
        gui_pass_requested_ = false;
    }
    if(!framebuffer_callbacks_.empty() && work_queue_->empty()) {
        // Compositor framebuffer callbacks run once per frame independent of
        // any dispatcher — direct-draw apps register one as their renderer.
        const auto& [cb, ctx] = framebuffer_callbacks_.front();
        const std::uint32_t canvas_ptr = canvas_arg(); // also allocates the mirror
        GuestWorkItem item;
        item.function = GuestPtr{cb};
        // Firmware signature is (uint8_t* fb, size_t fb_size, Canvas* canvas,
        // void* ctx) — the callback blits straight into the framebuffer.
        item.args = {guest_canvas_buffer_.value, MonoFramebuffer::byte_size,
                     canvas_ptr, ctx};
        item.arg_count = 4;
        item.debug_name = "framebuffer-callback";
        attach_framebuffer_mirror(item);
        work_queue_->push(std::move(item));
    }
    if(!dispatcher || !dispatcher->running) return;
    const bool trace_pump = std::getenv("NARVAL_TRACE_PUMP") != nullptr;

    if(dispatcher->tick_callback != 0 && dispatcher->tick_period != 0) {
        if(dispatcher->next_tick == 0) dispatcher->next_tick = current_tick + dispatcher->tick_period;
        if(static_cast<std::int32_t>(current_tick - dispatcher->next_tick) >= 0) {
            dispatcher->next_tick = current_tick + dispatcher->tick_period;
            GuestWorkItem item;
            item.function = GuestPtr{dispatcher->tick_callback};
            item.args = {dispatcher->event_context, 0, 0, 0};
            item.arg_count = 1;
            item.debug_name = "view-tick-event";
            work_queue_->push(std::move(item));
            dispatcher->redraw_pending = true;
        }
    }

    if(trace_pump) {
        fprintf(stderr, "[pump] redraw_pending=%d queue=%zu current_view=%u\n",
            dispatcher->redraw_pending ? 1 : 0, work_queue_->size(), dispatcher->current_view);
    }
    if(!dispatcher->redraw_pending) return;
    if(work_queue_->size() > 0) {
        // Host-widget views paint synchronously from host-side state: there
        // is no guest-callback ordering hazard, and deferring them behind a
        // never-draining work queue starved their redraws forever — tick-
        // driven scene-manager apps re-enqueue a tick every slice, so the
        // queue is never empty at pump time. Guest-callback views (and the
        // vp draw hook) still defer: their draw must queue behind the input
        // work that mutated state.
        auto view_it = dispatcher->views.find(dispatcher->current_view);
        auto view = view_it != dispatcher->views.end() ? resolve_view(view_it->second) : nullptr;
        const bool host_backed = view && view->host_widget_kind != 0 &&
            view->draw_callback == 0 && dispatcher->vp_draw_callback == 0;
        if(!host_backed) return;
    }

    if(dispatcher->vp_draw_callback != 0) {
        // The app hooked the dispatcher's viewport draw callback: run its
        // guest hook; it chains to the saved firmware callback which lands
        // in dispatcher_view_port_draw_thunk -> dispatch_current_view_draw.
        GuestWorkItem item;
        item.function = GuestPtr{dispatcher->vp_draw_callback};
        item.args = {canvas_arg(), dispatcher->vp_draw_context, 0, 0};
        item.arg_count = 2;
        item.debug_name = "view-port-hooked-draw";
        item.prepare = [this]() { framebuffer_.clear(); };
        attach_framebuffer_mirror(item);
        work_queue_->push(std::move(item));
        dispatcher->redraw_pending = false;
        return;
    }
    const std::size_t queue_before = work_queue_->size();
    dispatch_current_view_draw(dispatcher);
    dispatcher->redraw_pending = false;
    // A dispatch that did not enqueue new guest work painted synchronously
    // (host widgets): the framebuffer is a complete frame regardless of how
    // much unrelated work (ticks) is still queued. Gating the publish on a
    // fully-empty queue starved tick-driven apps exactly like the redraw
    // deferral above did.
    if(work_queue_->size() == queue_before) {
        published_frame_ = framebuffer_;
        has_published_frame_ = true;
    }
}

void GuiService::process_callback_results(GuestMemory& memory) {
    // Input consumed semantics: an unconsumed Back input falls through to the
    // navigation callback; anything else is dropped.
    for(auto it = pending_input_results_.begin(); it != pending_input_results_.end();) {
        auto& result = *it;
        if(!result->done) {
            ++it;
            continue;
        }
        const auto meta_it = input_result_meta_.find(result.get());
        const bool consumed = result->r0 != 0;
        if(meta_it != input_result_meta_.end()) {
            const InputKey key = meta_it->second.key;
            const InputType type = meta_it->second.type;
            const std::uint32_t dispatcher_handle = meta_it->second.dispatcher_handle;
            if(dispatcher_handle == 0 && view_holder_) {
                // View-holder input result: unconsumed events re-arm the draw;
                // an unconsumed Back fires the holder's back callback.
                view_holder_->dirty = true;
                if(!consumed && key == InputKey::Back &&
                   view_holder_->back_callback != 0) {
                    GuestWorkItem work;
                    work.function = GuestPtr{view_holder_->back_callback};
                    work.args = {view_holder_->back_context, 0, 0, 0};
                    work.arg_count = 1;
                    work.debug_name = "view-holder-back";
                    work_queue_->push(std::move(work));
                }
                input_result_meta_.erase(meta_it);
                it = pending_input_results_.erase(it);
                continue;
            }
            auto dispatcher = resolve_dispatcher(dispatcher_handle);
            if(dispatcher) dispatcher->redraw_pending = true;
            if(!consumed && meta_it->second.stack_handle != 0) {
                // Firmware view_stack_input descent: the view did not consume
                // the event, so offer it to the next view down the stack.
                const std::uint32_t stack_handle = meta_it->second.stack_handle;
                const std::int32_t resume_index = meta_it->second.resume_index;
                auto stack = handles_->get<ViewStackObject>(stack_handle);
                input_result_meta_.erase(meta_it);
                it = pending_input_results_.erase(it);
                if(stack && resume_index >= 0) {
                    handle_view_stack_key(*stack, stack_handle, key, type, memory, resume_index);
                } else if(stack && key == InputKey::Back &&
                          (type == InputType::Short || type == InputType::Long)) {
                    if(auto active = active_dispatcher()) emit_back_navigation(active);
                }
                continue;
            }
            if(!consumed && dispatcher &&
               key == InputKey::Back &&
               (type == InputType::Short || type == InputType::Long)) {
                if(dispatcher->navigation_callback != 0) {
                    GuestWorkItem nav;
                    nav.function = GuestPtr{dispatcher->navigation_callback};
                    nav.args = {dispatcher->event_context, 0, 0, 0};
                    nav.arg_count = 1;
                    nav.debug_name = "view-navigation";
                    nav.result = std::make_shared<CallbackResult>();
                    navigation_result_meta_[nav.result.get()] = dispatcher_handle;
                    pending_navigation_results_.push_back(nav.result);
                    work_queue_->push(std::move(nav));
                } else {
                    dispatcher->should_exit = true;
                }
            }
            input_result_meta_.erase(meta_it);
        }
        it = pending_input_results_.erase(it);
    }

    for(auto it = pending_navigation_results_.begin(); it != pending_navigation_results_.end();) {
        auto& result = *it;
        if(!result->done) {
            ++it;
            continue;
        }
        const auto meta_it = navigation_result_meta_.find(result.get());
        if(meta_it != navigation_result_meta_.end()) {
            auto dispatcher = resolve_dispatcher(meta_it->second);
            if(dispatcher) {
                dispatcher->redraw_pending = true;
                // Navigation callback returns bool: false means leave the app.
                if(result->r0 == 0) dispatcher->should_exit = true;
            }
            navigation_result_meta_.erase(meta_it);
        }
        it = pending_navigation_results_.erase(it);
    }
}

std::optional<std::uint32_t> GuiService::try_satisfy_wait(const WaitDescriptor& wait) {
    if(wait.reason == WaitReason::DialogMessage) {
        if(dialog_message_result_) {
            const std::uint32_t result = *dialog_message_result_;
            dialog_message_result_.reset();
            modal_dialog_message_.reset();
            return result;
        }
        return std::nullopt;
    }
    if(wait.reason != WaitReason::ViewDispatcherRun) return std::nullopt;
    auto dispatcher = resolve_dispatcher(wait.object_handle);
    if(std::getenv("NARVAL_TRACE_PUMP")) {
        fprintf(stderr, "[wait] vdrun handle=%u found=%d exit=%d\n",
            wait.object_handle, dispatcher != nullptr ? 1 : 0,
            dispatcher ? (dispatcher->should_exit ? 1 : 0) : -1);
    }
    if(dispatcher == nullptr) return 0;
    if(dispatcher->should_exit) return 0;
    return std::nullopt;
}

std::shared_ptr<GuiService::ViewObject> GuiService::resolve_view(std::uint32_t value) {
    auto it = view_ptr_map_.find(value);
    return handles_->get<ViewObject>(it != view_ptr_map_.end() ? it->second : value);
}

void GuiService::sync_view_struct(ViewObject& view, ApiInvocation& invocation) {
    if(view.guest_struct.value == 0) return;
    // struct View (view_i.h): draw, input, custom, model_type, previous,
    // enter, exit, orientation, update_cb, update_ctx, model, context.
    const std::uint32_t fields[] = {
        view.draw_callback, view.input_callback, view.custom_callback,
        view.model_type, view.previous_callback, view.enter_callback,
        view.exit_callback, view.orientation, view.update_callback,
        view.update_callback_context, view.model_ptr, view.context};
    const std::size_t count = sizeof(fields) / sizeof(fields[0]);
    std::vector<std::byte> body(count * 4, std::byte{0});
    for(std::size_t i = 0; i < count; ++i) {
        for(int b = 0; b < 4; ++b) {
            body[i * 4 + b] = static_cast<std::byte>((fields[i] >> (8u * b)) & 0xffu);
        }
    }
    (void)invocation.memory().write(view.guest_struct, body);
}

std::uint32_t GuiService::publish_view(std::shared_ptr<ViewObject> view, ApiInvocation& invocation) {
    const std::uint32_t handle = handles_->insert(view);
    auto allocation = heap_->allocate(0x30, 4);
    if(!allocation) return handle;
    view->guest_struct = allocation.value();
    view_ptr_map_[view->guest_struct.value] = handle;
    sync_view_struct(*view, invocation);
    return view->guest_struct.value;
}

std::shared_ptr<GuiService::ViewDispatcherObject> GuiService::resolve_dispatcher(std::uint32_t value) {
    auto it = dispatcher_ptr_map_.find(value);
    return handles_->get<ViewDispatcherObject>(it != dispatcher_ptr_map_.end() ? it->second : value);
}

void GuiService::set_guest_invoker(GuestInvoker* invoker) {
    invoker_ = invoker;
}

std::optional<bool> GuiService::invoke_scene_event(std::shared_ptr<SceneManagerObjectT>& manager, std::uint32_t event_type, std::uint32_t event_data) {
    if(invoker_ == nullptr || manager->current_scene >= manager->on_event.size()) {
        return std::nullopt;
    }
    const std::uint32_t handler = manager->on_event[manager->current_scene];
    if(handler == 0) return false;
    // SceneManagerEvent is passed by value: {type, event} fills r1/r2.
    auto result = invoker_->invoke_sync(handler, {manager->context, event_type, event_data, 0}, 3);
    if(!result) return std::nullopt;
    return result.value() != 0;
}

void GuiService::set_directory_lister(DirectoryLister lister) {
    directory_lister_ = std::move(lister);
}

void GuiService::set_string_writer(StringWriter writer) {
    string_writer_ = std::move(writer);
}

Result<void> GuiService::text_box_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<TextBoxObjectT>()));
    return Result<void>::success();
}

Result<void> GuiService::text_box_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::text_box_reset(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto box = handles_->get<TextBoxObjectT>(handle.value());
    if(box) {
        box->text.clear();
        box->scroll_lines = 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::text_box_get_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto box = handles_->get<TextBoxObjectT>(handle.value());
    if(!box) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid text box"));
    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = handle.value();
    view->host_widget_kind = 7;
    invocation.set_result_u32(publish_view(view, invocation));
    return Result<void>::success();
}

Result<void> GuiService::text_box_set_text(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto ptr = arg(invocation, 1);
    if(!handle || !ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "text args"));
    auto box = handles_->get<TextBoxObjectT>(handle.value());
    if(!box) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid text box"));
    box->text.clear();
    box->scroll_lines = 0;
    if(ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(text) box->text = std::move(text.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::text_box_set_focus(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::merge_framebuffer_source(GuestMemory& memory) {
    // u8g2_t fb pointer at Canvas+0x34 is authoritative: raw-blitting apps
    // repoint it at their own .bss framebuffer instead of using
    // canvas_get_buffer's mirror.
    if(canvas_struct_.value != 0) {
        auto fb = memory.read_u32(GuestPtr{canvas_struct_.value + 0x34});
        if(std::getenv("NARVAL_TRACE_MERGE")) {
            fprintf(stderr, "[merge] canvas+0x34=%08x mirror=%08x\n",
                fb ? fb.value() : 0, guest_canvas_buffer_.value);
        }
        if(fb && fb.value() != 0 && fb.value() != guest_canvas_buffer_.value) {
            auto raw = memory.read(GuestPtr{fb.value()}, MonoFramebuffer::byte_size);
            if(raw && raw.value().size() == MonoFramebuffer::byte_size) {
                auto& host = framebuffer_.bytes_mut();
                for(std::size_t i = 0; i < MonoFramebuffer::byte_size; ++i) host[i] = raw.value()[i];
                guest_fb_baseline_.assign(host.begin(), host.end());
                if(std::getenv("NARVAL_TRACE_MERGE")) {
                    std::size_t ones = 0;
                    for(auto b : host) ones += __builtin_popcount(static_cast<unsigned char>(b));
                    fprintf(stderr, "[merge] fb-src=%08x ink=%zu\n", fb.value(), ones);
                }
                // The merge runs at draw-completion, so the copied bytes are
                // a finished frame. Returning without publishing left raw-
                // blitting apps reading the live buffer mid-clear on every
                // consumer that samples between pumps.
                published_frame_ = framebuffer_;
                has_published_frame_ = true;
            }
            return;
        }
    }
    sync_guest_canvas_buffer(memory, false);
    if(std::getenv("NARVAL_TRACE_MERGE")) {
        std::size_t ones = 0;
        for(auto b : framebuffer_.bytes()) ones += __builtin_popcount(static_cast<unsigned char>(b));
        fprintf(stderr, "[merge] mirror ink=%zu\n", ones);
    }
    published_frame_ = framebuffer_;
    has_published_frame_ = true;
}

Result<void> GuiService::menu_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<MenuObject>()));
    return Result<void>::success();
}

Result<void> GuiService::menu_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::menu_get_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    if(!handles_->get<MenuObject>(handle.value())) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid menu"));
    }
    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = handle.value();
    view->host_widget_kind = 12;
    invocation.set_result_u32(publish_view(view, invocation));
    return Result<void>::success();
}

Result<void> GuiService::menu_add_item(ApiInvocation& invocation) {
    // (menu, label, icon, index, callback, context)
    auto handle = arg(invocation, 0);
    auto label_ptr = arg(invocation, 1);
    auto icon_ptr = arg(invocation, 2);
    auto index = arg(invocation, 3);
    auto callback = arg(invocation, 4);
    auto context = arg(invocation, 5);
    if(!handle || !label_ptr || !icon_ptr || !index || !callback || !context) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "menu add item args"));
    }
    auto menu = handles_->get<MenuObject>(handle.value());
    if(!menu) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid menu"));
    MenuItem item;
    if(label_ptr.value() != 0) {
        auto label = read_guest_cstring(invocation.memory(), GuestPtr{label_ptr.value()});
        if(!label) return Result<void>::failure(label.error());
        item.label = std::move(label.value());
    }
    item.icon_ptr = icon_ptr.value();
    if(item.icon_ptr != 0) {
        if(auto decoded = decode_icon_frame(invocation.memory(), item.icon_ptr, 0)) {
            item.icon = std::move(*decoded);
        }
    }
    item.index = index.value();
    item.callback = callback.value();
    item.context = context.value();
    menu->items.push_back(std::move(item));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::menu_reset(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto menu = handles_->get<MenuObject>(handle.value());
    if(menu) {
        menu->items.clear();
        menu->selected = 0;
        menu->window_position = 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::menu_set_selected_item(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto index = arg(invocation, 1);
    if(!handle || !index) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "menu select args"));
    auto menu = handles_->get<MenuObject>(handle.value());
    if(menu) {
        for(std::size_t i = 0; i < menu->items.size(); ++i) {
            if(menu->items[i].index == index.value()) {
                menu->selected = static_cast<std::uint32_t>(i);
                break;
            }
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

bool GuiService::handle_menu_input_host(MenuObject& menu, InputKey key, InputType type) {
    if(std::getenv("NARVAL_TRACE_INPUT") != nullptr) {
        fprintf(stderr, "[input] menu key=%u type=%u items=%zu selected=%u\n",
            static_cast<unsigned>(key), static_cast<unsigned>(type), menu.items.size(), menu.selected);
    }
    if(type != InputType::Short && type != InputType::Repeat) return false;
    if(menu.items.empty()) return false;
    const std::uint32_t count = static_cast<std::uint32_t>(menu.items.size());
    const std::uint32_t items_on_screen = 3;
    if(key == InputKey::Up) {
        if(menu.selected == 0) {
            menu.selected = count - 1;
            menu.window_position = count > items_on_screen ? count - items_on_screen : 0;
        } else {
            --menu.selected;
            if(menu.selected < menu.window_position) menu.window_position = menu.selected;
        }
        return true;
    }
    if(key == InputKey::Down) {
        if(menu.selected + 1 >= count) {
            menu.selected = 0;
            menu.window_position = 0;
        } else {
            ++menu.selected;
            if(menu.selected >= menu.window_position + items_on_screen) {
                menu.window_position = menu.selected - items_on_screen + 1;
            }
        }
        return true;
    }
    if(key == InputKey::Ok) {
        const auto& item = menu.items[menu.selected];
        if(item.callback != 0) {
            GuestWorkItem work;
            work.function = GuestPtr{item.callback};
            work.args = {item.context, item.index, 0, 0};
            work.arg_count = 2;
            work.debug_name = "menu-select";
            work_queue_->push(std::move(work));
        }
        return true;
    }
    return false;
}

Result<void> GuiService::view_stack_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<ViewStackObject>()));
    return Result<void>::success();
}

Result<void> GuiService::view_stack_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_stack_get_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    if(!handles_->get<ViewStackObject>(handle.value())) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view stack"));
    }
    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = handle.value();
    view->host_widget_kind = 14;
    invocation.set_result_u32(publish_view(view, invocation));
    return Result<void>::success();
}

Result<void> GuiService::view_stack_add_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto view_handle = arg(invocation, 1);
    if(!handle || !view_handle) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "view stack args"));
    auto stack = handles_->get<ViewStackObject>(handle.value());
    if(!stack) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view stack"));
    if(std::find(stack->views.begin(), stack->views.end(), view_handle.value()) == stack->views.end()) {
        stack->views.push_back(view_handle.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_stack_remove_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto view_handle = arg(invocation, 1);
    if(!handle || !view_handle) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "view stack args"));
    auto stack = handles_->get<ViewStackObject>(handle.value());
    if(stack) {
        std::erase(stack->views, view_handle.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::dispatch_view_stack_draw(ViewStackObject& stack, bool composite) {
    if(work_queue_->size() > 0) return;
    // Firmware ViewStack draws every view bottom-to-top onto the same canvas —
    // stacks routinely nest module views (submenu/text_input) under an
    // input-only View, so the top-first "first drawable wins" loop used to
    // render nothing at all. Layers after the first composite over the frame.
    bool first_drawn = false;
    for(auto handle : stack.views) {
        auto view = resolve_view(handle);
        if(!view || (view->draw_callback == 0 && view->host_widget_kind == 0)) continue;
        dispatch_view_draw(view, composite || first_drawn);
        first_drawn = true;
    }
    if(auto dispatcher = active_dispatcher()) dispatcher->redraw_pending = false;
}

bool GuiService::handle_view_stack_key(ViewStackObject& stack, std::uint32_t stack_handle,
                                       InputKey key, InputType type, GuestMemory& memory,
                                       std::int32_t start_index) {
    // Firmware view_stack_input: the event is offered to every view from the
    // top of the stack downward and the first consumer stops the descent.
    // Host-backed module views answer synchronously; a plain View queues its
    // guest input callback and the descent resumes in
    // process_callback_results once the consumed bit is known. There is no
    // Back-pop logic in the firmware stack: an unconsumed Back short/long
    // falls out of the bottom and becomes dispatcher navigation.
    if(stack.views.empty()) return false;
    if(start_index < 0) start_index = static_cast<std::int32_t>(stack.views.size()) - 1;

    for(std::int32_t i = start_index; i >= 0; --i) {
        auto view = resolve_view(stack.views[static_cast<std::size_t>(i)]);
        if(!view) continue;

        if(view->host_widget_kind == 14) {
            auto nested = handles_->get<ViewStackObject>(view->host_widget_handle);
            if(nested &&
               handle_view_stack_key(*nested, view->host_widget_handle, key, type, memory, -1)) {
                return true;
            }
            continue;
        }

        if(view->host_widget_kind != 0 && view->input_callback == 0) {
            bool consumed = false;
            bool known = true;
            switch(view->host_widget_kind) {
            case 1: {
                auto submenu = handles_->get<SubmenuObject>(view->host_widget_handle);
                if(submenu) consumed = handle_submenu_input_host(*submenu, key, type);
                break;
            }
            case 2: {
                auto widget = handles_->get<WidgetObject>(view->host_widget_handle);
                if(widget) consumed = handle_widget_input_host(*widget, key, type);
                break;
            }
            case 3: {
                auto list = handles_->get<VariableItemListObject>(view->host_widget_handle);
                if(list) consumed = handle_variable_item_list_input_host(*list, key, type);
                break;
            }
            case 4: {
                auto input = handles_->get<TextInputObject>(view->host_widget_handle);
                if(input) consumed = handle_text_input_key(*input, key, type, memory);
                break;
            }
            case 6: {
                auto popup = handles_->get<PopupObject>(view->host_widget_handle);
                if(popup) consumed = handle_popup_key(*popup);
                break;
            }
            case 8: {
                auto dialog = handles_->get<DialogExObject>(view->host_widget_handle);
                if(dialog) consumed = handle_dialog_ex_key(*dialog, key);
                break;
            }
            case 10: {
                auto input = handles_->get<ByteInputObject>(view->host_widget_handle);
                if(input) consumed = handle_byte_input_key(*input, key, type, memory);
                break;
            }
            case 11: {
                auto input = handles_->get<NumberInputObject>(view->host_widget_handle);
                if(input) consumed = handle_number_input_key(*input, key, type);
                break;
            }
            case 12: {
                auto menu_obj = handles_->get<MenuObject>(view->host_widget_handle);
                if(menu_obj) consumed = handle_menu_input_host(*menu_obj, key, type);
                break;
            }
            case 15: {
                auto menu_obj = handles_->get<ButtonMenuObject>(view->host_widget_handle);
                if(menu_obj) consumed = handle_button_menu_key(*menu_obj, key, type);
                break;
            }
            default:
                known = false;
                break;
            }
            (void)known;
            if(consumed) return true;
            continue;
        }

        if(view->input_callback != 0) {
            std::vector<std::byte> payload(8, std::byte{0});
            const std::uint32_t sequence = input_sequence_++;
            for(std::size_t b = 0; b < 4; ++b) {
                payload[b] = static_cast<std::byte>((sequence >> (b * 8u)) & 0xffu);
            }
            payload[4] = static_cast<std::byte>(static_cast<std::uint32_t>(key) & 0xffu);
            payload[5] = static_cast<std::byte>(static_cast<std::uint32_t>(type) & 0xffu);

            GuestWorkItem item;
            item.function = GuestPtr{view->input_callback};
            item.args = {GuestWorkItem::payload_arg_marker, view->context, 0, 0};
            item.arg_count = 2;
            item.stack_payload = std::move(payload);
            item.debug_name = "view-stack-input";
            item.result = std::make_shared<CallbackResult>();
            item.args[2] = static_cast<std::uint32_t>(key);
            item.args[3] = static_cast<std::uint32_t>(type);
            InputResultMeta meta;
            meta.key = key;
            meta.type = type;
            meta.dispatcher_handle = attached_dispatcher_;
            meta.stack_handle = stack_handle;
            meta.resume_index = i - 1;
            input_result_meta_[item.result.get()] = meta;
            pending_input_results_.push_back(item.result);
            work_queue_->push(std::move(item));
            return true;
        }
    }

    // Nobody in the stack consumed the event: a Back short/long bubbles out
    // to dispatcher navigation, everything else is dropped.
    if(key == InputKey::Back && (type == InputType::Short || type == InputType::Long)) {
        if(auto dispatcher = active_dispatcher()) {
            emit_back_navigation(dispatcher);
            return true;
        }
    }
    return false;
}

void GuiService::emit_back_navigation(const std::shared_ptr<ViewDispatcherObject>& dispatcher) {
    if(!dispatcher) return;
    if(dispatcher->navigation_callback != 0) {
        GuestWorkItem nav;
        nav.function = GuestPtr{dispatcher->navigation_callback};
        nav.args = {dispatcher->event_context, 0, 0, 0};
        nav.arg_count = 1;
        nav.debug_name = "view-navigation";
        nav.result = std::make_shared<CallbackResult>();
        navigation_result_meta_[nav.result.get()] = attached_dispatcher_;
        pending_navigation_results_.push_back(nav.result);
        work_queue_->push(std::move(nav));
    } else {
        dispatcher->should_exit = true;
    }
}

void GuiService::invoke_navigation() {
    emit_back_navigation(active_dispatcher());
}

Result<void> GuiService::populate_variables(const LoadedFapImage& image, GuestMemory& memory) {
    const auto write_bytes = [&memory](GuestPtr at, const std::uint8_t* data, std::size_t size) {
        std::vector<std::byte> bytes(size);
        for(std::size_t i = 0; i < size; ++i) bytes[i] = static_cast<std::byte>(data[i]);
        return memory.write(at, bytes);
    };
    const auto write_u32 = [&memory](GuestPtr at, std::uint32_t value) {
        std::vector<std::byte> bytes(4);
        for(int i = 0; i < 4; ++i) bytes[i] = static_cast<std::byte>((value >> (8u * i)) & 0xffu);
        return memory.write(at, bytes);
    };
    const auto write_u16 = [&memory](GuestPtr at, std::uint16_t value) {
        std::vector<std::byte> bytes(2);
        bytes[0] = static_cast<std::byte>(value & 0xffu);
        bytes[1] = static_cast<std::byte>((value >> 8u) & 0xffu);
        return memory.write(at, bytes);
    };

    for(const auto& placement : image.api_import_plan.placements) {
        if(placement.kind != ApiSymbolKind::Variable) continue;
        const FirmwareIconData* icon = firmware_icon_find(placement.name.c_str());
        if(icon == nullptr) continue;
        const GuestPtr backing = placement.resolved_address;
        if(backing.value == 0 || placement.backing_size < 12 || heap_ == nullptr) continue;

        // Guest layout: struct Icon in the backing itself; the frames pointer
        // array and the compress-format payloads share one heap block:
        //   [frames array: count * u32][frame data concatenated]
        const std::uint32_t array_size = icon->frame_count * 4u;
        const std::uint32_t total = array_size + icon->data_size;
        auto allocation = heap_->allocate(total, 4);
        if(!allocation) continue;
        const std::uint32_t block = allocation.value().value;
        const std::uint32_t data_base = block + array_size;

        (void)write_bytes(GuestPtr{data_base}, icon->data, icon->data_size);
        for(std::uint32_t frame = 0; frame < icon->frame_count; ++frame) {
            (void)write_u32(
                GuestPtr{block + frame * 4u},
                data_base + icon->frame_offsets[frame]);
        }

        (void)write_u16(backing, icon->width);
        (void)write_u16(GuestPtr{backing.value + 2u}, icon->height);
        std::vector<std::byte> counts{
            static_cast<std::byte>(icon->frame_count),
            static_cast<std::byte>(icon->frame_rate)};
        (void)memory.write(GuestPtr{backing.value + 4u}, counts);
        (void)write_u32(GuestPtr{backing.value + 8u}, block);
    }
    return Result<void>::success();
}

} // namespace narval

