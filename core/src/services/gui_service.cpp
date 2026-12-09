#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <narval/services/gui_service.h>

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
        {"view_dispatcher_set_tick_event_callback", &GuiService::view_dispatcher_set_tick_event_callback},
        {"canvas_draw_icon", &GuiService::canvas_draw_icon},
        {"canvas_clear", &GuiService::canvas_clear},
        {"canvas_commit", &GuiService::canvas_commit},
        {"gui_direct_draw_acquire", &GuiService::direct_draw_acquire},
        {"gui_direct_draw_release", &GuiService::direct_draw_release},
        {"gui_add_framebuffer_callback", &GuiService::accept_noop_void},
        {"gui_remove_framebuffer_callback", &GuiService::accept_noop_void},
        {"canvas_width", &GuiService::canvas_width},
        {"canvas_height", &GuiService::canvas_height},
        {"canvas_current_font_height", &GuiService::canvas_current_font_height},
        {"canvas_draw_circle", &GuiService::canvas_draw_circle},
        {"canvas_draw_disc", &GuiService::canvas_draw_disc},
        {"canvas_draw_rbox", &GuiService::canvas_draw_rbox},
        {"canvas_draw_xbm", &GuiService::canvas_draw_xbm},
        {"canvas_glyph_width", &GuiService::canvas_glyph_width},
        {"canvas_string_width", &GuiService::canvas_string_width},
    };
    for(const auto& [name, method] : handlers) {
        auto registered = dispatcher.register_handler(name, [this, method](ApiInvocation& invocation) {
            return (this->*method)(invocation);
        });
        if(!registered) return registered;
    }
    return Result<void>::success();
}

MonoFramebuffer& GuiService::framebuffer() { return framebuffer_; }
const MonoFramebuffer& GuiService::framebuffer() const { return framebuffer_; }

Result<std::shared_ptr<GuiService::CanvasObject>> GuiService::canvas_from(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<std::shared_ptr<CanvasObject>>::failure(handle.error());
    auto canvas = handles_->get<CanvasObject>(handle.value());
    if(canvas == nullptr) {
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
    auto view_port = view_port_from(invocation, 0);
    if(!view_port) return Result<void>::failure(view_port.error());
    auto callback = arg(invocation, 1);
    if(!callback) return Result<void>::failure(callback.error());
    auto context = arg(invocation, 2);
    if(!context) return Result<void>::failure(context.error());
    view_port.value()->draw_callback = callback.value();
    view_port.value()->draw_context = context.value();
    // Applications frequently attach the viewport before installing the draw
    // callback, and the firmware gui thread repaints continuously once
    // anything requests it; without a nudge here the first frame only appears
    // after the app's first explicit update, which timer-driven apps may
    // defer arbitrarily long.
    enqueue_view_port_draw(view_port.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_port_input_callback_set(ApiInvocation& invocation) {
    auto view_port = view_port_from(invocation, 0);
    if(!view_port) return Result<void>::failure(view_port.error());
    auto callback = arg(invocation, 1);
    if(!callback) return Result<void>::failure(callback.error());
    auto context = arg(invocation, 2);
    if(!context) return Result<void>::failure(context.error());
    view_port.value()->input_callback = callback.value();
    view_port.value()->input_context = context.value();
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    active_input_viewport_ = handle.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<bool> GuiService::inject_input(InputKey key, InputType type, GuestMemory& memory) {
    if(modal_file_browser_ && !active_dispatcher()) {
        handle_file_browser_key(*modal_file_browser_, key, type, memory);
        return Result<bool>::success(true);
    }
    if(auto dispatcher = active_dispatcher()) {
        auto view_it = dispatcher->views.find(dispatcher->current_view);
        if(view_it != dispatcher->views.end()) {
            auto view = handles_->get<ViewObject>(view_it->second);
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

void GuiService::enqueue_view_port_draw(const std::shared_ptr<ViewPortObject>& view_port) {
    if(!view_port->enabled || view_port->draw_callback == 0) return;
    if(!work_queue_->empty()) return;
    const std::uint32_t orientation = view_port->orientation;
    GuestWorkItem item;
    item.function = GuestPtr{view_port->draw_callback};
    item.args = {canvas_handle_, view_port->draw_context, 0, 0};
    item.arg_count = 2;
    item.debug_name = "view-port-draw";
    item.prepare = [this, orientation]() {
        framebuffer_.clear();
        if(auto canvas = handles_->get<CanvasObject>(canvas_handle_)) {
            canvas->orientation = orientation;
        }
    };
    work_queue_->push(std::move(item));
}

Result<void> GuiService::view_port_update(ApiInvocation& invocation) {
    auto view_port = view_port_from(invocation, 0);
    if(!view_port) return Result<void>::failure(view_port.error());
    enqueue_view_port_draw(view_port.value());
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
        enqueue_view_port_draw(view_port.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::gui_remove_view_port(ApiInvocation& invocation) {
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

void GuiService::draw_text(CanvasObject& canvas, std::int32_t x, std::int32_t baseline, const std::string& text) {
    const u8g2::Font font = resolve_font(canvas.font);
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
    auto text=read_guest_cstring(invocation.memory(),GuestPtr{ptr.value()});
    if(!text) return Result<void>::failure(text.error());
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
    auto text=read_guest_cstring(invocation.memory(),GuestPtr{ptr.value()});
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

Result<void> GuiService::canvas_draw_icon(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    if(!x) return Result<void>::failure(x.error());
    auto y = arg(invocation, 2);
    if(!y) return Result<void>::failure(y.error());
    auto icon_ptr = arg(invocation, 3);
    if(!icon_ptr) return Result<void>::failure(icon_ptr.error());
    if(icon_ptr.value() == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }

    auto& memory = invocation.memory();
    auto header = memory.read(GuestPtr{icon_ptr.value()}, 12);
    if(!header) return Result<void>::failure(header.error());
    const auto& bytes = header.value();
    const std::uint32_t width = static_cast<std::uint8_t>(bytes[0]) |
        (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[1])) << 8u);
    const std::uint32_t height = static_cast<std::uint8_t>(bytes[2]) |
        (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[3])) << 8u);
    if(width == 0 || height == 0 || width > 128 || height > 64) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const std::uint32_t frames_array =
        static_cast<std::uint8_t>(bytes[8]) |
        (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[9])) << 8u) |
        (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[10])) << 16u) |
        (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[11])) << 24u);
    if(frames_array == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto frame_ptr = memory.read_u32(GuestPtr{frames_array});
    if(!frame_ptr || frame_ptr.value() == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }

    const std::size_t row_bytes = (width + 7u) / 8u;
    const std::size_t data_size = row_bytes * height;

    // Frame payload layout per firmware compress format: is_compressed byte,
    // reserved byte, little-endian compressed size, then the heatshrink
    // stream. Uncompressed frames carry the raw bitmap right after the flag.
    auto frame_header = memory.read(GuestPtr{frame_ptr.value()}, 4);
    if(!frame_header) return Result<void>::failure(frame_header.error());
    const bool is_compressed = static_cast<std::uint8_t>(frame_header.value()[0]) != 0;

    std::uint32_t debug_compressed_size = 0;
    std::vector<std::uint8_t> bitmap;
    if(is_compressed) {
        const std::uint32_t compressed_size =
            static_cast<std::uint8_t>(frame_header.value()[2]) |
            (static_cast<std::uint32_t>(static_cast<std::uint8_t>(frame_header.value()[3])) << 8u);
        debug_compressed_size = compressed_size;
        auto stream = memory.read(GuestPtr{frame_ptr.value() + 4u}, compressed_size);
        if(!stream) return Result<void>::failure(stream.error());
        std::vector<std::uint8_t> input;
        input.reserve(stream.value().size());
        for(auto byte : stream.value()) input.push_back(static_cast<std::uint8_t>(byte));
        if(std::getenv("NARVAL_DEBUG_ICON")) {
            fprintf(stderr, "[icon-in] n=%zu head:", input.size());
            for(std::size_t i = 0; i < input.size() && i < 10; ++i) fprintf(stderr, " %02x", input[i]);
            fprintf(stderr, "\n");
        }
        HeatshrinkDecoder decoder(input.data(), input.size());
        bitmap = decoder.decode(data_size);
    } else {
        auto raw = memory.read(GuestPtr{frame_ptr.value() + 1u}, data_size);
        if(!raw) return Result<void>::failure(raw.error());
        for(auto byte : raw.value()) bitmap.push_back(static_cast<std::uint8_t>(byte));
    }
    if(std::getenv("NARVAL_DEBUG_ICON")) {
        fprintf(stderr, "[icon-debug] %ux%u compressed=%d bits=%zu csize=%u first:", width, height, is_compressed ? 1 : 0, bitmap.size(), debug_compressed_size);
        for(std::size_t i = 0; i < bitmap.size() && i < 12; ++i) fprintf(stderr, " %02x", bitmap[i]);
        fprintf(stderr, "\n");
    }
    const std::vector<std::uint8_t>* bits = &bitmap;

    const std::int32_t base_x = static_cast<std::int32_t>(x.value());
    const std::int32_t base_y = static_cast<std::int32_t>(y.value());
    for(std::uint32_t row = 0; row < height; ++row) {
        for(std::uint32_t col = 0; col < width; ++col) {
            const std::size_t byte_index = row * row_bytes + col / 8u;
            if(byte_index >= bits->size()) break;
            const auto byte = (*bits)[byte_index];
            if((byte & (1u << (col % 8u))) != 0) {
                set_canvas_pixel(*canvas.value(), base_x + static_cast<std::int32_t>(col), base_y + static_cast<std::int32_t>(row));
            }
        }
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

Result<void> GuiService::canvas_commit(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::direct_draw_acquire(ApiInvocation& invocation) {
    // Firmware hands the app the compositor's own canvas; narval's model is
    // single-app, so a fresh canvas bound to the compositor framebuffer is
    // the same object in practice. Arduboy ports draw through it raw.
    auto canvas = std::make_shared<CanvasObject>();
    canvas->framebuffer = &framebuffer_;
    canvas->color = 1;
    const std::uint32_t handle = handles_->insert(canvas);
    direct_draw_handle_ = handle;
    invocation.set_result_u32(handle);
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
        const u8g2::Font font = resolve_font(canvas.value()->font);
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
    const std::uint32_t stride = (w.value() + 7u) / 8u;
    const std::uint32_t byte_count = stride * h.value();
    auto data = invocation.memory().read(GuestPtr{bits.value()}, byte_count);
    if(!data) return Result<void>::failure(data.error());
    for(std::uint32_t yy = 0; yy < h.value(); ++yy) {
        for(std::uint32_t xx = 0; xx < w.value(); ++xx) {
            const std::uint32_t byte_index = yy * stride + xx / 8u;
            if(byte_index >= data.value().size()) break;
            const bool set = (static_cast<std::uint8_t>(data.value()[byte_index]) >> (xx % 8u)) & 1u;
            if(set) {
                set_canvas_pixel(*canvas.value(),
                    static_cast<std::int32_t>(x.value()) + static_cast<std::int32_t>(xx),
                    static_cast<std::int32_t>(y.value()) + static_cast<std::int32_t>(yy));
            }
        }
    }
    invocation.set_result_u32(0);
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
    auto dispatcher = handles_->get<ViewDispatcherObject>(attached_dispatcher_);
    if(dispatcher == nullptr || !dispatcher->attached) return nullptr;
    return dispatcher;
}

void GuiService::push_active_view_draw() {
    auto dispatcher = active_dispatcher();
    if(!dispatcher) return;
    auto view_it = dispatcher->views.find(dispatcher->current_view);
    if(view_it == dispatcher->views.end()) return;
    auto view = handles_->get<ViewObject>(view_it->second);
    if(!view || view->draw_callback == 0) return;
    if(!work_queue_->empty()) return;

    const std::uint32_t orientation = view->orientation;
    GuestWorkItem item;
    item.function = GuestPtr{view->draw_callback};
    item.args = {canvas_handle_, view->model_ptr, 0, 0};
    item.arg_count = 2;
    item.debug_name = "view-draw";
    item.prepare = [this, orientation]() {
        framebuffer_.clear();
        if(auto canvas = handles_->get<CanvasObject>(canvas_handle_)) {
            canvas->orientation = orientation;
        }
    };
    work_queue_->push(std::move(item));
}

void GuiService::pump_redraw(std::uint32_t current_tick) {
    auto dispatcher = active_dispatcher();
    if((!dispatcher || !dispatcher->running) && modal_file_browser_) {
        framebuffer_.clear();
        draw_file_browser_host(*modal_file_browser_);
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

    auto view_it = dispatcher->views.find(dispatcher->current_view);
    if(view_it != dispatcher->views.end()) {
        auto view = handles_->get<ViewObject>(view_it->second);
        if(view && view->host_widget_kind == 9) {
            draw_loading_host();
            dispatcher->redraw_pending = false;
            return;
        }
        if(view && view->host_widget_kind == 8) {
            auto dialog = handles_->get<DialogExObject>(view->host_widget_handle);
            if(dialog) {
                draw_dialog_ex_host(*dialog);
                dispatcher->redraw_pending = false;
                return;
            }
        }
        if(view && view->host_widget_kind == 7) {
            auto box = handles_->get<TextBoxObjectT>(view->host_widget_handle);
            if(box) {
                draw_text_box_host(*box);
                dispatcher->redraw_pending = false;
                return;
            }
        }
        if(view && view->host_widget_kind == 6) {
            auto popup = handles_->get<PopupObject>(view->host_widget_handle);
            if(popup) {
                draw_popup_host(*popup);
                dispatcher->redraw_pending = false;
                return;
            }
        }
        if(view && view->host_widget_kind == 5) {
            auto browser = handles_->get<FileBrowserObject>(view->host_widget_handle);
            if(browser) {
                draw_file_browser_host(*browser);
                dispatcher->redraw_pending = false;
                return;
            }
        }
        if(view && view->host_widget_kind == 4) {
            auto input = handles_->get<TextInputObject>(view->host_widget_handle);
            if(input) {
                draw_text_input_host(*input);
                dispatcher->redraw_pending = false;
                return;
            }
        }
        if(view && view->host_widget_kind == 3) {
            auto list = handles_->get<VariableItemListObject>(view->host_widget_handle);
            if(list) {
                draw_variable_item_list_host(*list);
                dispatcher->redraw_pending = false;
                return;
            }
        }
        if(view && view->host_widget_kind == 2) {
            auto widget = handles_->get<WidgetObject>(view->host_widget_handle);
            if(widget) {
                draw_widget_host(*widget);
                dispatcher->redraw_pending = false;
                return;
            }
        }
        if(view && view->host_widget_kind == 1) {
            auto submenu = handles_->get<SubmenuObject>(view->host_widget_handle);
            if(submenu) {
                draw_submenu_host(*submenu);
                dispatcher->redraw_pending = false;
                return;
            }
        }
    }

    push_active_view_draw();
    dispatcher->redraw_pending = false;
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
            auto dispatcher = handles_->get<ViewDispatcherObject>(dispatcher_handle);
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
            auto dispatcher = handles_->get<ViewDispatcherObject>(meta_it->second);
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
    if(wait.reason != WaitReason::ViewDispatcherRun) return std::nullopt;
    auto dispatcher = handles_->get<ViewDispatcherObject>(wait.object_handle);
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
    invocation.set_result_u32(handles_->insert(std::make_shared<ViewObject>()));
    return Result<void>::success();
}

Result<void> GuiService::view_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = handles_->get<ViewObject>(handle.value());
    if(view && view->model_ptr != 0) (void)heap_->free(GuestPtr{view->model_ptr});
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_set_draw_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = handles_->get<ViewObject>(handle.value());
    if(!view) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view handle"));
    auto callback = arg(invocation, 1);
    if(!callback) return Result<void>::failure(callback.error());
    view->draw_callback = callback.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_set_input_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = handles_->get<ViewObject>(handle.value());
    if(!view) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view handle"));
    auto callback = arg(invocation, 1);
    if(!callback) return Result<void>::failure(callback.error());
    view->input_callback = callback.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_set_context(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = handles_->get<ViewObject>(handle.value());
    if(!view) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view handle"));
    auto context = arg(invocation, 1);
    if(!context) return Result<void>::failure(context.error());
    view->context = context.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_allocate_model(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = handles_->get<ViewObject>(handle.value());
    if(!view) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view handle"));
    auto size = arg(invocation, 2);
    if(!size) return Result<void>::failure(size.error());
    if(view->model_ptr != 0) (void)heap_->free(GuestPtr{view->model_ptr});
    auto allocation = heap_->allocate(std::max<std::uint32_t>(size.value(), 1), 4);
    if(!allocation) return Result<void>::failure(allocation.error());
    view->model_ptr = allocation.value().value;
    view->model_size = size.value();
    std::vector<std::byte> zeroes(size.value(), std::byte{0});
    (void)invocation.memory().write(allocation.value(), zeroes);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_get_model(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = handles_->get<ViewObject>(handle.value());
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
    auto view = handles_->get<ViewObject>(handle.value());
    if(!view) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view handle"));
    auto orientation = arg(invocation, 1);
    if(!orientation) return Result<void>::failure(orientation.error());
    view->orientation = orientation.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<ViewDispatcherObject>()));
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    if(attached_dispatcher_ == handle.value()) attached_dispatcher_ = 0;
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_attach_to_gui(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = handles_->get<ViewDispatcherObject>(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    dispatcher->attached = true;
    attached_dispatcher_ = handle.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_add_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = handles_->get<ViewDispatcherObject>(handle.value());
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
    auto dispatcher = handles_->get<ViewDispatcherObject>(handle.value());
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
    auto dispatcher = handles_->get<ViewDispatcherObject>(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    auto view_id = arg(invocation, 1);
    if(!view_id) return Result<void>::failure(view_id.error());

    auto old_it = dispatcher->views.find(dispatcher->current_view);
    if(old_it != dispatcher->views.end() && dispatcher->current_view != view_id.value()) {
        auto old_view = handles_->get<ViewObject>(old_it->second);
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
        auto new_view = handles_->get<ViewObject>(new_it->second);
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
    auto dispatcher = handles_->get<ViewDispatcherObject>(handle.value());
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
    auto dispatcher = handles_->get<ViewDispatcherObject>(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    dispatcher->should_exit = true;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_set_event_callback_context(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = handles_->get<ViewDispatcherObject>(handle.value());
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
    auto dispatcher = handles_->get<ViewDispatcherObject>(handle.value());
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
    auto dispatcher = handles_->get<ViewDispatcherObject>(handle.value());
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
    auto dispatcher = handles_->get<ViewDispatcherObject>(handle.value());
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
    auto dispatcher = handles_->get<ViewDispatcherObject>(handle.value());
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
        width = resolve_font(canvas.value()->font).utf8_width(text.value());
    }
    invocation.set_result_u32(static_cast<std::uint32_t>(width));
    return Result<void>::success();
}


Result<void> GuiService::view_dispatcher_set_tick_event_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = handles_->get<ViewDispatcherObject>(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    auto period = arg(invocation, 1);
    auto callback = arg(invocation, 2);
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
    if(key == InputKey::Ok) {
        const auto& item = submenu.items[submenu.selected];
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
    return false;
}

Result<void> GuiService::submenu_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<SubmenuObject>()));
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
    auto submenu = handles_->get<SubmenuObject>(handle.value());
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

Result<void> GuiService::submenu_get_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto submenu = handles_->get<SubmenuObject>(handle.value());
    if(!submenu) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid submenu handle"));

    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = handle.value();
    view->host_widget_kind = 1;
    invocation.set_result_u32(handles_->insert(view));
    return Result<void>::success();
}

Result<void> GuiService::submenu_reset(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto submenu = handles_->get<SubmenuObject>(handle.value());
    if(!submenu) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid submenu handle"));
    submenu->items.clear();
    submenu->selected = 0;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::submenu_set_header(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto submenu = handles_->get<SubmenuObject>(handle.value());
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
    auto submenu = handles_->get<SubmenuObject>(handle.value());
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
        GuestWorkItem work;
        work.function = GuestPtr{element.callback};
        work.args = {element.context, 0, 0, 0};
        work.arg_count = 1;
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
    invocation.set_result_u32(handles_->insert(view));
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
    invocation.set_result_u32(handles_->insert(view));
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
    // u8g2 bitmap mode controls whether glyph background cells erase existing
    // content. Narval renders fonts transparent-mode always, which matches
    // mode=true exactly and is what monochrome flipper apps practically
    // depend on; the call is accepted so bitmap-mode users link and run.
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

    if(!input.header.empty()) {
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
    invocation.set_result_u32(handles_->insert(view));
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
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::popup_reset(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto popup = handles_->get<PopupObject>(handle.value());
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
    auto popup = handles_->get<PopupObject>(handle.value());
    if(!popup) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid popup"));
    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = handle.value();
    view->host_widget_kind = 6;
    invocation.set_result_u32(handles_->insert(view));
    return Result<void>::success();
}

Result<void> GuiService::popup_set_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    if(!handle || !callback) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "callback args"));
    auto popup = handles_->get<PopupObject>(handle.value());
    if(popup) popup->callback = callback.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::popup_set_context(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto context = arg(invocation, 1);
    if(!handle || !context) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "context args"));
    auto popup = handles_->get<PopupObject>(handle.value());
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
    auto popup = handles_->get<PopupObject>(handle.value());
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
    auto popup = handles_->get<PopupObject>(handle.value());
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
    auto popup = handles_->get<PopupObject>(handle.value());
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
    auto view = handles_->get<ViewObject>(handle.value());
    if(view) view->enter_callback = callback.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_set_exit_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    if(!handle || !callback) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "exit args"));
    auto view = handles_->get<ViewObject>(handle.value());
    if(view) view->exit_callback = callback.value();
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
    invocation.set_result_u32(handles_->insert(view));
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

bool GuiService::handle_dialog_ex_key(DialogExObject& dialog, InputKey key) {
    // DialogMessageButton mapping: back=0, left=1, center=2, right=3.
    std::uint32_t result = 0;
    bool matched = true;
    switch(key) {
    case InputKey::Left:
        if(dialog.left_button.empty()) matched = false;
        result = 1;
        break;
    case InputKey::Ok:
        if(dialog.center_button.empty()) matched = false;
        result = 2;
        break;
    case InputKey::Right:
        if(dialog.right_button.empty()) matched = false;
        result = 3;
        break;
    case InputKey::Back:
        result = 0;
        break;
    default:
        matched = false;
        break;
    }
    if(!matched) return false;
    if(dialog.result_callback != 0) {
        GuestWorkItem work;
        work.function = GuestPtr{dialog.result_callback};
        work.args = {result, dialog.context, 0, 0};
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
    invocation.set_result_u32(handles_->insert(view));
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
    // The blocking message-dialog variant shares the ex object model. Full
    // continuation semantics land with the dialogs service; meanwhile the
    // dialog is shown through the dispatcher when the app provides one and
    // the back result is returned immediately otherwise.
    invocation.set_result_u32(0);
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
    invocation.set_result_u32(handles_->insert(view));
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

} // namespace narval
