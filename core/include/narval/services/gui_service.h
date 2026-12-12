#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <narval/api/api_dispatcher.h>
#include <narval/domain/input_types.h>
#include <narval/memory/guest_heap.h>
#include <narval/memory/handle_table.h>
#include <narval/runtime/execution_context.h>
#include <narval/runtime/guest_invoker.h>
#include <narval/memory/guest_memory.h>
#include <functional>
#include <narval/runtime/guest_work_queue.h>
#include <map>
#include <vector>

namespace narval {

class MonoFramebuffer {
public:
    static constexpr std::uint32_t width = 128;
    static constexpr std::uint32_t height = 64;
    static constexpr std::size_t byte_size = width * height / 8;

    MonoFramebuffer();
    void clear();
    void set_pixel(std::int32_t x, std::int32_t y, std::uint32_t color);
    bool pixel(std::uint32_t x, std::uint32_t y) const;
    const std::array<std::byte, byte_size>& bytes() const;
    std::array<std::byte, byte_size>& bytes_mut() { return bytes_; }

private:
    std::array<std::byte, byte_size> bytes_{};
};

struct FileBrowserEntry {
    std::string name;
    bool is_directory = false;
};

class GuiService {
public:
    GuiService(HandleTable& handles, GuestWorkQueue& work_queue, GuestHeap& heap);

    Result<void> register_handlers(ApiDispatcher& dispatcher);
    Result<bool> inject_input(InputKey key, InputType type, GuestMemory& memory);
    MonoFramebuffer& framebuffer();
    const MonoFramebuffer& framebuffer() const;

    // Post-pump continuation processing: inspects finished input/navigation
    // callback results and drives the navigation/exit state machine.
    void process_callback_results();
    // Pushes a redraw work item for the active dispatcher view when dirty.
    void pump_redraw(std::uint32_t current_tick = 0);
    // Wait completion for view_dispatcher_run: satisfies once the dispatcher
    // is asked to exit.
    std::optional<std::uint32_t> try_satisfy_wait(const WaitDescriptor& wait);
    void set_guest_invoker(GuestInvoker* invoker);
    using DirectoryLister = std::function<std::vector<FileBrowserEntry>(const std::string&)>;
    using StringWriter = std::function<bool(std::uint32_t, const std::string&, GuestMemory&)>;
    using StringReader = std::function<std::string(std::uint32_t, GuestMemory&)>;
    void set_directory_lister(DirectoryLister lister);
    void set_string_writer(StringWriter writer);
    void set_string_reader(StringReader reader) { string_reader_ = std::move(reader); }
    std::optional<std::uint32_t> try_satisfy_file_browser(const WaitDescriptor& wait);

private:
    struct CanvasObject {
        MonoFramebuffer* framebuffer;
        std::uint32_t color = 1;
        std::uint32_t font = 0;
        std::uint32_t orientation = 0;
    };
    struct ViewPortObject {
        std::uint32_t draw_callback = 0;
        std::uint32_t draw_context = 0;
        std::uint32_t input_callback = 0;
        std::uint32_t input_context = 0;
        std::uint32_t orientation = 0;
        bool enabled = true;
    };
    struct ViewObject {
        std::uint32_t draw_callback = 0;
        std::uint32_t input_callback = 0;
        std::uint32_t context = 0;
        std::uint32_t model_ptr = 0;
        std::uint32_t model_size = 0;
        std::uint32_t orientation = 0;
        // Host-rendered widget attached to this view (submenu and friends).
        // When set, drawing and input run host-side instead of guest callbacks.
        std::uint32_t host_widget_handle = 0;
        std::uint32_t host_widget_kind = 0; // 1 = submenu
        std::uint32_t enter_callback = 0;
        std::uint32_t exit_callback = 0;
    };
    struct SubmenuItem {
        std::string label;
        std::uint32_t index = 0;
        std::uint32_t callback = 0;
        std::uint32_t context = 0;
    };
    struct SubmenuObject {
        std::vector<SubmenuItem> items;
        std::string header;
        std::uint32_t selected = 0;
        std::uint32_t window_position = 0;
    };
    struct WidgetElement {
        std::uint32_t kind = 0; // 1 rect, 2 frame, 3 string, 4 text_box, 5 button, 6 text_scroll, 7 icon
        std::int32_t x = 0, y = 0, w = 0, h = 0;
        std::uint32_t aux = 0; // radius/fill/button_type/alignment
        std::uint32_t aux2 = 0;
        std::string text;
        std::uint32_t callback = 0;
        std::uint32_t context = 0;
        std::uint32_t icon_ptr = 0;
    };
    struct WidgetObject {
        std::vector<WidgetElement> elements;
    };
    struct VariableItemObject {
        std::string label;
        std::string value_text;
        std::uint32_t values_count = 0;
        std::uint32_t current_index = 0;
        std::uint32_t change_callback = 0;
        std::uint32_t context = 0;
        std::uint32_t item_handle = 0;
    };
    struct VariableItemListObject {
        std::vector<std::uint32_t> items; // handles of VariableItemObject
        std::uint32_t selected = 0;
        std::uint32_t enter_callback = 0;
        std::uint32_t context = 0;
    };
    struct FileBrowserObject {
        std::string current_path;
        std::string base_path;
        std::string extension_filter;
        bool hide_dot_files = false;
        bool hide_ext = false;
        std::vector<FileBrowserEntry> entries;
        std::uint32_t selected = 0;
        std::uint32_t result_string_handle = 0;
        bool completed = false;
        bool picked = false;
        // Module-mode browser (file_browser_alloc): on pick the result string
        // is filled and this callback invoked instead of the dialog protocol.
        std::uint32_t select_callback = 0;
        std::uint32_t select_context = 0;
        bool callback_sent = false;
    };
    struct ByteInputObject {
        std::string header;
        std::uint32_t result_callback = 0;
        std::uint32_t changed_callback = 0;
        std::uint32_t context = 0;
        std::uint32_t buffer_ptr = 0;
        std::uint32_t bytes_count = 0;
        std::vector<std::uint8_t> bytes;
        std::uint32_t selected_byte = 0;
        bool high_nibble = true;
    };
    struct NumberInputObject {
        std::string header;
        std::uint32_t result_callback = 0;
        std::uint32_t context = 0;
        std::string digits;
        std::uint32_t selected_key = 0;
        std::int32_t min_value = 0;
        std::int32_t max_value = 0;
    };
    struct DecodedIcon {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::vector<std::uint8_t> bits;
    };
    struct MenuItem {
        std::string label;
        std::uint32_t icon_ptr = 0;
        std::uint32_t index = 0;
        std::uint32_t callback = 0;
        std::uint32_t context = 0;
        // Decoded once at add_item time (no guest memory at redraw).
        DecodedIcon icon;
    };
    struct MenuObject {
        std::vector<MenuItem> items;
        std::uint32_t selected = 0;
        std::uint32_t window_position = 0;
    };
    struct ViewStackObject {
        std::vector<std::uint32_t> views; // view handles, back() is top
    };
    struct IconAnimationObject {
        std::uint32_t icon_ptr = 0;
        std::uint32_t update_callback = 0;
        std::uint32_t context = 0;
        std::uint32_t current_frame = 0;
        bool running = false;
    };
    struct TextBoxObjectT {
        std::string text;
    };
    struct DialogExObject {
        std::string header;
        std::string text;
        std::string left_button;
        std::string center_button;
        std::string right_button;
        std::uint32_t result_callback = 0;
        std::uint32_t context = 0;
        std::uint32_t icon_ptr = 0;
    };
    struct PopupObject {
        std::string header;
        std::string text;
        std::uint32_t header_x = 64, header_y = 8;
        std::uint32_t text_x = 64, text_y = 32;
        std::uint32_t callback = 0;
        std::uint32_t context = 0;
        std::uint32_t icon_ptr = 0;
        std::int32_t icon_x = 0, icon_y = 0;
    };
    struct TextInputObject {
        std::string header;
        std::string text;
        std::uint32_t result_callback = 0;
        std::uint32_t context = 0;
        std::uint32_t buffer_ptr = 0;
        std::uint32_t buffer_size = 0;
        std::uint32_t cursor_x = 0;
        std::uint32_t cursor_y = 0;
        bool uppercase = false;
    };
    struct SceneManagerObjectT {
        std::vector<std::uint32_t> on_enter;
        std::vector<std::uint32_t> on_event;
        std::vector<std::uint32_t> on_exit;
        std::uint32_t context = 0;
        std::uint32_t current_scene = 0xffffffffu;
        std::vector<std::uint32_t> scene_stack;
        std::map<std::uint32_t, std::uint32_t> scene_states;
    };
    struct ViewDispatcherObject {
        std::map<std::uint32_t, std::uint32_t> views;
        std::uint32_t current_view = 0xffffffffu;
        std::uint32_t navigation_callback = 0;
        std::uint32_t custom_callback = 0;
        std::uint32_t input_callback = 0;
        std::uint32_t event_context = 0;
        bool attached = false;
        bool running = false;
        bool should_exit = false;
        bool redraw_pending = true;
        std::uint32_t tick_callback = 0;
        std::uint32_t tick_period = 0;
        std::uint32_t next_tick = 0;
    };



    Result<void> view_port_alloc(ApiInvocation& invocation);
    Result<void> view_port_free(ApiInvocation& invocation);
    Result<void> view_port_set_orientation(ApiInvocation& invocation);
    Result<void> view_port_draw_callback_set(ApiInvocation& invocation);
    Result<void> view_port_input_callback_set(ApiInvocation& invocation);
    Result<void> view_port_enabled_set(ApiInvocation& invocation);
    Result<void> view_port_update(ApiInvocation& invocation);
    Result<void> gui_add_view_port(ApiInvocation& invocation);
    Result<void> gui_remove_view_port(ApiInvocation& invocation);
    Result<void> canvas_set_color(ApiInvocation& invocation);
    Result<void> canvas_set_font(ApiInvocation& invocation);
    Result<void> canvas_draw_dot(ApiInvocation& invocation);
    Result<void> canvas_draw_box(ApiInvocation& invocation);
    Result<void> canvas_draw_frame(ApiInvocation& invocation);
    Result<void> canvas_draw_rframe(ApiInvocation& invocation);
    Result<void> canvas_draw_line(ApiInvocation& invocation);
    Result<void> canvas_draw_str(ApiInvocation& invocation);
    Result<void> canvas_draw_str_aligned(ApiInvocation& invocation);
    Result<void> canvas_draw_icon(ApiInvocation& invocation);
    Result<void> view_alloc(ApiInvocation& invocation);
    Result<void> view_free(ApiInvocation& invocation);
    Result<void> view_set_draw_callback(ApiInvocation& invocation);
    Result<void> view_set_input_callback(ApiInvocation& invocation);
    Result<void> view_set_context(ApiInvocation& invocation);
    Result<void> view_allocate_model(ApiInvocation& invocation);
    Result<void> view_get_model(ApiInvocation& invocation);
    Result<void> view_commit_model(ApiInvocation& invocation);
    Result<void> view_set_orientation(ApiInvocation& invocation);
    Result<void> view_dispatcher_alloc(ApiInvocation& invocation);
    Result<void> view_dispatcher_free(ApiInvocation& invocation);
    Result<void> view_dispatcher_attach_to_gui(ApiInvocation& invocation);
    Result<void> view_dispatcher_add_view(ApiInvocation& invocation);
    Result<void> view_dispatcher_remove_view(ApiInvocation& invocation);
    Result<void> view_dispatcher_switch_to_view(ApiInvocation& invocation);
    Result<void> view_dispatcher_run(ApiInvocation& invocation);
    Result<void> view_dispatcher_stop(ApiInvocation& invocation);
    Result<void> view_dispatcher_set_event_callback_context(ApiInvocation& invocation);
    Result<void> view_dispatcher_set_navigation_event_callback(ApiInvocation& invocation);
    Result<void> view_dispatcher_set_custom_event_callback(ApiInvocation& invocation);
    Result<void> view_dispatcher_set_input_event_callback(ApiInvocation& invocation);
    Result<void> view_dispatcher_send_custom_event(ApiInvocation& invocation);
    Result<void> submenu_alloc(ApiInvocation& invocation);
    Result<void> submenu_free(ApiInvocation& invocation);
    Result<void> submenu_add_item(ApiInvocation& invocation);
    Result<void> submenu_get_view(ApiInvocation& invocation);
    Result<void> submenu_reset(ApiInvocation& invocation);
    Result<void> submenu_set_header(ApiInvocation& invocation);
    Result<void> submenu_set_selected_item(ApiInvocation& invocation);
    Result<void> scene_manager_alloc(ApiInvocation& invocation);
    Result<void> scene_manager_free(ApiInvocation& invocation);
    Result<void> scene_manager_next_scene(ApiInvocation& invocation);
    Result<void> scene_manager_previous_scene(ApiInvocation& invocation);
    Result<void> scene_manager_handle_custom_event(ApiInvocation& invocation);
    Result<void> scene_manager_handle_back_event(ApiInvocation& invocation);
    Result<void> scene_manager_handle_tick_event(ApiInvocation& invocation);
    Result<void> scene_manager_set_scene_state(ApiInvocation& invocation);
    Result<void> scene_manager_get_scene_state(ApiInvocation& invocation);
    Result<void> scene_manager_has_previous_scene(ApiInvocation& invocation);
    Result<void> scene_manager_search_and_switch_to_previous_scene(ApiInvocation& invocation);
    Result<void> scene_manager_stop(ApiInvocation& invocation);
    Result<void> view_set_previous_callback(ApiInvocation& invocation);
    Result<void> widget_alloc(ApiInvocation& invocation);
    Result<void> widget_free(ApiInvocation& invocation);
    Result<void> widget_reset(ApiInvocation& invocation);
    Result<void> widget_get_view(ApiInvocation& invocation);
    Result<void> widget_add_rect_element(ApiInvocation& invocation);
    Result<void> widget_add_string_element(ApiInvocation& invocation);
    Result<void> widget_add_string_multiline_element(ApiInvocation& invocation);
    Result<void> widget_add_text_box_element(ApiInvocation& invocation);
    Result<void> widget_add_button_element(ApiInvocation& invocation);
    Result<void> widget_add_text_scroll_element(ApiInvocation& invocation);
    Result<void> widget_add_icon_element(ApiInvocation& invocation);
    void draw_widget_host(WidgetObject& widget);
    Result<void> variable_item_list_alloc(ApiInvocation& invocation);
    Result<void> variable_item_list_free(ApiInvocation& invocation);
    Result<void> variable_item_list_reset(ApiInvocation& invocation);
    Result<void> variable_item_list_get_view(ApiInvocation& invocation);
    Result<void> variable_item_list_add(ApiInvocation& invocation);
    Result<void> variable_item_list_get_selected_item_index(ApiInvocation& invocation);
    Result<void> canvas_set_bitmap_mode(ApiInvocation& invocation);
    Result<void> variable_item_list_set_enter_callback(ApiInvocation& invocation);
    Result<void> variable_item_set_current_value_index(ApiInvocation& invocation);
    Result<void> variable_item_get_current_value_index(ApiInvocation& invocation);
    Result<void> variable_item_set_current_value_text(ApiInvocation& invocation);
    Result<void> variable_item_get_context(ApiInvocation& invocation);
    Result<void> text_input_alloc(ApiInvocation& invocation);
    Result<void> text_input_free(ApiInvocation& invocation);
    Result<void> text_input_reset(ApiInvocation& invocation);
    Result<void> text_input_get_view(ApiInvocation& invocation);
    Result<void> text_input_set_header_text(ApiInvocation& invocation);
    Result<void> text_input_set_result_callback(ApiInvocation& invocation);
    Result<void> text_input_set_minimum_length(ApiInvocation& invocation);
    Result<void> dialog_file_browser_show(ApiInvocation& invocation);
    Result<void> dialog_file_browser_set_basic_options(ApiInvocation& invocation);
    Result<void> popup_alloc(ApiInvocation& invocation);
    Result<void> popup_free(ApiInvocation& invocation);
    Result<void> popup_reset(ApiInvocation& invocation);
    Result<void> popup_get_view(ApiInvocation& invocation);
    Result<void> popup_set_callback(ApiInvocation& invocation);
    Result<void> popup_set_context(ApiInvocation& invocation);
    Result<void> popup_set_header(ApiInvocation& invocation);
    Result<void> popup_set_text(ApiInvocation& invocation);
    Result<void> popup_set_icon(ApiInvocation& invocation);
    Result<void> popup_set_timeout(ApiInvocation& invocation);
    Result<void> popup_enable_timeout(ApiInvocation& invocation);
    Result<void> popup_disable_timeout(ApiInvocation& invocation);
    Result<void> elements_button_center(ApiInvocation& invocation);
    Result<void> elements_button_left(ApiInvocation& invocation);
    Result<void> elements_button_right(ApiInvocation& invocation);
    Result<void> view_set_enter_callback(ApiInvocation& invocation);
    Result<void> view_set_exit_callback(ApiInvocation& invocation);
    Result<void> variable_item_list_set_selected_item(ApiInvocation& invocation);
    Result<void> text_box_alloc(ApiInvocation& invocation);
    Result<void> text_box_free(ApiInvocation& invocation);
    Result<void> text_box_reset(ApiInvocation& invocation);
    Result<void> text_box_get_view(ApiInvocation& invocation);
    Result<void> text_box_set_text(ApiInvocation& invocation);
    Result<void> text_box_set_font(ApiInvocation& invocation);
    Result<void> dialog_ex_alloc(ApiInvocation& invocation);
    Result<void> dialog_ex_free(ApiInvocation& invocation);
    Result<void> dialog_ex_reset(ApiInvocation& invocation);
    Result<void> dialog_ex_get_view(ApiInvocation& invocation);
    Result<void> dialog_ex_set_header(ApiInvocation& invocation);
    Result<void> dialog_ex_set_text(ApiInvocation& invocation);
    Result<void> dialog_ex_set_icon(ApiInvocation& invocation);
    Result<void> dialog_ex_set_left_button_text(ApiInvocation& invocation);
    Result<void> dialog_ex_set_center_button_text(ApiInvocation& invocation);
    Result<void> dialog_ex_set_right_button_text(ApiInvocation& invocation);
    Result<void> dialog_ex_set_result_callback(ApiInvocation& invocation);
    Result<void> dialog_ex_set_context(ApiInvocation& invocation);
    Result<void> dialog_message_alloc(ApiInvocation& invocation);
    Result<void> dialog_message_free(ApiInvocation& invocation);
    Result<void> dialog_message_set_header(ApiInvocation& invocation);
    Result<void> dialog_message_set_text(ApiInvocation& invocation);
    Result<void> dialog_message_set_buttons(ApiInvocation& invocation);
    Result<void> dialog_message_show(ApiInvocation& invocation);
    Result<void> loading_alloc(ApiInvocation& invocation);
    Result<void> loading_free(ApiInvocation& invocation);
    Result<void> loading_get_view(ApiInvocation& invocation);
    Result<void> text_box_set_focus(ApiInvocation& invocation);
    Result<void> canvas_invert_color(ApiInvocation& invocation);
    Result<void> canvas_draw_glyph(ApiInvocation& invocation);
    Result<void> elements_multiline_text_aligned(ApiInvocation& invocation);
    Result<void> elements_multiline_text(ApiInvocation& invocation);
    Result<void> elements_slightly_rounded_box(ApiInvocation& invocation);
    Result<void> elements_slightly_rounded_frame(ApiInvocation& invocation);
    Result<void> elements_scrollbar_pos(ApiInvocation& invocation);
    Result<void> elements_scrollbar(ApiInvocation& invocation);
    Result<void> elements_frame(ApiInvocation& invocation);
    Result<void> elements_progress_bar(ApiInvocation& invocation);
    Result<void> elements_progress_bar_with_text(ApiInvocation& invocation);
    Result<void> elements_bubble(ApiInvocation& invocation);
    Result<void> elements_bubble_str(ApiInvocation& invocation);
    Result<void> elements_scrollable_text_line(ApiInvocation& invocation);
    Result<void> canvas_get_buffer(ApiInvocation& invocation);
    Result<void> canvas_get_buffer_size(ApiInvocation& invocation);
    Result<void> canvas_draw_icon_animation(ApiInvocation& invocation);
    Result<void> byte_input_alloc(ApiInvocation& invocation);
    Result<void> byte_input_free(ApiInvocation& invocation);
    Result<void> byte_input_get_view(ApiInvocation& invocation);
    Result<void> byte_input_set_header_text(ApiInvocation& invocation);
    Result<void> byte_input_set_result_callback(ApiInvocation& invocation);
    Result<void> number_input_alloc(ApiInvocation& invocation);
    Result<void> number_input_free(ApiInvocation& invocation);
    Result<void> number_input_get_view(ApiInvocation& invocation);
    Result<void> number_input_set_header_text(ApiInvocation& invocation);
    Result<void> number_input_set_result_callback(ApiInvocation& invocation);
    Result<void> menu_alloc(ApiInvocation& invocation);
    Result<void> menu_free(ApiInvocation& invocation);
    Result<void> menu_get_view(ApiInvocation& invocation);
    Result<void> menu_add_item(ApiInvocation& invocation);
    Result<void> menu_reset(ApiInvocation& invocation);
    Result<void> menu_set_selected_item(ApiInvocation& invocation);
    Result<void> file_browser_alloc(ApiInvocation& invocation);
    Result<void> file_browser_free(ApiInvocation& invocation);
    Result<void> file_browser_get_view(ApiInvocation& invocation);
    Result<void> file_browser_configure(ApiInvocation& invocation);
    Result<void> file_browser_start(ApiInvocation& invocation);
    Result<void> file_browser_stop(ApiInvocation& invocation);
    Result<void> file_browser_set_callback(ApiInvocation& invocation);
    Result<void> view_stack_alloc(ApiInvocation& invocation);
    Result<void> view_stack_free(ApiInvocation& invocation);
    Result<void> view_stack_get_view(ApiInvocation& invocation);
    Result<void> view_stack_add_view(ApiInvocation& invocation);
    Result<void> view_stack_remove_view(ApiInvocation& invocation);
    Result<void> icon_animation_alloc(ApiInvocation& invocation);
    Result<void> icon_animation_free(ApiInvocation& invocation);
    Result<void> icon_animation_set_update_callback(ApiInvocation& invocation);
    Result<void> icon_animation_get_width(ApiInvocation& invocation);
    Result<void> icon_animation_get_height(ApiInvocation& invocation);
    Result<void> icon_animation_start(ApiInvocation& invocation);
    Result<void> icon_animation_stop(ApiInvocation& invocation);
    Result<void> icon_animation_is_last_frame(ApiInvocation& invocation);
    void draw_loading_host();
    struct LoadingObject {
        std::uint32_t unused = 0;
    };
    void draw_dialog_ex_host(DialogExObject& dialog);
    static std::optional<std::uint32_t> dialog_key_result(
        const DialogExObject& dialog, InputKey key);
    bool handle_dialog_ex_key(DialogExObject& dialog, InputKey key);
    void draw_text_box_host(struct TextBoxObjectT& box);
    void draw_popup_host(PopupObject& popup);
    bool handle_popup_key(PopupObject& popup);
    void draw_file_browser_host(FileBrowserObject& browser);
    bool handle_file_browser_key(FileBrowserObject& browser, InputKey key, InputType type, GuestMemory& memory);
    void refresh_file_browser_entries(FileBrowserObject& browser);
    void draw_text_input_host(TextInputObject& input);
    bool handle_text_input_key(TextInputObject& input, InputKey key, InputType type, GuestMemory& memory);
    void draw_variable_item_list_host(VariableItemListObject& list);
    bool handle_variable_item_list_input_host(VariableItemListObject& list, InputKey key, InputType type);
    bool handle_widget_input_host(WidgetObject& widget, InputKey key, InputType type);
    void draw_byte_input_host(ByteInputObject& input);
    bool handle_byte_input_key(ByteInputObject& input, InputKey key, InputType type, GuestMemory& memory);
    void draw_number_input_host(NumberInputObject& input);
    bool handle_number_input_key(NumberInputObject& input, InputKey key, InputType type);
    void draw_menu_host(MenuObject& menu);
    bool handle_menu_input_host(MenuObject& menu, InputKey key, InputType type);
    void dispatch_view_stack_draw(ViewStackObject& stack);
    bool handle_view_stack_key(ViewStackObject& stack, InputKey key, InputType type);
    void invoke_navigation();
    struct IconFrameInfo {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t frame_count = 0;
        std::uint32_t frame_rate = 0;
    };
    // Decodes a guest Icon struct and renders one frame; info may be null.
    bool draw_icon_frame(
        CanvasObject& canvas, GuestMemory& memory,
        std::int32_t x, std::int32_t y, std::uint32_t icon_ptr,
        std::uint32_t frame_index, IconFrameInfo* info);
    std::optional<DecodedIcon> decode_icon_frame(
        GuestMemory& memory, std::uint32_t icon_ptr, std::uint32_t frame_index);
    void paint_icon(CanvasObject& canvas, std::int32_t x, std::int32_t y, const DecodedIcon& icon);
    IconFrameInfo read_icon_info(GuestMemory& memory, std::uint32_t icon_ptr);
    void sync_guest_canvas_buffer(GuestMemory& memory, bool to_guest);
    void emit_back_navigation(const std::shared_ptr<ViewDispatcherObject>& dispatcher);
    std::optional<bool> invoke_scene_event(std::shared_ptr<struct SceneManagerObjectT>& manager, std::uint32_t event_type, std::uint32_t event_data);
    Result<void> view_dispatcher_set_tick_event_callback(ApiInvocation& invocation);
    Result<void> canvas_clear(ApiInvocation& invocation);
    Result<void> canvas_commit(ApiInvocation& invocation);
    Result<void> direct_draw_acquire(ApiInvocation& invocation);
    Result<void> direct_draw_release(ApiInvocation& invocation);
    Result<void> accept_noop_void(ApiInvocation& invocation);
    Result<void> canvas_width(ApiInvocation& invocation);
    Result<void> canvas_height(ApiInvocation& invocation);
    Result<void> canvas_current_font_height(ApiInvocation& invocation);
    Result<void> canvas_draw_circle(ApiInvocation& invocation);
    Result<void> canvas_draw_disc(ApiInvocation& invocation);
    Result<void> canvas_draw_rbox(ApiInvocation& invocation);
    Result<void> canvas_draw_xbm(ApiInvocation& invocation);
    Result<void> canvas_glyph_width(ApiInvocation& invocation);
    Result<void> canvas_string_width(ApiInvocation& invocation);
    void draw_circle_impl(CanvasObject& canvas, std::int32_t cx, std::int32_t cy, std::int32_t r, bool fill);

    Result<std::shared_ptr<CanvasObject>> canvas_from(ApiInvocation& invocation);
    Result<std::shared_ptr<ViewPortObject>> view_port_from(ApiInvocation& invocation, std::size_t index);
    void enqueue_view_port_draw(const std::shared_ptr<ViewPortObject>& view_port);
    std::shared_ptr<FileBrowserObject> modal_file_browser_;
    // dialog_message_show is the blocking dialogs-service API: the guest waits
    // on WaitReason::DialogMessage until a key maps to a DialogMessageButton.
    std::shared_ptr<DialogExObject> modal_dialog_message_;
    std::optional<std::uint32_t> dialog_message_result_;
    void set_canvas_pixel(CanvasObject& canvas, std::int32_t x, std::int32_t y);
    void draw_text(CanvasObject& canvas, std::int32_t x, std::int32_t y, const std::string& text);
    void draw_aligned_line(
        CanvasObject& canvas,
        std::int32_t x,
        std::int32_t y,
        std::uint32_t horizontal,
        std::uint32_t vertical,
        const std::string& text);
    void draw_glyph(CanvasObject& canvas, std::int32_t x, std::int32_t y, char c);
    void fill_rect(CanvasObject& canvas, std::int32_t x, std::int32_t y, std::uint32_t w, std::uint32_t h, bool fill);
    void draw_line(CanvasObject& canvas, std::int32_t x1, std::int32_t y1, std::int32_t x2, std::int32_t y2);

    void push_active_view_draw();
    void draw_submenu_host(SubmenuObject& submenu);
    void fill_rect_rounded(CanvasObject& canvas, std::int32_t x, std::int32_t y, std::uint32_t w, std::uint32_t h, std::uint32_t radius);
    void draw_scrollbar(CanvasObject& canvas, std::uint32_t position, std::uint32_t count);
    bool handle_submenu_input_host(SubmenuObject& submenu, InputKey key, InputType type);
    std::shared_ptr<ViewDispatcherObject> active_dispatcher();

    HandleTable* handles_;
    GuestWorkQueue* work_queue_;
    GuestHeap* heap_;
    GuestInvoker* invoker_ = nullptr;
    DirectoryLister directory_lister_;
    StringWriter string_writer_;
    StringReader string_reader_;
    struct InputResultMeta {
        InputKey key;
        InputType type;
        std::uint32_t dispatcher_handle;
    };
    std::map<CallbackResult*, InputResultMeta> input_result_meta_;
    std::map<CallbackResult*, std::uint32_t> navigation_result_meta_;
    std::vector<std::shared_ptr<CallbackResult>> pending_input_results_;
    std::vector<std::shared_ptr<CallbackResult>> pending_navigation_results_;
    std::uint32_t attached_dispatcher_ = 0;
    MonoFramebuffer framebuffer_;
    std::uint32_t direct_draw_handle_ = 0;
    std::uint32_t canvas_handle_ = 0;
    // Guest-facing mirror of the framebuffer for canvas_get_buffer apps
    // (Arduboy ports and framebuffer hackers read/write it raw).
    GuestPtr guest_canvas_buffer_{0};
    bool guest_buffer_active_ = false;
    std::uint32_t input_sequence_ = 0;
    std::uint32_t active_input_viewport_ = 0;
};

} // namespace narval
