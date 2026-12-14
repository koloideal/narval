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

#include "u8g2_font_data.inc"

namespace narval {
namespace {

Result<std::uint32_t> arg(ApiInvocation& invocation, std::size_t index) {
    return invocation.arg32(index);
}

} // namespace

namespace {

// Firmware canvas_set_font mapping: FontPrimary is helvB08, FontSecondary is
// haxrcorp4089, FontKeyboard profont11, FontBigNumbers profont22 — the exact
// bitmaps the on-device u8g2 renders with.
u8g2::Font resolve_font(std::uint32_t font_enum) {
    switch(font_enum) {
    case 1:
        return u8g2::Font(fonts::font_haxrcorp4089);
    case 2:
        return u8g2::Font(fonts::font_profont11);
    case 3:
        return u8g2::Font(fonts::font_profont22);
    default:
        return u8g2::Font(fonts::font_helvB08);
    }
}



} // namespace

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

Result<void> GuiService::register_handlers(ApiDispatcher& dispatcher) {
    const std::pair<const char*, Result<void> (GuiService::*)(ApiInvocation&)> handlers[] = {
        {"view_port_alloc", &GuiService::view_port_alloc},
        {"view_port_free", &GuiService::view_port_free},
        {"view_port_set_orientation", &GuiService::view_port_set_orientation},
        {"view_port_draw_callback_set", &GuiService::view_port_draw_callback_set},
        {"view_port_input_callback_set", &GuiService::view_port_input_callback_set},
        {"view_port_enabled_set", &GuiService::view_port_enabled_set},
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
        {"text_input_alloc", &GuiService::text_input_alloc},
        {"text_input_free", &GuiService::text_input_free},
        {"text_input_reset", &GuiService::text_input_reset},
        {"text_input_get_view", &GuiService::text_input_get_view},
        {"text_input_set_header_text", &GuiService::text_input_set_header_text},
        {"text_input_set_result_callback", &GuiService::text_input_set_result_callback},
        {"text_input_set_minimum_length", &GuiService::text_input_set_minimum_length},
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

Result<std::shared_ptr<GuiService::CanvasObject>> GuiService::canvas_from(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(handle && canvas_struct_.value != 0 && handle.value() == canvas_struct_.value) {
        return Result<std::shared_ptr<CanvasObject>>::success(
            handles_->get<CanvasObject>(canvas_handle_));
    }
    if(!handle) return Result<std::shared_ptr<CanvasObject>>::failure(handle.error());
    auto canvas = handles_->get<CanvasObject>(handle.value());
    if(canvas == nullptr) {
        // Some apps copy the materialized struct Canvas onto their stack/heap
        // and pass the copy back. Any plausible guest pointer that isn't a
        // handle resolves to the shared compositor canvas.
        if(handle.value() >= 0x20000000u && handle.value() < 0x40000000u &&
           canvas_handle_ != 0) {
            return Result<std::shared_ptr<CanvasObject>>::success(
                handles_->get<CanvasObject>(canvas_handle_));
        }
        return Result<std::shared_ptr<CanvasObject>>::failure(Error::make(ErrorCode::InvalidArgument, "invalid canvas handle"));
    }
    return Result<std::shared_ptr<CanvasObject>>::success(canvas);
}

Result<std::shared_ptr<GuiService::ViewPortObject>> GuiService::view_port_from(ApiInvocation& invocation, std::size_t index) {
    auto handle = arg(invocation, index);
    if(!handle) return Result<std::shared_ptr<ViewPortObject>>::failure(handle.error());
    auto view_port = handles_->get<ViewPortObject>(handle.value());
    if(view_port == nullptr) {
        return Result<std::shared_ptr<ViewPortObject>>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view port handle"));
    }
    return Result<std::shared_ptr<ViewPortObject>>::success(view_port);
}

Result<void> GuiService::view_port_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<ViewPortObject>()));
    return Result<void>::success();
}

Result<void> GuiService::view_port_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_port_set_orientation(ApiInvocation& invocation) {
    auto view_port = view_port_from(invocation, 0);
    if(!view_port) return Result<void>::failure(view_port.error());
    auto orientation = arg(invocation, 1);
    if(!orientation) return Result<void>::failure(orientation.error());
    view_port.value()->orientation = orientation.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_port_draw_callback_set(ApiInvocation& invocation) {
    auto raw = arg(invocation, 0);
    if(!raw) return Result<void>::failure(raw.error());
    auto callback = arg(invocation, 1);
    if(!callback) return Result<void>::failure(callback.error());
    auto context = arg(invocation, 2);
    if(!context) return Result<void>::failure(context.error());
    // Dispatcher-internal viewport structs arrive as guest pointers, not
    // handles: the call installs the app's hook on the dispatcher.
    auto internal = dispatcher_view_port_map_.find(raw.value());
    if(internal != dispatcher_view_port_map_.end()) {
        auto dispatcher = resolve_dispatcher(internal->second);
        if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view port"));
        dispatcher->vp_draw_callback = callback.value();
        dispatcher->vp_draw_context = context.value();
        dispatcher->redraw_pending = true;
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto view_port = view_port_from(invocation, 0);
    if(!view_port) return Result<void>::failure(view_port.error());
    view_port.value()->draw_callback = callback.value();
    view_port.value()->draw_context = context.value();
    // Applications frequently attach the viewport before installing the draw
    // callback, and the firmware gui thread repaints continuously once
    // anything requests it; without a nudge here the first frame only appears
    // after the app's first explicit update, which timer-driven apps may
    // defer arbitrarily long.
    if(raw) enqueue_view_port_draw(raw.value(), view_port.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_port_input_callback_set(ApiInvocation& invocation) {
    auto raw = arg(invocation, 0);
    if(!raw) return Result<void>::failure(raw.error());
    auto callback = arg(invocation, 1);
    if(!callback) return Result<void>::failure(callback.error());
    auto context = arg(invocation, 2);
    if(!context) return Result<void>::failure(context.error());
    auto internal = dispatcher_view_port_map_.find(raw.value());
    if(internal != dispatcher_view_port_map_.end()) {
        auto dispatcher = resolve_dispatcher(internal->second);
        if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view port"));
        dispatcher->vp_input_callback = callback.value();
        dispatcher->vp_input_context = context.value();
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto view_port = view_port_from(invocation, 0);
    if(!view_port) return Result<void>::failure(view_port.error());
    view_port.value()->input_callback = callback.value();
    view_port.value()->input_context = context.value();
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    active_input_viewport_ = handle.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<bool> GuiService::handle_dispatcher_input(std::shared_ptr<ViewDispatcherObject> dispatcher,
                                                 InputKey key, InputType type, GuestMemory& memory) {
        auto view_it = dispatcher->views.find(dispatcher->current_view);
        if(view_it != dispatcher->views.end()) {
            auto view = resolve_view(view_it->second);
            if(view && view->host_widget_kind == 14) {
                auto stack = handles_->get<ViewStackObject>(view->host_widget_handle);
                if(stack) {
                    if(handle_view_stack_key(*stack, key, type)) {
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
                    handle_number_input_key(*input, key, type);
                    dispatcher->redraw_pending = true;
                    if(key == InputKey::Back && (type == InputType::Short || type == InputType::Long)) {
                        emit_back_navigation(dispatcher);
                    }
                    return Result<bool>::success(true);
                }
            }
            if(view && view->host_widget_kind == 10) {
                auto input = handles_->get<ByteInputObject>(view->host_widget_handle);
                if(input) {
                    handle_byte_input_key(*input, key, type, memory);
                    dispatcher->redraw_pending = true;
                    if(key == InputKey::Back && (type == InputType::Short || type == InputType::Long)) {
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
                    handle_text_input_key(*input, key, type, memory);
                    dispatcher->redraw_pending = true;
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
    work_queue_->push(std::move(item));
    // Firmware gui redraws the viewport after every input event it consumes:
    // games whose state advanced inside the input callback paint the result
    // without calling view_port_update themselves. The redraw work queues
    // behind the input callback, so ordering is preserved.
    enqueue_view_port_draw(active_input_viewport_, view_port);
    return Result<bool>::success(true);
}

Result<void> GuiService::view_port_enabled_set(ApiInvocation& invocation) {
    auto view_port = view_port_from(invocation, 0);
    if(!view_port) return Result<void>::failure(view_port.error());
    auto enabled = arg(invocation, 1);
    if(!enabled) return Result<void>::failure(enabled.error());
    view_port.value()->enabled = enabled.value() != 0;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::enqueue_view_port_draw(
    std::uint32_t handle,
    const std::shared_ptr<ViewPortObject>& view_port) {
    if(!view_port->enabled || view_port->draw_callback == 0) return;
    if(std::none_of(attached_view_ports_.begin(), attached_view_ports_.end(),
        [handle](const auto& e) { return e.second == handle; })) {
        attached_view_ports_.emplace_back(view_port->layer, handle);
        std::stable_sort(attached_view_ports_.begin(), attached_view_ports_.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });
    }
    gui_pass_requested_ = true;
}

Result<void> GuiService::view_port_update(ApiInvocation& invocation) {
    auto view_port = view_port_from(invocation, 0);
    if(!view_port) return Result<void>::failure(view_port.error());
    auto handle = arg(invocation, 0);
    enqueue_view_port_draw(handle ? handle.value() : 0, view_port.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::gui_add_view_port(ApiInvocation& invocation) {
    // Firmware semantics: attaching a viewport to the gui requests a redraw,
    // which is how direct-viewport applications paint their first frame
    // without ever calling view_port_update.
    auto view_port = view_port_from(invocation, 1);
    if(view_port) {
        view_port.value()->enabled = true;
        auto handle = arg(invocation, 1);
        auto layer = arg(invocation, 2);
        view_port.value()->layer = layer ? layer.value() : 0;
        enqueue_view_port_draw(handle ? handle.value() : 0, view_port.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::gui_remove_view_port(ApiInvocation& invocation) {
    auto handle = arg(invocation, 1);
    if(handle) {
        std::erase_if(attached_view_ports_,
            [h = handle.value()](const auto& e) { return e.second == h; });
    }
    auto view_port = view_port_from(invocation, 1);
    if(view_port) view_port.value()->enabled = false;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_set_color(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto color = arg(invocation, 1);
    if(!color) return Result<void>::failure(color.error());
    canvas.value()->color = color.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_set_font(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto font = arg(invocation, 1);
    if(!font) return Result<void>::failure(font.error());
    canvas.value()->font = font.value();
    canvas.value()->custom_font_bytes.clear();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::set_canvas_pixel(CanvasObject& canvas, std::int32_t x, std::int32_t y) {
    // Mirrors u8g2 rotation used by official canvas_set_orientation:
    //   Horizontal(0)=R0, HorizontalFlip(1)=R2, Vertical(2)=R3, VerticalFlip(3)=R1.
    switch(canvas.orientation) {
    case 1:
        canvas.framebuffer->set_pixel(127 - x, 63 - y, canvas.color);
        break;
    case 2:
        canvas.framebuffer->set_pixel(y, 63 - x, canvas.color);
        break;
    case 3:
        canvas.framebuffer->set_pixel(127 - y, x, canvas.color);
        break;
    default:
        canvas.framebuffer->set_pixel(x, y, canvas.color);
        break;
    }
}

void GuiService::fill_rect(CanvasObject& canvas, std::int32_t x, std::int32_t y, std::uint32_t w, std::uint32_t h, bool fill) {
    if(fill) {
        for(std::uint32_t yy = 0; yy < h; ++yy)
            for(std::uint32_t xx = 0; xx < w; ++xx)
                set_canvas_pixel(canvas, x + static_cast<std::int32_t>(xx), y + static_cast<std::int32_t>(yy));
    } else {
        for(std::uint32_t xx = 0; xx < w; ++xx) {
            set_canvas_pixel(canvas, x + static_cast<std::int32_t>(xx), y);
            set_canvas_pixel(canvas, x + static_cast<std::int32_t>(xx), y + static_cast<std::int32_t>(h) - 1);
        }
        for(std::uint32_t yy = 0; yy < h; ++yy) {
            set_canvas_pixel(canvas, x, y + static_cast<std::int32_t>(yy));
            set_canvas_pixel(canvas, x + static_cast<std::int32_t>(w) - 1, y + static_cast<std::int32_t>(yy));
        }
    }
}

void GuiService::draw_line(CanvasObject& canvas, std::int32_t x1, std::int32_t y1, std::int32_t x2, std::int32_t y2) {
    const std::int32_t dx = std::abs(x2 - x1);
    const std::int32_t sx = x1 < x2 ? 1 : -1;
    const std::int32_t dy = -std::abs(y2 - y1);
    const std::int32_t sy = y1 < y2 ? 1 : -1;
    std::int32_t error = dx + dy;
    while(true) {
        set_canvas_pixel(canvas, x1, y1);
        if(x1 == x2 && y1 == y2) break;
        const std::int32_t e2 = 2 * error;
        if(e2 >= dy) { error += dy; x1 += sx; }
        if(e2 <= dx) { error += dx; y1 += sy; }
    }
}

Result<void> GuiService::canvas_draw_dot(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1); if(!x) return Result<void>::failure(x.error());
    auto y = arg(invocation, 2); if(!y) return Result<void>::failure(y.error());
    set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value()), static_cast<std::int32_t>(y.value()));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_box(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x=arg(invocation,1); if(!x) return Result<void>::failure(x.error());
    auto y=arg(invocation,2); if(!y) return Result<void>::failure(y.error());
    auto w=arg(invocation,3); if(!w) return Result<void>::failure(w.error());
    auto h=arg(invocation,4); if(!h) return Result<void>::failure(h.error());
    fill_rect(*canvas.value(),static_cast<std::int32_t>(x.value()),static_cast<std::int32_t>(y.value()),w.value(),h.value(),true);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_frame(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x=arg(invocation,1); if(!x) return Result<void>::failure(x.error());
    auto y=arg(invocation,2); if(!y) return Result<void>::failure(y.error());
    auto w=arg(invocation,3); if(!w) return Result<void>::failure(w.error());
    auto h=arg(invocation,4); if(!h) return Result<void>::failure(h.error());
    fill_rect(*canvas.value(),static_cast<std::int32_t>(x.value()),static_cast<std::int32_t>(y.value()),w.value(),h.value(),false);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_rframe(ApiInvocation& invocation) {
    return canvas_draw_frame(invocation);
}

Result<void> GuiService::canvas_draw_line(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x1=arg(invocation,1); if(!x1) return Result<void>::failure(x1.error());
    auto y1=arg(invocation,2); if(!y1) return Result<void>::failure(y1.error());
    auto x2=arg(invocation,3); if(!x2) return Result<void>::failure(x2.error());
    auto y2=arg(invocation,4); if(!y2) return Result<void>::failure(y2.error());
    draw_line(*canvas.value(),static_cast<std::int32_t>(x1.value()),static_cast<std::int32_t>(y1.value()),static_cast<std::int32_t>(x2.value()),static_cast<std::int32_t>(y2.value()));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::draw_glyph(CanvasObject& canvas, std::int32_t x, std::int32_t y, char c) {
    const u8g2::Font font = resolve_font(canvas.font);
    font.draw_glyph(x, y, static_cast<std::uint8_t>(c), [&](std::int32_t px, std::int32_t py) {
        set_canvas_pixel(canvas, px, py);
    });
}

u8g2::Font GuiService::active_font(const CanvasObject& canvas) const {
    // Firmware keeps a single current font pointer: a guest-supplied u8g2
    // font fully replaces the builtin until canvas_set_font is called again.
    if(!canvas.custom_font_bytes.empty()) {
        u8g2::Font custom(std::span<const std::uint8_t>(
            canvas.custom_font_bytes.data(), canvas.custom_font_bytes.size()));
        if(custom.valid()) return custom;
    }
    return resolve_font(canvas.font);
}

void GuiService::draw_text(CanvasObject& canvas, std::int32_t x, std::int32_t baseline, const std::string& text) {
    const u8g2::Font font = active_font(canvas);
    font.draw_utf8(x, baseline, text, [&](std::int32_t px, std::int32_t py) {
        set_canvas_pixel(canvas, px, py);
    });
}

Result<void> GuiService::canvas_draw_str(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x=arg(invocation,1); if(!x) return Result<void>::failure(x.error());
    auto y=arg(invocation,2); if(!y) return Result<void>::failure(y.error());
    auto ptr=arg(invocation,3); if(!ptr) return Result<void>::failure(ptr.error());
    // A null/bad string pointer draws nothing rather than failing the run.
    auto text=ptr.value()!=0 ?
        read_guest_cstring(invocation.memory(),GuestPtr{ptr.value()}) :
        Result<std::string>::success(std::string{});
    if(!text) return Result<void>::failure(text.error());
    if(std::getenv("NARVAL_DEBUG_STR")) {
        fprintf(stderr, "[str] x=%d y=%d len=%zu \"%s\"\n",
            (int)x.value(), (int)y.value(), text.value().size(), text.value().c_str());
    }
    draw_text(*canvas.value(),static_cast<std::int32_t>(x.value()),static_cast<std::int32_t>(y.value()),text.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_str_aligned(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x=arg(invocation,1); if(!x) return Result<void>::failure(x.error());
    auto y=arg(invocation,2); if(!y) return Result<void>::failure(y.error());
    auto horizontal=arg(invocation,3); if(!horizontal) return Result<void>::failure(horizontal.error());
    auto vertical=arg(invocation,4); if(!vertical) return Result<void>::failure(vertical.error());
    auto ptr=arg(invocation,5); if(!ptr) return Result<void>::failure(ptr.error());
    auto text=ptr.value()!=0 ?
        read_guest_cstring(invocation.memory(),GuestPtr{ptr.value()}) :
        Result<std::string>::success(std::string{});
    if(!text) return Result<void>::failure(text.error());
    // Firmware canvas_draw_str_aligned: horizontal Right/Center shift by the
    // u8g2 string width, vertical Top/Center shift by the font reference
    // ascent; the pen y itself is always the glyph baseline.
    const u8g2::Font font = resolve_font(canvas.value()->font);
    std::int32_t xx=static_cast<std::int32_t>(x.value());
    std::int32_t baseline=static_cast<std::int32_t>(y.value());
    const std::int32_t width=font.utf8_width(text.value());
    if(horizontal.value()==1) xx-=width;
    else if(horizontal.value()==4) xx-=width/2;
    if(vertical.value()==2) baseline+=font.ascent();
    else if(vertical.value()==4) baseline+=font.ascent()/2;
    draw_text(*canvas.value(),xx,baseline,text.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}


namespace {

// Heatshrink decoder for firmware-compressed icon frames.
// Flipper SDK compresses icon bitmaps with window_sz2=8 and lookahead_sz2=4,
// bits packed MSB first; backreferences encode index then count, both biased by one.
class HeatshrinkDecoder {
public:
    HeatshrinkDecoder(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}

    // Canonical heatshrink semantics: backreferences index a circular window
    // of 2^window_sz2 bytes that starts zero-filled, not the produced output.
    // This is what allows streams to begin with a backreference (the zeros
    // case is literally how sparse bitmaps compress best), and overlapping
    // copies replicate through the window exactly like the firmware decoder.
    std::vector<std::uint8_t> decode(std::size_t expected_size) {
        std::vector<std::uint8_t> output;
        output.reserve(expected_size + 16);
        std::vector<std::uint8_t> window(window_size_, 0);
        std::uint32_t head_index = 0;
        const std::uint32_t mask = window_size_ - 1;
        auto emit = [&](std::uint8_t byte) {
            output.push_back(byte);
            window[head_index & mask] = byte;
            ++head_index;
        };
        while(output.size() < expected_size) {
            int tag = read_bit();
            if(tag < 0) break;
            if(tag == 1) {
                int literal = read_bits(8);
                if(literal < 0) break;
                emit(static_cast<std::uint8_t>(literal));
            } else {
                int index = read_bits(8);
                int count = read_bits(4);
                if(index < 0 || count < 0) break;
                const std::uint32_t neg_offset = static_cast<std::uint32_t>(index) + 1;
                std::uint32_t remaining = static_cast<std::uint32_t>(count) + 1;
                while(remaining-- > 0 && output.size() < expected_size) {
                    emit(window[(head_index - neg_offset) & mask]);
                }
            }
        }
        return output;
    }

private:
    int read_bit() {
        if(static_cast<std::size_t>(byte_pos_) >= size_) return -1;
        int bit = (data_[byte_pos_] >> (7 - bit_pos_)) & 1;
        ++bit_pos_;
        if(bit_pos_ == 8) {
            bit_pos_ = 0;
            ++byte_pos_;
        }
        return bit;
    }

    int read_bits(int count) {
        int value = 0;
        for(int i = 0; i < count; ++i) {
            int bit = read_bit();
            if(bit < 0) return -1;
            value = (value << 1) | bit;
        }
        return value;
    }

    static constexpr std::uint32_t window_size_ = 256;
    const std::uint8_t* data_;
    std::size_t size_;
    int byte_pos_ = 0;
    int bit_pos_ = 0;
};

} // namespace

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

std::optional<GuiService::DecodedIcon> GuiService::decode_icon_frame(
    GuestMemory& memory, std::uint32_t icon_ptr, std::uint32_t frame_index) {
    if(icon_ptr == 0) return std::nullopt;
    auto header = memory.read(GuestPtr{icon_ptr}, 12);
    if(!header) return std::nullopt;
    const auto& bytes = header.value();
    const std::uint32_t width = static_cast<std::uint8_t>(bytes[0]) |
        (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[1])) << 8u);
    const std::uint32_t height = static_cast<std::uint8_t>(bytes[2]) |
        (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[3])) << 8u);
    if(width == 0 || height == 0 || width > 128 || height > 64) return std::nullopt;
    const std::uint32_t frames_array =
        static_cast<std::uint8_t>(bytes[8]) |
        (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[9])) << 8u) |
        (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[10])) << 16u) |
        (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[11])) << 24u);
    if(frames_array == 0) return std::nullopt;
    auto frame_ptr = memory.read_u32(GuestPtr{frames_array + frame_index * 4u});
    if(!frame_ptr || frame_ptr.value() == 0) return std::nullopt;

    const std::size_t row_bytes = (width + 7u) / 8u;
    const std::size_t data_size = row_bytes * height;

    // Frame payload layout per firmware compress format: is_compressed byte,
    // reserved byte, little-endian compressed size, then the heatshrink
    // stream. Uncompressed frames carry the raw bitmap right after the flag.
    auto frame_header = memory.read(GuestPtr{frame_ptr.value()}, 4);
    if(!frame_header) return std::nullopt;
    const bool is_compressed = static_cast<std::uint8_t>(frame_header.value()[0]) != 0;

    DecodedIcon icon;
    icon.width = width;
    icon.height = height;
    if(is_compressed) {
        const std::uint32_t compressed_size =
            static_cast<std::uint8_t>(frame_header.value()[2]) |
            (static_cast<std::uint32_t>(static_cast<std::uint8_t>(frame_header.value()[3])) << 8u);
        auto stream = memory.read(GuestPtr{frame_ptr.value() + 4u}, compressed_size);
        if(!stream) return std::nullopt;
        std::vector<std::uint8_t> input;
        input.reserve(stream.value().size());
        for(auto byte : stream.value()) input.push_back(static_cast<std::uint8_t>(byte));
        if(std::getenv("NARVAL_DEBUG_ICON")) {
            fprintf(stderr, "[icon-in] n=%zu head:", input.size());
            for(std::size_t i = 0; i < input.size() && i < 10; ++i) fprintf(stderr, " %02x", input[i]);
            fprintf(stderr, "\n");
        }
        HeatshrinkDecoder decoder(input.data(), input.size());
        icon.bits = decoder.decode(data_size);
    } else {
        auto raw = memory.read(GuestPtr{frame_ptr.value() + 1u}, data_size);
        if(!raw) return std::nullopt;
        for(auto byte : raw.value()) icon.bits.push_back(static_cast<std::uint8_t>(byte));
    }
    return icon;
}

void GuiService::paint_icon(CanvasObject& canvas, std::int32_t base_x, std::int32_t base_y, const DecodedIcon& icon) {
    const std::size_t row_bytes = (icon.width + 7u) / 8u;
    for(std::uint32_t row = 0; row < icon.height; ++row) {
        for(std::uint32_t col = 0; col < icon.width; ++col) {
            const std::size_t byte_index = row * row_bytes + col / 8u;
            if(byte_index >= icon.bits.size()) return;
            if((icon.bits[byte_index] & (1u << (col % 8u))) != 0) {
                set_canvas_pixel(canvas, base_x + static_cast<std::int32_t>(col), base_y + static_cast<std::int32_t>(row));
            }
        }
    }
}

bool GuiService::draw_icon_frame(
    CanvasObject& canvas, GuestMemory& memory,
    std::int32_t base_x, std::int32_t base_y, std::uint32_t icon_ptr,
    std::uint32_t frame_index, IconFrameInfo* info_out) {
    if(info_out) *info_out = read_icon_info(memory, icon_ptr);
    auto icon = decode_icon_frame(memory, icon_ptr, frame_index);
    if(!icon) return false;
    paint_icon(canvas, base_x, base_y, *icon);
    return true;
}

Result<void> GuiService::canvas_draw_icon(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    if(!x) return Result<void>::failure(x.error());
    auto y = arg(invocation, 2);
    if(!y) return Result<void>::failure(y.error());
    auto icon_ptr = arg(invocation, 3);
    if(!icon_ptr) return Result<void>::failure(icon_ptr.error());
    if(icon_ptr.value() != 0) {
        draw_icon_frame(*canvas.value(), invocation.memory(),
            static_cast<std::int32_t>(x.value()), static_cast<std::int32_t>(y.value()),
            icon_ptr.value(), 0, nullptr);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::draw_circle_impl(CanvasObject& canvas, std::int32_t cx, std::int32_t cy, std::int32_t r, bool fill) {
    std::int32_t x = -r;
    std::int32_t y = 0;
    std::int32_t err = 2 - 2 * r;
    do {
        if(fill) {
            for(std::int32_t xx = cx + x; xx <= cx - x; ++xx) {
                set_canvas_pixel(canvas, xx, cy + y);
                set_canvas_pixel(canvas, xx, cy - y);
            }
        } else {
            set_canvas_pixel(canvas, cx - x, cy + y);
            set_canvas_pixel(canvas, cx + x, cy + y);
            set_canvas_pixel(canvas, cx - x, cy - y);
            set_canvas_pixel(canvas, cx + x, cy - y);
        }
        r = err;
        if(r <= y) err += ++y * 2 + 1;
        if(r > x || err > y) err += ++x * 2 + 1;
    } while(x < 0);
    if(!fill) {
        set_canvas_pixel(canvas, cx, cy + (cy - cy));
    }
}

Result<void> GuiService::canvas_clear(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    canvas.value()->framebuffer->clear();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

std::uint32_t GuiService::canvas_arg() {
    if(canvas_struct_.value == 0) {
        if(guest_canvas_buffer_.value == 0) {
            auto allocation = heap_->allocate(MonoFramebuffer::byte_size, 8);
            if(!allocation) return canvas_handle_;
            guest_canvas_buffer_ = allocation.value();
        }
        auto allocation = heap_->allocate(0x40, 8);
        if(!allocation) return canvas_handle_;
        canvas_struct_ = allocation.value();
        std::array<std::byte, 0x40> zero{};
        (void)heap_->memory().write(canvas_struct_, std::span<const std::byte>(zero));
        // Firmware layout: Canvas{u8g2_t fb; ...} — the u8g2 tile buffer
        // pointer lands at +0x34. Arduboy-family runtimes blit 0x400 bytes
        // straight through it without calling canvas_commit.
        auto ptr_bytes = std::array<std::byte, 4>{};
        std::memcpy(ptr_bytes.data(), &guest_canvas_buffer_.value, 4);
        (void)heap_->memory().write(
            GuestPtr{canvas_struct_.value + 0x34}, std::span<const std::byte>(ptr_bytes));
        guest_buffer_active_ = true;
    }
    return canvas_struct_.value;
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

Result<void> GuiService::canvas_commit(ApiInvocation& invocation) {
    if(canvas_struct_.value != 0 || guest_buffer_active_) {
        // Merge guest-side raw framebuffer writes (mirror or a swapped
        // canvas->fb buffer), then republish so the next frame starts from
        // a consistent mirror.
        merge_framebuffer_source(invocation.memory());
        sync_guest_canvas_buffer(invocation.memory(), true);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::direct_draw_acquire(ApiInvocation& invocation) {
    // Firmware hands the app the compositor's own canvas. Return the
    // materialized struct so firmware-internal consumers can read the u8g2
    // framebuffer pointer at +0x34 while canvas_* callers resolve it back to
    // the compositor canvas via canvas_from.
    direct_draw_handle_ = canvas_arg();
    invocation.set_result_u32(direct_draw_handle_);
    return Result<void>::success();
}

Result<void> GuiService::add_framebuffer_callback(ApiInvocation& invocation) {
    // gui_add_framebuffer_callback(Gui*, GuiCanvasFrameCallback cb,
    // void* context, int priority). Firmware invokes each registered
    // callback on the compositor canvas every frame — raw-blitting apps
    // (arduboy-family) do all rendering inside it.
    auto cb = arg(invocation, 1);
    auto ctx = arg(invocation, 2);
    if(cb && cb.value() != 0) {
        framebuffer_callbacks_.emplace_back(cb.value(), ctx ? ctx.value() : 0);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::remove_framebuffer_callback(ApiInvocation& invocation) {
    auto cb = arg(invocation, 1);
    if(cb) {
        std::erase_if(framebuffer_callbacks_,
            [cb](const auto& e) { return e.first == cb.value(); });
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::direct_draw_release(ApiInvocation& invocation) {
    if(direct_draw_handle_ != 0) {
        handles_->remove(direct_draw_handle_);
        direct_draw_handle_ = 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::accept_noop_void(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_width(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    const bool vertical = canvas.value()->orientation >= 2;
    invocation.set_result_u32(vertical ? MonoFramebuffer::height : MonoFramebuffer::width);
    return Result<void>::success();
}

Result<void> GuiService::canvas_height(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    const bool vertical = canvas.value()->orientation >= 2;
    invocation.set_result_u32(vertical ? MonoFramebuffer::width : MonoFramebuffer::height);
    return Result<void>::success();
}

Result<void> GuiService::canvas_current_font_height(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    std::uint32_t height = 8;
    if(canvas) {
        const u8g2::Font font = active_font(*canvas.value());
        height = font.max_char_height();
        // Firmware quirk: canvas_current_font_height adds one for the
        // haxrcorp secondary font (canvas.c).
        if(canvas.value()->font == 1) height += 1;
    }
    invocation.set_result_u32(height);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_circle(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = invocation.arg32(1);
    auto y = invocation.arg32(2);
    auto r = invocation.arg32(3);
    if(!x || !y || !r) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "canvas_draw_circle args"));
    draw_circle_impl(*canvas.value(), static_cast<std::int32_t>(x.value()),
        static_cast<std::int32_t>(y.value()), static_cast<std::int32_t>(r.value()), false);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_disc(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = invocation.arg32(1);
    auto y = invocation.arg32(2);
    auto r = invocation.arg32(3);
    if(!x || !y || !r) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "canvas_draw_disc args"));
    draw_circle_impl(*canvas.value(), static_cast<std::int32_t>(x.value()),
        static_cast<std::int32_t>(y.value()), static_cast<std::int32_t>(r.value()), true);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_rbox(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = invocation.arg32(1);
    auto y = invocation.arg32(2);
    auto w = invocation.arg32(3);
    auto h = invocation.arg32(4);
    auto r = invocation.arg32(5);
    if(!x || !y || !w || !h) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "canvas_draw_rbox args"));
    // Fill body; corner radius is approximated by inset discs.
    fill_rect(*canvas.value(), static_cast<std::int32_t>(x.value()), static_cast<std::int32_t>(y.value()),
        w.value(), h.value(), true);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

// Firmware canvas_draw_u8g2_bitmap: set bits draw in the current color;
// cleared bits draw in the inverse color unless bitmap_transparency is on.
void GuiService::draw_u8g2_bitmap(
    CanvasObject& canvas, std::int32_t x, std::int32_t y,
    std::uint32_t w, std::uint32_t h, const std::vector<std::uint8_t>& data) {
    const std::uint32_t stride = (w + 7u) / 8u;
    const std::uint32_t color = canvas.color;
    const std::uint32_t ncolor = color == 0 ? 1u : 0u;
    for(std::uint32_t yy = 0; yy < h; ++yy) {
        for(std::uint32_t xx = 0; xx < w; ++xx) {
            const std::uint32_t byte_index = yy * stride + xx / 8u;
            if(byte_index >= data.size()) return;
            const bool set = (data[byte_index] >> (xx % 8u)) & 1u;
            if(!set && canvas.bitmap_transparency != 0) continue;
            canvas.color = set ? color : ncolor;
            set_canvas_pixel(canvas,
                x + static_cast<std::int32_t>(xx),
                y + static_cast<std::int32_t>(yy));
        }
    }
    canvas.color = color;
}

Result<void> GuiService::canvas_draw_xbm(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = invocation.arg32(1);
    auto y = invocation.arg32(2);
    auto w = invocation.arg32(3);
    auto h = invocation.arg32(4);
    auto bits = invocation.arg32(5);
    if(!x || !y || !w || !h || !bits) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "canvas_draw_xbm args"));
    }
    if(std::getenv("NARVAL_DEBUG_XBM")) {
        fprintf(stderr, "[xbm] x=%u y=%u w=%u h=%u bits=%08x\n",
            x.value(), y.value(), w.value(), h.value(), bits.value());
    }
    const std::uint32_t stride = (w.value() + 7u) / 8u;
    const std::uint32_t byte_count = stride * h.value();
    auto data = invocation.memory().read(GuestPtr{bits.value()}, byte_count);
    if(!data) return Result<void>::failure(data.error());
    if(std::getenv("NARVAL_DEBUG_XBM")) {
        std::size_t ones = 0;
        for(auto b : data.value()) ones += __builtin_popcount(static_cast<unsigned char>(b));
        fprintf(stderr, "[xbm] data-ones=%zu/%u\n", ones, byte_count);
    }
    std::vector<std::uint8_t> bytes;
    bytes.reserve(data.value().size());
    for(auto b : data.value()) bytes.push_back(static_cast<std::uint8_t>(b));
    draw_u8g2_bitmap(*canvas.value(),
        static_cast<std::int32_t>(x.value()), static_cast<std::int32_t>(y.value()),
        w.value(), h.value(), bytes);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_bitmap(ApiInvocation& invocation) {
    // Firmware canvas_draw_bitmap: the bitmap_data argument is in the
    // compress-icon format — a flag byte, then either raw XBM bytes
    // (flag == 0) or a u16 stream size + heatshrink window=8/lookahead=4
    // stream. Decompress first, then blit like canvas_draw_xbm.
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = invocation.arg32(1);
    auto y = invocation.arg32(2);
    auto w = invocation.arg32(3);
    auto h = invocation.arg32(4);
    auto bits = invocation.arg32(5);
    if(!x || !y || !w || !h || !bits) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "canvas_draw_bitmap args"));
    }
    if(bits.value() == 0 || w.value() == 0 || h.value() == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    if(std::getenv("NARVAL_DEBUG_XBM")) {
        fprintf(stderr, "[bitmap] x=%u y=%u w=%u h=%u bits=%08x\n",
            x.value(), y.value(), w.value(), h.value(), bits.value());
    }
    auto header = invocation.memory().read(GuestPtr{bits.value()}, 4);
    if(!header) return Result<void>::failure(header.error());
    const bool is_compressed = static_cast<std::uint8_t>(header.value()[0]) != 0;

    const std::uint32_t stride = (w.value() + 7u) / 8u;
    const std::size_t raw_size = stride * h.value();
    std::vector<std::uint8_t> bytes;
    if(is_compressed) {
        const std::uint32_t stream_size =
            static_cast<std::uint8_t>(header.value()[2]) |
            (static_cast<std::uint32_t>(static_cast<std::uint8_t>(header.value()[3])) << 8u);
        auto stream = invocation.memory().read(GuestPtr{bits.value() + 4u}, stream_size);
        if(!stream) return Result<void>::failure(stream.error());
        std::vector<std::uint8_t> input;
        input.reserve(stream.value().size());
        for(auto b : stream.value()) input.push_back(static_cast<std::uint8_t>(b));
        HeatshrinkDecoder decoder(input.data(), input.size());
        bytes = decoder.decode(raw_size);
    } else {
        auto raw = invocation.memory().read(GuestPtr{bits.value() + 1u}, raw_size);
        if(!raw) return Result<void>::failure(raw.error());
        for(auto b : raw.value()) bytes.push_back(static_cast<std::uint8_t>(b));
    }
    if(std::getenv("NARVAL_DEBUG_XBM")) {
        std::size_t ones = 0;
        for(auto b : bytes) ones += __builtin_popcount(b);
        fprintf(stderr, "[bitmap] data-ones=%zu/%zu compressed=%d\n", ones, bytes.size(), is_compressed ? 1 : 0);
    }
    draw_u8g2_bitmap(*canvas.value(),
        static_cast<std::int32_t>(x.value()), static_cast<std::int32_t>(y.value()),
        w.value(), h.value(), bytes);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_get_font_params(ApiInvocation& invocation) {
    // CanvasFontParameters: {u8 leading_default, u8 leading_min, u8 height,
    // u8 descender}. Firmware returns a pointer callers read directly.
    auto font_enum = arg(invocation, 1);
    const std::uint32_t font_id = font_enum ? font_enum.value() : 0;
    auto it = font_params_ptrs_.find(font_id);
    if(it == font_params_ptrs_.end()) {
        auto allocation = heap_->allocate(4, 4);
        if(!allocation) {
            invocation.set_result_u32(0);
            return Result<void>::success();
        }
        const u8g2::Font font = resolve_font(font_id);
        const std::uint32_t height = static_cast<std::uint32_t>(std::max<std::int32_t>(font.max_char_height(), 1));
        const std::uint32_t descender = static_cast<std::uint32_t>(std::max<std::int32_t>(-font.descent(), 0));
        const std::array<std::byte, 4> body{
            static_cast<std::byte>(std::min<std::uint32_t>(height + 2, 0xff)),
            static_cast<std::byte>(std::min<std::uint32_t>(height, 0xff)),
            static_cast<std::byte>(std::min<std::uint32_t>(height, 0xff)),
            static_cast<std::byte>(std::min<std::uint32_t>(descender, 0xff))};
        (void)invocation.memory().write(allocation.value(), body);
        it = font_params_ptrs_.emplace(font_id, allocation.value().value).first;
    }
    invocation.set_result_u32(it->second);
    return Result<void>::success();
}

Result<void> GuiService::canvas_glyph_width(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    std::int32_t width = 0;
    if(canvas) {
        auto encoding = arg(invocation, 1);
        if(encoding) {
            width = resolve_font(canvas.value()->font).glyph_width(
                static_cast<std::uint16_t>(encoding.value()));
        }
    }
    invocation.set_result_u32(static_cast<std::uint32_t>(width));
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

Result<void> GuiService::dispatcher_view_port_draw_thunk(ApiInvocation& invocation) {
    // Firmware-internal view_dispatcher_draw_callback(canvas, context):
    // reached when a hooked viewport chains to the saved callback.
    auto context = arg(invocation, 1);
    if(context) {
        if(auto dispatcher = resolve_dispatcher(context.value())) {
            dispatch_current_view_draw(dispatcher);
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::dispatcher_view_port_input_thunk(ApiInvocation& invocation) {
    // Firmware-internal view_dispatcher_input_callback(event, context):
    // pushes the event through the normal dispatcher input path.
    auto event_ptr = arg(invocation, 0);
    auto context = arg(invocation, 1);
    if(event_ptr && context) {
        auto bytes = invocation.memory().read(GuestPtr{event_ptr.value()}, 8);
        if(bytes && bytes.value().size() >= 6) {
            if(auto dispatcher = resolve_dispatcher(context.value())) {
                const auto key = static_cast<InputKey>(
                    static_cast<std::uint8_t>(bytes.value()[4]));
                const auto type = static_cast<InputType>(
                    static_cast<std::uint8_t>(bytes.value()[5]));
                (void)handle_dispatcher_input(dispatcher, key, type, invocation.memory());
            }
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::pump_redraw(std::uint32_t current_tick) {
    auto dispatcher = active_dispatcher();
    if(view_holder_ && view_holder_->attached && (!dispatcher || !dispatcher->running) &&
       !modal_file_browser_ && !modal_dialog_message_ && work_queue_->empty()) {
        auto view = resolve_view(view_holder_->view_handle);
        if(view && view->draw_callback != 0 && view_holder_->dirty) {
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
    if(work_queue_->size() > 0) return;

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
    dispatch_current_view_draw(dispatcher);
    dispatcher->redraw_pending = false;
    // Anything drawn synchronously above (host widgets) is a completed frame.
    if(work_queue_->empty()) {
        published_frame_ = framebuffer_;
        has_published_frame_ = true;
    }
}

void GuiService::process_callback_results() {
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
            const auto [key, type, dispatcher_handle] = meta_it->second;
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

Result<void> GuiService::view_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(publish_view(std::make_shared<ViewObject>(), invocation));
    return Result<void>::success();
}

Result<void> GuiService::view_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = resolve_view(handle.value());
    if(view && view->model_ptr != 0) (void)heap_->free(GuestPtr{view->model_ptr});
    std::uint32_t real_handle = handle.value();
    if(view && view->guest_struct.value != 0) {
        auto it = view_ptr_map_.find(handle.value());
        if(it != view_ptr_map_.end()) real_handle = it->second;
        view_ptr_map_.erase(view->guest_struct.value);
        (void)heap_->free(view->guest_struct);
    }
    handles_->remove(real_handle);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_set_draw_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = resolve_view(handle.value());
    if(!view) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view handle"));
    auto callback = arg(invocation, 1);
    if(!callback) return Result<void>::failure(callback.error());
    view->draw_callback = callback.value();
    sync_view_struct(*view, invocation);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_set_input_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = resolve_view(handle.value());
    if(!view) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view handle"));
    auto callback = arg(invocation, 1);
    if(!callback) return Result<void>::failure(callback.error());
    view->input_callback = callback.value();
    sync_view_struct(*view, invocation);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_set_context(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = resolve_view(handle.value());
    if(!view) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view handle"));
    auto context = arg(invocation, 1);
    if(!context) return Result<void>::failure(context.error());
    view->context = context.value();
    sync_view_struct(*view, invocation);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_allocate_model(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = resolve_view(handle.value());
    if(!view) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view handle"));
    auto size = arg(invocation, 2);
    if(!size) return Result<void>::failure(size.error());
    if(view->model_ptr != 0) (void)heap_->free(GuestPtr{view->model_ptr});
    auto allocation = heap_->allocate(std::max<std::uint32_t>(size.value(), 1), 4);
    if(!allocation) return Result<void>::failure(allocation.error());
    view->model_ptr = allocation.value().value;
    view->model_size = size.value();
    if(auto type = arg(invocation, 1)) view->model_type = type.value();
    sync_view_struct(*view, invocation);
    std::vector<std::byte> zeroes(size.value(), std::byte{0});
    (void)invocation.memory().write(allocation.value(), zeroes);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_get_model(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = resolve_view(handle.value());
    if(!view) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view handle"));
    invocation.set_result_u32(view->model_ptr);
    return Result<void>::success();
}

Result<void> GuiService::view_commit_model(ApiInvocation& invocation) {
    if(auto dispatcher = active_dispatcher()) {
        dispatcher->redraw_pending = true;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_set_orientation(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = resolve_view(handle.value());
    if(!view) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view handle"));
    auto orientation = arg(invocation, 1);
    if(!orientation) return Result<void>::failure(orientation.error());
    view->orientation = orientation.value();
    sync_view_struct(*view, invocation);
    invocation.set_result_u32(0);
    return Result<void>::success();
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

Result<void> GuiService::view_dispatcher_alloc(ApiInvocation& invocation) {
    auto object = std::make_shared<ViewDispatcherObject>();
    const std::uint32_t handle = handles_->insert(object);
    // Firmware-internal apps dereference struct ViewDispatcher directly:
    //   +0x04 event_loop, +0x10 gui, +0x14 view_port
    // and struct ViewPort inside it (offsets verified against guest reads in
    // esubghz_chat: ldr [vp,#0x10] draw_cb, ldr [vp,#0x18] input_cb — matching
    // {gui,mutex,is_enabled,orientation:u32,...} packing):
    //   +0x10 draw_callback, +0x14 draw_ctx, +0x18 input_callback, +0x1c input_ctx
    // Structs are materialized in guest memory with synthetic-thunk callbacks
    // so a saved-and-chained callback lands back in host dispatch.
    auto dp = heap_->allocate(0x40, 4);
    auto vp = heap_->allocate(0x28, 4);
    auto gui = heap_->allocate(0x10, 4);
    if(!dp || !vp || !gui) {
        invocation.set_result_u32(handle);
        return Result<void>::success();
    }
    object->struct_ptr = dp.value().value;
    object->view_port_ptr = vp.value().value;
    dispatcher_ptr_map_[object->struct_ptr] = handle;
    dispatcher_view_port_map_[object->view_port_ptr] = handle;
    auto put = [&](std::uint32_t addr, std::uint32_t value) {
        const std::vector<std::byte> word{
            static_cast<std::byte>(value & 0xffu),
            static_cast<std::byte>((value >> 8u) & 0xffu),
            static_cast<std::byte>((value >> 16u) & 0xffu),
            static_cast<std::byte>((value >> 24u) & 0xffu)};
        (void)invocation.memory().write(GuestPtr{addr}, word);
    };
    put(object->struct_ptr + 0x10, gui.value().value);
    put(object->struct_ptr + 0x14, object->view_port_ptr);
    const std::uint32_t v = object->view_port_ptr;
    put(v + 0x00, gui.value().value);
    put(v + 0x08, 1); // is_enabled
    put(v + 0x10, dispatcher_draw_thunk_);
    put(v + 0x14, object->struct_ptr); // draw ctx = dispatcher
    put(v + 0x18, dispatcher_input_thunk_);
    put(v + 0x1c, object->struct_ptr); // input ctx = dispatcher
    invocation.set_result_u32(object->struct_ptr);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    const std::uint32_t value = handle.value();
    const std::uint32_t real_handle =
        dispatcher_ptr_map_.count(value) ? dispatcher_ptr_map_[value] : value;
    auto dispatcher = resolve_dispatcher(value);
    if(dispatcher) {
        dispatcher_ptr_map_.erase(dispatcher->struct_ptr);
        dispatcher_view_port_map_.erase(dispatcher->view_port_ptr);
        if(dispatcher->struct_ptr) (void)heap_->free(GuestPtr{dispatcher->struct_ptr});
        if(dispatcher->view_port_ptr) (void)heap_->free(GuestPtr{dispatcher->view_port_ptr});
    }
    if(attached_dispatcher_ == value || attached_dispatcher_ == real_handle) attached_dispatcher_ = 0;
    handles_->remove(real_handle);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_attach_to_gui(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    dispatcher->attached = true;
    attached_dispatcher_ = handle.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_add_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    auto view_id = arg(invocation, 1);
    auto view_handle = arg(invocation, 2);
    if(!view_id || !view_handle) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "add view args"));
    dispatcher->views[view_id.value()] = view_handle.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_remove_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    auto view_id = arg(invocation, 1);
    if(!view_id) return Result<void>::failure(view_id.error());
    dispatcher->views.erase(view_id.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_switch_to_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    auto view_id = arg(invocation, 1);
    if(!view_id) return Result<void>::failure(view_id.error());

    auto old_it = dispatcher->views.find(dispatcher->current_view);
    if(old_it != dispatcher->views.end() && dispatcher->current_view != view_id.value()) {
        auto old_view = resolve_view(old_it->second);
        if(old_view && old_view->exit_callback != 0) {
            GuestWorkItem work;
            work.function = GuestPtr{old_view->exit_callback};
            work.args = {old_view->context, 0, 0, 0};
            work.arg_count = 1;
            work.debug_name = "view-exit";
            work_queue_->push(std::move(work));
        }
    }

    dispatcher->current_view = view_id.value();
    dispatcher->redraw_pending = true;

    auto new_it = dispatcher->views.find(view_id.value());
    if(new_it != dispatcher->views.end()) {
        auto new_view = resolve_view(new_it->second);
        if(new_view && new_view->enter_callback != 0) {
            GuestWorkItem work;
            work.function = GuestPtr{new_view->enter_callback};
            work.args = {new_view->context, 0, 0, 0};
            work.arg_count = 1;
            work.debug_name = "view-enter";
            work_queue_->push(std::move(work));
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_run(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    dispatcher->running = true;
    dispatcher->redraw_pending = true;
    if(dispatcher->should_exit) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    WaitDescriptor wait;
    wait.reason = WaitReason::ViewDispatcherRun;
    wait.object_handle = handle.value();
    invocation.request_block(wait, 0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_stop(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    dispatcher->should_exit = true;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_set_event_callback_context(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    auto context = arg(invocation, 1);
    if(!context) return Result<void>::failure(context.error());
    dispatcher->event_context = context.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_set_navigation_event_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    auto callback = arg(invocation, 1);
    if(!callback) return Result<void>::failure(callback.error());
    dispatcher->navigation_callback = callback.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_set_custom_event_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    auto callback = arg(invocation, 1);
    if(!callback) return Result<void>::failure(callback.error());
    dispatcher->custom_callback = callback.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_set_input_event_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    auto callback = arg(invocation, 1);
    if(!callback) return Result<void>::failure(callback.error());
    dispatcher->input_callback = callback.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_send_custom_event(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    auto event = arg(invocation, 1);
    if(!event) return Result<void>::failure(event.error());
    if(dispatcher->custom_callback != 0) {
        GuestWorkItem item;
        item.function = GuestPtr{dispatcher->custom_callback};
        item.args = {dispatcher->event_context, event.value(), 0, 0};
        item.arg_count = 2;
        item.debug_name = "view-custom-event";
        work_queue_->push(std::move(item));
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}


Result<void> GuiService::canvas_string_width(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto ptr = arg(invocation, 1);
    if(!ptr) return Result<void>::failure(ptr.error());
    std::int32_t width = 0;
    if(ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!text) return Result<void>::failure(text.error());
        width = active_font(*canvas.value()).utf8_width(text.value());
    }
    invocation.set_result_u32(static_cast<std::uint32_t>(width));
    return Result<void>::success();
}


Result<void> GuiService::view_dispatcher_set_tick_event_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    auto callback = arg(invocation, 1);
    auto period = arg(invocation, 2);
    if(!period || !callback) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "tick args"));
    dispatcher->tick_period = period.value();
    dispatcher->tick_callback = callback.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}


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

void GuiService::fill_rect_rounded(CanvasObject& canvas, std::int32_t x, std::int32_t y, std::uint32_t w, std::uint32_t h, std::uint32_t radius) {
    for(std::uint32_t yy = 0; yy < h; ++yy) {
        for(std::uint32_t xx = 0; xx < w; ++xx) {
            // Clip the four corner quarter-squares outside the radius.
            bool inside = true;
            if(radius > 0) {
                const bool left = xx < radius, right = xx >= w - radius;
                const bool top = yy < radius, bottom = yy >= h - radius;
                if((left || right) && (top || bottom)) {
                    const std::uint32_t cx = left ? radius - 1 : w - radius;
                    const std::uint32_t cy = top ? radius - 1 : h - radius;
                    const std::int32_t dx = static_cast<std::int32_t>(xx) - static_cast<std::int32_t>(cx);
                    const std::int32_t dy = static_cast<std::int32_t>(yy) - static_cast<std::int32_t>(cy);
                    inside = dx * dx + dy * dy <= static_cast<std::int32_t>(radius * radius) - 1;
                }
            }
            if(inside) {
                set_canvas_pixel(canvas, x + static_cast<std::int32_t>(xx), y + static_cast<std::int32_t>(yy));
            }
        }
    }
}

void GuiService::draw_scrollbar(CanvasObject& canvas, std::uint32_t position, std::uint32_t count) {
    if(count <= 3) return;
    // firmware elements_scrollbar: 3px-wide bar inside a 1px frame at the
    // right screen edge, thumb height proportional to visible ratio.
    const std::int32_t bar_x = 125;
    const std::int32_t bar_height = 64;
    const std::uint32_t visible = 3;
    const std::int32_t thumb_height = std::max<std::int32_t>(4, bar_height * static_cast<std::int32_t>(visible) / static_cast<std::int32_t>(count));
    const std::int32_t max_top = bar_height - thumb_height;
    const std::int32_t thumb_top = count > 1
        ? max_top * static_cast<std::int32_t>(position) / static_cast<std::int32_t>(count - 1)
        : 0;
    for(std::int32_t yy = 0; yy < bar_height; ++yy) {
        set_canvas_pixel(canvas, bar_x, yy);
    }
    for(std::int32_t yy = thumb_top; yy < thumb_top + thumb_height; ++yy) {
        set_canvas_pixel(canvas, bar_x + 1, yy);
        set_canvas_pixel(canvas, bar_x + 2, yy);
    }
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

Result<void> GuiService::canvas_reset(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    canvas.value()->color = 1;
    canvas.value()->font = 0;
    canvas.value()->orientation = 0;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::icon_get_width(ApiInvocation& invocation) {
    auto icon_ptr = arg(invocation, 0);
    if(!icon_ptr) return Result<void>::failure(icon_ptr.error());
    const bool height = std::string(invocation.placement().name) == "icon_get_height";
    auto bytes = invocation.memory().read(GuestPtr{icon_ptr.value() + (height ? 2u : 0u)}, 2);
    std::uint32_t value = 0;
    if(bytes && bytes.value().size() == 2) {
        value = static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes.value()[0])) |
                (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes.value()[1])) << 8u);
    }
    invocation.set_result_u32(value);
    return Result<void>::success();
}

Result<void> GuiService::icon_get_frame_count(ApiInvocation& invocation) {
    auto icon_ptr = arg(invocation, 0);
    if(!icon_ptr) return Result<void>::failure(icon_ptr.error());
    std::uint32_t count = 0;
    auto byte = invocation.memory().read(GuestPtr{icon_ptr.value() + 4u}, 1);
    if(byte && !byte.value().empty()) count = static_cast<std::uint8_t>(byte.value()[0]);
    invocation.set_result_u32(count);
    return Result<void>::success();
}

Result<void> GuiService::icon_get_frame_data(ApiInvocation& invocation) {
    // Icon layout: u16 w, u16 h, u8 frame_count, u8 frame_rate, pad4,
    // const uint8_t* const* frames @+8. Firmware returns frames[frame]
    // raw — compress-format bytes that canvas_draw_bitmap decodes.
    auto icon_ptr = arg(invocation, 0);
    if(!icon_ptr) return Result<void>::failure(icon_ptr.error());
    auto frame = arg(invocation, 1);
    const std::uint32_t frame_index = frame ? frame.value() : 0;
    std::uint32_t data_ptr = 0;
    auto frames_array = invocation.memory().read_u32(GuestPtr{icon_ptr.value() + 8u});
    if(frames_array && frames_array.value() != 0) {
        auto entry = invocation.memory().read_u32(
            GuestPtr{frames_array.value() + frame_index * 4u});
        if(entry) data_ptr = entry.value();
    }
    invocation.set_result_u32(data_ptr);
    return Result<void>::success();
}

Result<void> GuiService::elements_string_fit_width(ApiInvocation& invocation) {
    // (canvas, FuriString*, width_px) — trims the string with an ellipsis
    // until it fits. String reads go through the FuriService reader/writer.
    auto string_handle = arg(invocation, 1);
    auto width = arg(invocation, 2);
    if(!string_handle || !width) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "fit width args"));
    }
    if(!string_reader_ || !string_writer_) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    std::string text = string_reader_(string_handle.value(), invocation.memory());
    CanvasObject canvas;
    canvas.color = 1;
    constexpr std::uint32_t char_width = 6;
    auto fits = [&](const std::string& s) {
        return s.size() * char_width <= width.value();
    };
    if(!fits(text)) {
        while(!text.empty() && !fits(text + "...")) text.pop_back();
        text += "...";
        (void)string_writer_(string_handle.value(), text, invocation.memory());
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

Result<void> GuiService::view_holder_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<ViewHolderObject>()));
    return Result<void>::success();
}

Result<void> GuiService::view_holder_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto holder = handles_->get<ViewHolderObject>(handle.value());
    if(holder && view_holder_ == holder) view_holder_.reset();
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_holder_set_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto view_handle = arg(invocation, 1);
    if(!handle || !view_handle) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "view holder args"));
    }
    auto holder = handles_->get<ViewHolderObject>(handle.value());
    if(!holder) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view holder"));
    holder->view_handle = view_handle.value();
    holder->dirty = true;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_holder_set_back_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    auto context = arg(invocation, 2);
    if(!handle) return Result<void>::failure(handle.error());
    auto holder = handles_->get<ViewHolderObject>(handle.value());
    if(holder) {
        holder->back_callback = callback ? callback.value() : 0;
        holder->back_context = context ? context.value() : 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_holder_attach_to_gui(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto holder = handles_->get<ViewHolderObject>(handle.value());
    if(!holder) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view holder"));
    holder->attached = true;
    holder->dirty = true;
    view_holder_ = holder;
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

Result<void> GuiService::view_dispatcher_get_event_loop(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    if(dispatcher->event_loop_handle == 0) {
        dispatcher->event_loop_handle = handles_->insert(std::make_shared<EmptyScreenObject>());
        if(dispatcher->struct_ptr) {
            const std::uint32_t v = dispatcher->event_loop_handle;
            const std::vector<std::byte> word{
                static_cast<std::byte>(v & 0xffu),
                static_cast<std::byte>((v >> 8u) & 0xffu),
                static_cast<std::byte>((v >> 16u) & 0xffu),
                static_cast<std::byte>((v >> 24u) & 0xffu)};
            (void)invocation.memory().write(GuestPtr{dispatcher->struct_ptr + 0x04}, word);
        }
    }
    invocation.set_result_u32(dispatcher->event_loop_handle);
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_get_current_scene(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto manager = handles_->get<SceneManagerObjectT>(handle.value());
    invocation.set_result_u32(
        manager && manager->current_scene != 0xffffffffu ? manager->current_scene : 0);
    return Result<void>::success();
}

Result<void> GuiService::elements_text_box(ApiInvocation& invocation) {
    // (canvas, x, y, w, h, halign, valign, text, strip_to_dots)
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto w = arg(invocation, 3);
    auto h = arg(invocation, 4);
    auto text_ptr = arg(invocation, 7);
    if(!x || !y || !w || !h || !text_ptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "text box args"));
    }
    std::string text;
    if(text_ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(read) text = std::move(read.value());
    }
    // Frame border like the firmware text box element.
    for(std::uint32_t xx = x.value(); xx < x.value() + w.value(); ++xx) {
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(xx), static_cast<std::int32_t>(y.value()));
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(xx),
            static_cast<std::int32_t>(y.value() + h.value()) - 1);
    }
    for(std::uint32_t yy = y.value(); yy < y.value() + h.value(); ++yy) {
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value()), static_cast<std::int32_t>(yy));
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value() + w.value()) - 1,
            static_cast<std::int32_t>(yy));
    }
    std::int32_t yy = static_cast<std::int32_t>(y.value()) + 10;
    const std::int32_t bottom = static_cast<std::int32_t>(y.value() + h.value()) - 2;
    const std::uint32_t max_chars = w.value() > 10 ? (w.value() - 8) / 6 : 1;
    std::string line;
    for(char c : text) {
        if(c == '\n' || line.size() >= max_chars) {
            if(yy > bottom) break;
            draw_text(*canvas.value(), static_cast<std::int32_t>(x.value()) + 4, yy, line);
            yy += 10;
            line.clear();
            if(c == '\n') continue;
        }
        if(c != '\n') line += c;
    }
    if(!line.empty() && yy <= bottom) {
        draw_text(*canvas.value(), static_cast<std::int32_t>(x.value()) + 4, yy, line);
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


void GuiService::set_guest_invoker(GuestInvoker* invoker) {
    invoker_ = invoker;
}

namespace {

Result<std::uint32_t> read_u32_array(GuestMemory& memory, std::uint32_t ptr, std::uint32_t count, std::vector<std::uint32_t>& out) {
    if(ptr == 0 || count == 0) return Result<std::uint32_t>::success(0);
    auto bytes = memory.read(GuestPtr{ptr}, count * 4);
    if(!bytes) return Result<std::uint32_t>::failure(bytes.error());
    for(std::uint32_t i = 0; i < count; ++i) {
        std::uint32_t value = 0;
        for(int b = 0; b < 4; ++b) {
            value |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes.value()[i * 4 + b])) << (b * 8);
        }
        out.push_back(value);
    }
    return Result<std::uint32_t>::success(0);
}

} // namespace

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

Result<void> GuiService::scene_manager_alloc(ApiInvocation& invocation) {
    auto handlers_ptr = arg(invocation, 0);
    auto context = arg(invocation, 1);
    if(!handlers_ptr || !context) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "scene manager alloc args"));

    auto header = invocation.memory().read(GuestPtr{handlers_ptr.value()}, 16);
    if(!header) return Result<void>::failure(header.error());
    auto read32 = [&](std::size_t offset) {
        std::uint32_t value = 0;
        for(int b = 0; b < 4; ++b) {
            value |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(header.value()[offset + b])) << (b * 8);
        }
        return value;
    };
    const std::uint32_t scene_count = read32(12);
    if(scene_count == 0 || scene_count > 256) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "implausible scene count"));
    }

    auto manager = std::make_shared<SceneManagerObjectT>();
    manager->context = context.value();
    auto enter_read = read_u32_array(invocation.memory(), read32(0), scene_count, manager->on_enter);
    if(!enter_read) return Result<void>::failure(enter_read.error());
    auto event_read = read_u32_array(invocation.memory(), read32(4), scene_count, manager->on_event);
    if(!event_read) return Result<void>::failure(event_read.error());
    auto exit_read = read_u32_array(invocation.memory(), read32(8), scene_count, manager->on_exit);
    if(!exit_read) return Result<void>::failure(exit_read.error());

    invocation.set_result_u32(handles_->insert(manager));
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_next_scene(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto scene = arg(invocation, 1);
    if(!handle || !scene) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "next scene args"));
    auto manager = handles_->get<SceneManagerObjectT>(handle.value());
    if(!manager) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid scene manager"));
    if(scene.value() >= manager->on_enter.size()) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    if(manager->current_scene != 0xffffffffu) {
        manager->scene_stack.push_back(manager->current_scene);
    }
    manager->current_scene = scene.value();
    if(invoker_ && manager->on_enter[scene.value()] != 0) {
        (void)invoker_->invoke_sync(manager->on_enter[scene.value()], {manager->context, 0, 0, 0}, 1);
    }
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_previous_scene(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto manager = handles_->get<SceneManagerObjectT>(handle.value());
    if(!manager) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid scene manager"));
    if(manager->scene_stack.empty()) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    if(manager->current_scene < manager->on_exit.size() && invoker_ && manager->on_exit[manager->current_scene] != 0) {
        (void)invoker_->invoke_sync(manager->on_exit[manager->current_scene], {manager->context, 0, 0, 0}, 1);
    }
    manager->current_scene = manager->scene_stack.back();
    manager->scene_stack.pop_back();
    if(invoker_ && manager->current_scene < manager->on_enter.size() && manager->on_enter[manager->current_scene] != 0) {
        (void)invoker_->invoke_sync(manager->on_enter[manager->current_scene], {manager->context, 0, 0, 0}, 1);
    }
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_handle_custom_event(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto event = arg(invocation, 1);
    if(!handle || !event) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "custom event args"));
    auto manager = handles_->get<SceneManagerObjectT>(handle.value());
    if(!manager) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid scene manager"));
    auto consumed = invoke_scene_event(manager, 0, event.value());
    invocation.set_result_u32(consumed.value_or(false) ? 1 : 0);
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_handle_back_event(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto manager = handles_->get<SceneManagerObjectT>(handle.value());
    if(!manager) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid scene manager"));
    auto consumed = invoke_scene_event(manager, 1, 0);
    if(consumed.value_or(false)) {
        invocation.set_result_u32(1);
        return Result<void>::success();
    }
    // Unconsumed back pops the scene stack; nothing left means exit.
    if(!manager->scene_stack.empty()) {
        if(manager->current_scene < manager->on_exit.size() && invoker_ && manager->on_exit[manager->current_scene] != 0) {
            (void)invoker_->invoke_sync(manager->on_exit[manager->current_scene], {manager->context, 0, 0, 0}, 1);
        }
        manager->current_scene = manager->scene_stack.back();
        manager->scene_stack.pop_back();
        if(invoker_ && manager->current_scene < manager->on_enter.size() && manager->on_enter[manager->current_scene] != 0) {
            (void)invoker_->invoke_sync(manager->on_enter[manager->current_scene], {manager->context, 0, 0, 0}, 1);
        }
        invocation.set_result_u32(1);
    } else {
        invocation.set_result_u32(0);
    }
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_handle_tick_event(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto manager = handles_->get<SceneManagerObjectT>(handle.value());
    if(!manager) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid scene manager"));
    (void)invoke_scene_event(manager, 2, 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_set_scene_state(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto scene = arg(invocation, 1);
    auto state = arg(invocation, 2);
    if(!handle || !scene || !state) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "set state args"));
    auto manager = handles_->get<SceneManagerObjectT>(handle.value());
    if(!manager) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid scene manager"));
    manager->scene_states[scene.value()] = state.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_get_scene_state(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto scene = arg(invocation, 1);
    if(!handle || !scene) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "get state args"));
    auto manager = handles_->get<SceneManagerObjectT>(handle.value());
    if(!manager) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid scene manager"));
    const auto it = manager->scene_states.find(scene.value());
    invocation.set_result_u32(it == manager->scene_states.end() ? 0 : it->second);
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_has_previous_scene(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto manager = handles_->get<SceneManagerObjectT>(handle.value());
    if(!manager) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid scene manager"));
    invocation.set_result_u32(manager->scene_stack.empty() ? 0 : 1);
    return Result<void>::success();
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

Result<void> GuiService::canvas_set_bitmap_mode(ApiInvocation& invocation) {
    // u8g2_SetBitmapMode(1) = transparent: cleared bitmap bits are skipped
    // instead of erasing in the inverse color.
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto alpha = arg(invocation, 1);
    if(!alpha) return Result<void>::failure(alpha.error());
    canvas.value()->bitmap_transparency = alpha.value() != 0 ? 1u : 0u;
    invocation.set_result_u32(0);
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


Result<void> GuiService::scene_manager_search_and_switch_to_previous_scene(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto scene = arg(invocation, 1);
    if(!handle || !scene) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "search args"));
    auto manager = handles_->get<SceneManagerObjectT>(handle.value());
    if(!manager) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid scene manager"));

    auto position = std::find(manager->scene_stack.begin(), manager->scene_stack.end(), scene.value());
    if(position == manager->scene_stack.end()) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    if(manager->current_scene < manager->on_exit.size() && invoker_ && manager->on_exit[manager->current_scene] != 0) {
        (void)invoker_->invoke_sync(manager->on_exit[manager->current_scene], {manager->context, 0, 0, 0}, 1);
    }
    while(!manager->scene_stack.empty() && manager->scene_stack.back() != scene.value()) {
        const std::uint32_t dropped = manager->scene_stack.back();
        manager->scene_stack.pop_back();
        if(dropped < manager->on_exit.size() && invoker_ && manager->on_exit[dropped] != 0) {
            (void)invoker_->invoke_sync(manager->on_exit[dropped], {manager->context, 0, 0, 0}, 1);
        }
    }
    if(!manager->scene_stack.empty()) manager->scene_stack.pop_back();
    manager->current_scene = scene.value();
    if(invoker_ && scene.value() < manager->on_enter.size() && manager->on_enter[scene.value()] != 0) {
        (void)invoker_->invoke_sync(manager->on_enter[scene.value()], {manager->context, 0, 0, 0}, 1);
    }
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> GuiService::scene_manager_stop(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}


Result<void> GuiService::view_set_previous_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    if(!handle || !callback) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "previous args"));
    if(auto view = resolve_view(handle.value())) {
        view->previous_callback = callback.value();
        sync_view_struct(*view, invocation);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_set_custom_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    if(!handle || !callback) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "custom args"));
    if(auto view = resolve_view(handle.value())) {
        view->custom_callback = callback.value();
        sync_view_struct(*view, invocation);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_set_update_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    auto context = arg(invocation, 2);
    if(!handle || !callback) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "update args"));
    if(auto view = resolve_view(handle.value())) {
        view->update_callback = callback.value();
        view->update_callback_context = context ? context.value() : 0;
        sync_view_struct(*view, invocation);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}


void GuiService::set_directory_lister(DirectoryLister lister) {
    directory_lister_ = std::move(lister);
}

void GuiService::set_string_writer(StringWriter writer) {
    string_writer_ = std::move(writer);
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


namespace {

Result<void> draw_button_element(ApiInvocation& invocation, int alignment) {
    auto canvas_handle = invocation.arg32(0);
    auto text_ptr = invocation.arg32(1);
    if(!canvas_handle || !text_ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "button args"));
    std::string text;
    if(text_ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(read) text = std::move(read.value());
    }
    (void)canvas_handle;
    (void)alignment;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace

Result<void> GuiService::elements_button_center(ApiInvocation& invocation) {
    return draw_button_element(invocation, 2);
}

Result<void> GuiService::elements_button_left(ApiInvocation& invocation) {
    return draw_button_element(invocation, 0);
}

Result<void> GuiService::elements_button_right(ApiInvocation& invocation) {
    return draw_button_element(invocation, 1);
}

Result<void> GuiService::view_set_enter_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    if(!handle || !callback) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "enter args"));
    auto view = resolve_view(handle.value());
    if(view) {
        view->enter_callback = callback.value();
        sync_view_struct(*view, invocation);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_set_exit_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    if(!handle || !callback) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "exit args"));
    auto view = resolve_view(handle.value());
    if(view) {
        view->exit_callback = callback.value();
        sync_view_struct(*view, invocation);
    }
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

void GuiService::draw_text_box_host(TextBoxObjectT& box) {
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.orientation = 0;
    std::string remaining = box.text;
    std::int32_t y = 2;
    while(!remaining.empty() && y < 62) {
        const std::size_t per_line = 21;
        std::string line = remaining.substr(0, per_line);
        remaining = remaining.size() > per_line ? remaining.substr(per_line) : "";
        draw_text(canvas, 2, y, line);
        y += 10;
    }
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
    if(box) box->text.clear();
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
    if(ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(text) box->text = std::move(text.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::text_box_set_font(ApiInvocation& invocation) {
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

Result<void> GuiService::text_box_set_focus(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_invert_color(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_glyph(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

namespace {

constexpr std::int32_t elements_font_height = 8;
constexpr std::int32_t elements_char_width = 6;
constexpr std::int32_t elements_canvas_width = 128;
constexpr std::int32_t elements_canvas_height = 64;

std::vector<std::string> elements_wrap_lines(
    const std::string& text,
    std::int32_t x,
    std::uint32_t horizontal) {
    std::int32_t available = elements_canvas_width - x;
    if(horizontal == 4) {
        available = std::min(x, elements_canvas_width - x) * 2;
    } else if(horizontal == 1) {
        available = x;
    }
    if(available < elements_char_width) available = elements_canvas_width;
    const std::size_t max_chars = static_cast<std::size_t>(available / elements_char_width);

    std::vector<std::string> lines;
    std::string current;
    for(char c : text) {
        if(c == '\n') {
            lines.push_back(current);
            current.clear();
            continue;
        }
        current += c;
        if(current.size() >= max_chars) {
            lines.push_back(current);
            current.clear();
        }
    }
    if(!current.empty()) lines.push_back(current);
    return lines;
}

} // namespace

void GuiService::draw_aligned_line(
    CanvasObject& canvas,
    std::int32_t x,
    std::int32_t y,
    std::uint32_t horizontal,
    std::uint32_t vertical,
    const std::string& text) {
    std::int32_t xx = x;
    std::int32_t baseline = y;
    const std::int32_t width = static_cast<std::int32_t>(text.size() * 6);
    if(horizontal == 1) xx -= width;
    else if(horizontal == 4) xx -= width / 2;
    if(vertical == 2) baseline += 8;
    else if(vertical == 4) baseline -= 4;
    draw_text(canvas, xx, baseline, text);
}

Result<void> GuiService::elements_multiline_text_aligned(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    if(!x) return Result<void>::failure(x.error());
    auto y = arg(invocation, 2);
    if(!y) return Result<void>::failure(y.error());
    auto horizontal = arg(invocation, 3);
    if(!horizontal) return Result<void>::failure(horizontal.error());
    auto vertical = arg(invocation, 4);
    if(!vertical) return Result<void>::failure(vertical.error());
    auto ptr = arg(invocation, 5);
    if(!ptr) return Result<void>::failure(ptr.error());
    auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
    if(!text) return Result<void>::failure(text.error());
    if(text.value().empty()) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }

    auto lines = elements_wrap_lines(text.value(), static_cast<std::int32_t>(x.value()), horizontal.value());
    std::int32_t yy = static_cast<std::int32_t>(y.value());
    const std::int32_t count = static_cast<std::int32_t>(lines.size());
    if(vertical.value() == 3) {
        yy -= elements_font_height * (count - 1);
    } else if(vertical.value() == 4) {
        yy -= (elements_font_height * (count - 1)) / 2;
    }

    for(const auto& line : lines) {
        draw_aligned_line(
            *canvas.value(),
            static_cast<std::int32_t>(x.value()),
            yy,
            horizontal.value(),
            vertical.value(),
            line);
        yy += elements_font_height;
        if(yy > elements_canvas_height) break;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_multiline_text(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    if(!x) return Result<void>::failure(x.error());
    auto y = arg(invocation, 2);
    if(!y) return Result<void>::failure(y.error());
    auto ptr = arg(invocation, 3);
    if(!ptr) return Result<void>::failure(ptr.error());
    auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
    if(!text) return Result<void>::failure(text.error());

    std::int32_t yy = static_cast<std::int32_t>(y.value());
    std::string current;
    auto flush = [&]() {
        draw_text(*canvas.value(), static_cast<std::int32_t>(x.value()), yy, current);
        yy += elements_font_height;
        current.clear();
    };
    for(char c : text.value()) {
        if(c == '\n') {
            flush();
        } else {
            current += c;
        }
    }
    if(!current.empty()) flush();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_slightly_rounded_box(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto w = arg(invocation, 3);
    auto h = arg(invocation, 4);
    if(!x || !y || !w || !h) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "box args"));
    }
    fill_rect(
        *canvas.value(),
        static_cast<std::int32_t>(x.value()),
        static_cast<std::int32_t>(y.value()),
        w.value(),
        h.value(),
        true);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_slightly_rounded_frame(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto w = arg(invocation, 3);
    auto h = arg(invocation, 4);
    if(!x || !y || !w || !h) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "frame args"));
    }
    fill_rect(
        *canvas.value(),
        static_cast<std::int32_t>(x.value()),
        static_cast<std::int32_t>(y.value()),
        w.value(),
        h.value(),
        false);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_scrollbar_pos(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_scrollbar(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto pos = arg(invocation, 1);
    auto total = arg(invocation, 2);
    if(!pos || !total || total.value() == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    draw_scrollbar(*canvas.value(), pos.value(), total.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_frame(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto w = arg(invocation, 3);
    auto h = arg(invocation, 4);
    if(!x || !y || !w || !h) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "frame args"));
    // elements_frame: 2px-thick rounded frame.
    for(std::uint32_t i = 0; i < 2; ++i) {
        fill_rect_rounded(*canvas.value(),
            static_cast<std::int32_t>(x.value()) + static_cast<std::int32_t>(i),
            static_cast<std::int32_t>(y.value()) + static_cast<std::int32_t>(i),
            w.value() - i * 2, 1, 0);
        fill_rect_rounded(*canvas.value(),
            static_cast<std::int32_t>(x.value()) + static_cast<std::int32_t>(i),
            static_cast<std::int32_t>(y.value() + h.value()) - 1 - static_cast<std::int32_t>(i),
            w.value() - i * 2, 1, 0);
        for(std::uint32_t yy = 0; yy < h.value() - i * 2; ++yy) {
            set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value()) + static_cast<std::int32_t>(i),
                static_cast<std::int32_t>(y.value()) + static_cast<std::int32_t>(i + yy));
            set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value() + w.value()) - 1 - static_cast<std::int32_t>(i),
                static_cast<std::int32_t>(y.value()) + static_cast<std::int32_t>(i + yy));
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_progress_bar(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto width = arg(invocation, 3);
    auto progress_bits = arg(invocation, 4);
    if(!x || !y || !width) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "progress args"));
    }
    const float progress = std::bit_cast<float>(invocation.cpu().s[0]);
    (void)progress_bits;
    const std::uint32_t w = width.value();
    const std::uint32_t fill = static_cast<std::uint32_t>(
        progress * static_cast<float>(w) / 100.f + 0.5f);
    // Firmware look: rounded track with inner progress fill.
    for(std::uint32_t xx = 0; xx < w; ++xx) {
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value() + xx), static_cast<std::int32_t>(y.value()));
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value() + xx), static_cast<std::int32_t>(y.value() + 8));
    }
    for(std::uint32_t yy = 0; yy < 9; ++yy) {
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value()), static_cast<std::int32_t>(y.value() + yy));
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value() + w) - 1, static_cast<std::int32_t>(y.value() + yy));
    }
    for(std::uint32_t xx = 1; xx + 1 < w && xx <= fill; ++xx) {
        for(std::uint32_t yy = 1; yy < 8; ++yy) {
            set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value() + xx), static_cast<std::int32_t>(y.value() + yy));
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_progress_bar_with_text(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto width = arg(invocation, 3);
    // progress arrives in s0 (hard-float); text is the first stack argument.
    auto text_ptr = arg(invocation, 4);
    if(!x || !y || !width || !text_ptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "progress+text args"));
    }
    const std::uint32_t label_h = 9;
    if(text_ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(text) {
            canvas.value()->font = 1;
            draw_aligned_line(*canvas.value(),
                static_cast<std::int32_t>(x.value()) + static_cast<std::int32_t>(width.value()) / 2,
                static_cast<std::int32_t>(y.value()) + 8, 4 /*AlignCenter*/, 3 /*AlignBottom*/, text.value());
        }
    }
    // Draw the bar below the label.
    auto local = *canvas.value();
    const float progress = std::bit_cast<float>(invocation.cpu().s[0]);
    const std::uint32_t w = width.value();
    const std::uint32_t fill = static_cast<std::uint32_t>(progress * static_cast<float>(w) / 100.f + 0.5f);
    for(std::uint32_t xx = 0; xx < w; ++xx) {
        set_canvas_pixel(local, static_cast<std::int32_t>(x.value() + xx), static_cast<std::int32_t>(y.value()) + static_cast<std::int32_t>(label_h));
        set_canvas_pixel(local, static_cast<std::int32_t>(x.value() + xx), static_cast<std::int32_t>(y.value() + label_h + 8));
    }
    for(std::uint32_t xx = 1; xx + 1 < w && xx <= fill; ++xx) {
        for(std::uint32_t yy = 1; yy < 8; ++yy) {
            set_canvas_pixel(local, static_cast<std::int32_t>(x.value() + xx), static_cast<std::int32_t>(y.value() + label_h + yy));
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_bubble(ApiInvocation& invocation) {
    // Rounded bubble frame; firmware draws a 3px-rounded box.
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto w = arg(invocation, 3);
    auto h = arg(invocation, 4);
    if(!x || !y || !w || !h) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "bubble args"));
    // Frame outline (hollow rounded rect).
    for(std::uint32_t xx = 0; xx < w.value(); ++xx) {
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value() + xx), static_cast<std::int32_t>(y.value()));
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value() + xx), static_cast<std::int32_t>(y.value() + h.value()) - 1);
    }
    for(std::uint32_t yy = 0; yy < h.value(); ++yy) {
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value()), static_cast<std::int32_t>(y.value() + yy));
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value() + w.value()) - 1, static_cast<std::int32_t>(y.value() + yy));
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_bubble_str(ApiInvocation& invocation) {
    // Bubble + centered string inside.
    auto bubble = elements_bubble(invocation);
    if(!bubble) return bubble;
    auto canvas = canvas_from(invocation);
    auto w = arg(invocation, 3);
    auto h = arg(invocation, 4);
    auto text_ptr = arg(invocation, 5);
    if(canvas && w && h && text_ptr && text_ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(text) {
            canvas.value()->font = 1;
            draw_aligned_line(*canvas.value(),
                static_cast<std::int32_t>(arg(invocation, 1).value()) + static_cast<std::int32_t>(w.value()) / 2,
                static_cast<std::int32_t>(arg(invocation, 2).value()) + static_cast<std::int32_t>(h.value()) / 2 + 4,
                4 /*AlignCenter*/, 3 /*AlignBottom*/, text.value());
        }
    }
    return Result<void>::success();
}

Result<void> GuiService::elements_scrollable_text_line(ApiInvocation& invocation) {
    // (canvas, x, y, width, FuriString* string, size_t scroll)
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto width = arg(invocation, 3);
    auto string_handle = arg(invocation, 4);
    auto scroll = arg(invocation, 5);
    if(!x || !y || !width || !string_handle || !scroll) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "scrollable line args"));
    }
    if(string_reader_ && string_handle.value() != 0) {
        const std::string full = string_reader_(string_handle.value(), invocation.memory());
        // Firmware clips to width and rotates by scroll when the line overflows.
        const std::uint32_t max_chars = width.value() / 6;
        std::string shown = full;
        if(shown.size() > max_chars && scroll.value() < shown.size()) {
            shown = shown.substr(scroll.value());
        }
        if(shown.size() > max_chars) shown.resize(max_chars);
        canvas.value()->font = 1;
        const bool centered =
            std::string(invocation.placement().name) == "elements_scrollable_text_line_centered";
        draw_aligned_line(*canvas.value(),
            centered ? static_cast<std::int32_t>(x.value() + width.value() / 2)
                     : static_cast<std::int32_t>(x.value()),
            static_cast<std::int32_t>(y.value()),
            centered ? 4u : 0u, 0u, shown);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::sync_guest_canvas_buffer(GuestMemory& memory, bool to_guest) {
    if(guest_canvas_buffer_.value == 0) {
        auto allocation = heap_->allocate(MonoFramebuffer::byte_size, 8);
        if(!allocation) return;
        guest_canvas_buffer_ = allocation.value();
    }
    auto& host = framebuffer_.bytes_mut();
    if(to_guest) {
        (void)memory.write(guest_canvas_buffer_,
            std::span<const std::byte>(framebuffer_.bytes().data(), MonoFramebuffer::byte_size));
        guest_fb_baseline_.assign(host.begin(), host.end());
    } else {
        // Diff-merge, never blind-copy: the guest mirror only covers bytes the
        // guest itself touched since the last publish. A full memcpy would
        // erase host-side canvas_* drawing with stale mirror bytes.
        if(guest_fb_baseline_.empty()) return;
        auto raw = memory.read(guest_canvas_buffer_, MonoFramebuffer::byte_size);
        if(!raw || raw.value().size() < MonoFramebuffer::byte_size) return;
        const auto& mirror = raw.value();
        if(std::getenv("NARVAL_TRACE_MERGE")) {
            std::size_t ones = 0, diffs = 0;
            for(std::size_t i = 0; i < MonoFramebuffer::byte_size; ++i) {
                ones += __builtin_popcount(static_cast<unsigned char>(mirror[i]));
                if(mirror[i] != guest_fb_baseline_[i]) ++diffs;
            }
            fprintf(stderr, "[merge] mirror-ones=%zu diff-bytes=%zu\n", ones, diffs);
        }
        for(std::size_t i = 0; i < MonoFramebuffer::byte_size; ++i) {
            if(mirror[i] != guest_fb_baseline_[i]) host[i] = mirror[i];
        }
        guest_fb_baseline_.assign(host.begin(), host.end());
    }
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

Result<void> GuiService::canvas_get_buffer(ApiInvocation& invocation) {
    if(guest_canvas_buffer_.value == 0) {
        auto allocation = heap_->allocate(MonoFramebuffer::byte_size, 8);
        if(!allocation) return Result<void>::failure(allocation.error());
        guest_canvas_buffer_ = allocation.value();
    }
    guest_buffer_active_ = true;
    sync_guest_canvas_buffer(invocation.memory(), true);
    invocation.set_result_u32(guest_canvas_buffer_.value);
    return Result<void>::success();
}

Result<void> GuiService::canvas_get_buffer_size(ApiInvocation& invocation) {
    invocation.set_result_u32(MonoFramebuffer::byte_size);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_icon_animation(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto handle = arg(invocation, 3);
    if(!x || !y || !handle) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "icon animation args"));
    auto animation = handles_->get<IconAnimationObject>(handle.value());
    if(!animation) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    IconFrameInfo info;
    draw_icon_frame(*canvas.value(), invocation.memory(),
        static_cast<std::int32_t>(x.value()), static_cast<std::int32_t>(y.value()),
        animation->icon_ptr, animation->current_frame, &info);
    if(animation->running && info.frame_count > 1) {
        // Firmware advances on the gui tick; draw-driven advancement is close
        // enough at redraw rate and keeps apps alive that never run timers.
        animation->current_frame = (animation->current_frame + 1) % info.frame_count;
        if(animation->current_frame == 0 && animation->update_callback != 0) {
            GuestWorkItem work;
            work.function = GuestPtr{animation->update_callback};
            work.args = {handle.value(), animation->context, 0, 0};
            work.arg_count = 2;
            work.debug_name = "icon-animation-cycle";
            work_queue_->push(std::move(work));
        }
    }
    invocation.set_result_u32(0);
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

void GuiService::draw_menu_host(MenuObject& menu) {
    // Firmware menu (icon_menu): rows of [icon][label], 21px pitch, rounded
    // selection box, scrollbar on the right edge.
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.font = 1;
    canvas.orientation = 0;

    constexpr std::int32_t row_height = 21;
    const std::uint32_t items_on_screen = 3;
    for(std::uint32_t position = 0; position < menu.items.size(); ++position) {
        if(position < menu.window_position) continue;
        const std::uint32_t row = position - menu.window_position;
        if(row >= items_on_screen) break;
        const std::int32_t row_top = 1 + static_cast<std::int32_t>(row) * row_height;
        const auto& item = menu.items[position];
        const bool selected = position == menu.selected;
        if(selected) {
            fill_rect_rounded(canvas, 1, row_top, 123, row_height - 1, 3);
            canvas.color = 0;
        }
        if(item.icon.width != 0) {
            const std::int32_t icon_y = row_top +
                (row_height - static_cast<std::int32_t>(item.icon.height)) / 2;
            paint_icon(canvas, 4, icon_y, item.icon);
        }
        draw_text(canvas, 34, row_top + row_height - 7, item.label);
        canvas.color = 1;
    }
    draw_scrollbar(canvas, menu.selected, static_cast<std::uint32_t>(menu.items.size()));
}

bool GuiService::handle_menu_input_host(MenuObject& menu, InputKey key, InputType type) {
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

bool GuiService::handle_view_stack_key(ViewStackObject& stack, InputKey key, InputType type) {
    if(stack.views.empty()) return false;
    auto view = resolve_view(stack.views.back());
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
        item.debug_name = "view-stack-input";
        item.result = std::make_shared<CallbackResult>();
        item.args[2] = static_cast<std::uint32_t>(key);
        item.args[3] = static_cast<std::uint32_t>(type);
        input_result_meta_[item.result.get()] = {key, type, attached_dispatcher_};
        pending_input_results_.push_back(item.result);
        work_queue_->push(std::move(item));
        return true;
    }
    // No input handler on the top view: Back pops the stack; an empty stack
    // falls through to the dispatcher navigation path.
    if(key == InputKey::Back && (type == InputType::Short || type == InputType::Long)) {
        stack.views.pop_back();
        if(stack.views.empty()) {
            if(auto dispatcher = active_dispatcher()) emit_back_navigation(dispatcher);
        }
        return true;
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

Result<void> GuiService::icon_animation_alloc(ApiInvocation& invocation) {
    auto icon_ptr = arg(invocation, 0);
    if(!icon_ptr) return Result<void>::failure(icon_ptr.error());
    auto animation = std::make_shared<IconAnimationObject>();
    animation->icon_ptr = icon_ptr.value();
    invocation.set_result_u32(handles_->insert(animation));
    return Result<void>::success();
}

Result<void> GuiService::icon_animation_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::icon_animation_set_update_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    auto context = arg(invocation, 2);
    if(!handle || !callback || !context) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "icon animation args"));
    }
    auto animation = handles_->get<IconAnimationObject>(handle.value());
    if(!animation) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid icon animation"));
    animation->update_callback = callback.value();
    animation->context = context.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::icon_animation_get_width(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto animation = handles_->get<IconAnimationObject>(handle.value());
    invocation.set_result_u32(animation ? read_icon_info(invocation.memory(), animation->icon_ptr).width : 0);
    return Result<void>::success();
}

Result<void> GuiService::icon_animation_get_height(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto animation = handles_->get<IconAnimationObject>(handle.value());
    invocation.set_result_u32(animation ? read_icon_info(invocation.memory(), animation->icon_ptr).height : 0);
    return Result<void>::success();
}

Result<void> GuiService::icon_animation_start(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto animation = handles_->get<IconAnimationObject>(handle.value());
    if(animation) {
        animation->running = true;
        animation->current_frame = 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::icon_animation_stop(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto animation = handles_->get<IconAnimationObject>(handle.value());
    if(animation) {
        animation->running = false;
        animation->current_frame = 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::icon_animation_is_last_frame(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto animation = handles_->get<IconAnimationObject>(handle.value());
    const auto info = animation ? read_icon_info(invocation.memory(), animation->icon_ptr) : IconFrameInfo{};
    invocation.set_result_u32(
        animation && animation->current_frame + 1 >= info.frame_count ? 1u : 0u);
    return Result<void>::success();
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

Result<void> GuiService::canvas_set_custom_u8g2_font(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto font_ptr = arg(invocation, 1);
    if(!font_ptr) return Result<void>::failure(font_ptr.error());
    if(font_ptr.value() == 0) {
        canvas.value()->custom_font_bytes.clear();
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    // The u8g2 font blob has no length prefix — copy in page chunks and stop
    // at the first unmapped boundary, keeping what read cleanly. Glyph data
    // past the blob end is never addressed because lookups walk the encoding
    // tables inside the blob itself.
    std::vector<std::uint8_t> bytes;
    constexpr std::size_t kChunk = 512;
    constexpr std::size_t kCap = 64 * 1024;
    for(std::size_t offset = 0; offset < kCap; offset += kChunk) {
        auto read = invocation.memory().read(
            GuestPtr{font_ptr.value() + static_cast<std::uint32_t>(offset)}, kChunk);
        if(!read) break;
        for(std::byte b : read.value()) bytes.push_back(static_cast<std::uint8_t>(b));
    }
    u8g2::Font probe(std::span<const std::uint8_t>(bytes.data(), bytes.size()));
    if(bytes.size() >= 23 && probe.valid()) {
        canvas.value()->custom_font_bytes = std::move(bytes);
    } else {
        canvas.value()->custom_font_bytes.clear();
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_set_font_direction(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto dir = arg(invocation, 1);
    if(!dir) return Result<void>::failure(dir.error());
    canvas.value()->font_direction = dir.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_triangle(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto base = arg(invocation, 3);
    auto height = arg(invocation, 4);
    auto dir = arg(invocation, 5);
    if(!x || !y || !base || !height || !dir) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "triangle args"));
    }
    // Isoceles triangle: base centered perpendicular to the direction axis at
    // (x, y), apex at distance height pointing along the direction. Filled by
    // scanline interpolation between the two sloped edges.
    const std::int32_t cx = static_cast<std::int32_t>(x.value());
    const std::int32_t cy = static_cast<std::int32_t>(y.value());
    const std::int32_t half = static_cast<std::int32_t>(base.value()) / 2;
    const std::int32_t h = static_cast<std::int32_t>(height.value());
    if(h == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const bool horizontal_axis = dir.value() == 0 || dir.value() == 2;
    const int sign = (dir.value() == 0 || dir.value() == 1) ? 1 : -1;
    for(std::int32_t step = 0; step < h; ++step) {
        // Width of the triangle cross-section at this distance from the base:
        // full base at step 0 tapering to a point at the apex.
        const std::int32_t span = half * (h - step) / h;
        for(std::int32_t w = -span; w <= span; ++w) {
            if(horizontal_axis) {
                set_canvas_pixel(*canvas.value(), cx + sign * step, cy + w);
            } else {
                set_canvas_pixel(*canvas.value(), cx + w, cy + sign * step);
            }
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_icon_ex(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto icon_ptr = arg(invocation, 3);
    auto rotation = arg(invocation, 4);
    if(!x || !y || !icon_ptr || !rotation) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "icon ex args"));
    }
    if(icon_ptr.value() != 0) {
        auto icon = decode_icon_frame(invocation.memory(), icon_ptr.value(), 0);
        if(icon) {
            // Rotation remaps pixel coordinates around the origin corner:
            // 90/270 swap the bounding box axes, matching firmware icon.c.
            const std::size_t row_bytes = (icon->width + 7u) / 8u;
            for(std::uint32_t row = 0; row < icon->height; ++row) {
                for(std::uint32_t col = 0; col < icon->width; ++col) {
                    const std::size_t byte_index = row * row_bytes + col / 8u;
                    if(byte_index >= icon->bits.size()) break;
                    if((icon->bits[byte_index] & (1u << (col % 8u))) == 0) continue;
                    const std::int32_t bx = static_cast<std::int32_t>(x.value());
                    const std::int32_t by = static_cast<std::int32_t>(y.value());
                    const std::int32_t c = static_cast<std::int32_t>(col);
                    const std::int32_t r = static_cast<std::int32_t>(row);
                    const std::int32_t w = static_cast<std::int32_t>(icon->width);
                    const std::int32_t h = static_cast<std::int32_t>(icon->height);
                    std::int32_t px = bx + c, py = by + r;
                    switch(rotation.value()) {
                    case 1: px = bx + (h - 1 - r); py = by + c; break;
                    case 2: px = bx + (w - 1 - c); py = by + (h - 1 - r); break;
                    case 3: px = bx + r; py = by + (w - 1 - c); break;
                    default: break;
                    }
                    set_canvas_pixel(*canvas.value(), px, py);
                }
            }
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
