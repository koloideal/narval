#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <narval/api/api_dispatcher.h>
#include <narval/domain/input_types.h>
#include <narval/memory/guest_heap.h>
#include <narval/memory/handle_table.h>
#include <narval/services/gui/u8g2_font.h>
#include <narval/runtime/execution_context.h>
#include <narval/runtime/guest_invoker.h>
#include <narval/memory/guest_memory.h>
#include <functional>
#include <narval/runtime/guest_work_queue.h>
#include <map>
#include <deque>
#include <vector>

namespace narval {

class VirtualFilesystem;

class MonoFramebuffer {
public:
    static constexpr std::uint32_t width = 128;
    static constexpr std::uint32_t height = 64;
    static constexpr std::size_t byte_size = width * height / 8;

    MonoFramebuffer();
    void clear();
    void set_pixel(std::int32_t x, std::int32_t y, std::uint32_t color);
    bool pixel(std::uint32_t x, std::uint32_t y) const;
    // OR-composite: set bits of other are merged into this frame. Used by
    // view-stack draws where each layer renders over the previous one.
    void or_from(const MonoFramebuffer& other);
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
    // Writes firmware-extracted icon content into imported I_* variable
    // backings: struct Icon in the backing itself, frames array plus frame
    // payloads in guest heap, wired per the firmware layout.
    Result<void> populate_variables(const struct LoadedFapImage& image, GuestMemory& memory);

    GuiService(HandleTable& handles, GuestWorkQueue& work_queue, GuestHeap& heap);
    // File-name validation needs existence checks against guest-visible
    // storage; wired post-construction by the runtime host.
    void set_vfs(const VirtualFilesystem* vfs);

    Result<void> register_handlers(ApiDispatcher& dispatcher);
    Result<bool> inject_input(InputKey key, InputType type, GuestMemory& memory);
    MonoFramebuffer& framebuffer();
    const MonoFramebuffer& framebuffer() const;

    // Post-pump continuation processing: inspects finished input/navigation
    // callback results and drives the navigation/exit state machine.
    void process_callback_results(GuestMemory& memory);
    // Pushes a redraw work item for the active dispatcher view when dirty.
    void pump_redraw(std::uint32_t current_tick, GuestMemory& memory);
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
        // u8g2 bitmap_transparency: 0 = cleared bitmap bits erase (inverse
        // color), 1 = transparent. Firmware default is 0.
        std::uint32_t bitmap_transparency = 0;
        // Guest-supplied u8g2 font bytes copied host-side by
        // canvas_set_custom_u8g2_font; cleared again by canvas_set_font.
        std::vector<std::uint8_t> custom_font_bytes;
        // canvas_set_font_direction state. Rendering honors horizontal only;
        // vertical directions are stored so metrics callers stay consistent.
        std::uint32_t font_direction = 0;
    };
    struct ViewPortObject {
        std::uint32_t draw_callback = 0;
        std::uint32_t draw_context = 0;
        std::uint32_t input_callback = 0;
        std::uint32_t input_context = 0;
        std::uint32_t orientation = 0;
        std::uint32_t layer = 0;
        bool enabled = true;
    };
    struct ViewObject {
        std::uint32_t draw_callback = 0;
        std::uint32_t input_callback = 0;
        std::uint32_t context = 0;
        std::uint32_t model_ptr = 0;
        std::uint32_t model_size = 0;
        std::uint32_t orientation = 0;
        // Materialized `struct View` (view_i.h) so firmware-internal apps can
        // dereference the returned View* directly. Zero until first publish.
        GuestPtr guest_struct{0};
        std::uint32_t custom_callback = 0;
        std::uint32_t previous_callback = 0;
        std::uint32_t update_callback = 0;
        std::uint32_t update_callback_context = 0;
        std::uint32_t model_type = 0;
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
        // submenu_add_item_ex: callback fires for any Ok input type with
        // (context, input_type, index) instead of (context, index) on Short.
        bool has_extended = false;
    };
    struct SubmenuObject {
        std::vector<SubmenuItem> items;
        std::string header;
        std::uint32_t selected = 0;
        std::uint32_t window_position = 0;
    };
    struct DecodedIcon {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::vector<std::uint8_t> bits;
    };
    struct WidgetElement {
        std::uint32_t kind = 0; // 1 rect, 2 frame, 3 string, 4 text_box, 5 button, 6 text_scroll, 7 icon, 8 string_multiline
        std::int32_t x = 0, y = 0, w = 0, h = 0;
        std::uint32_t aux = 0; // radius/fill/button_type/alignment
        std::uint32_t aux2 = 0;
        std::uint32_t h_align = 0; // firmware Align for string elements
        std::uint32_t v_align = 2; // AlignTop default
        std::uint32_t font_kind = 1; // FontSecondary default
        std::string text;
        std::uint32_t callback = 0;
        std::uint32_t context = 0;
        std::uint32_t icon_ptr = 0;
        // Frame zero decoded eagerly at element creation — guest memory is
        // only reachable inside the invocation, not at draw time.
        std::optional<DecodedIcon> icon;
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
        std::uint32_t window_position = 0;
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
        // Firmware row model: 0/1 hex keyboard, -1 byte strip, -2 mini editor.
        std::int32_t selected_row = 0;
        std::uint32_t selected_column = 0;
        std::uint32_t first_visible_byte = 0;
    };
    struct NumberInputObject {
        std::string header;
        std::uint32_t result_callback = 0;
        std::uint32_t context = 0;
        std::string digits;
        std::int32_t current_number = 0;
        std::int32_t min_value = 0;
        std::int32_t max_value = 0;
        // Firmware model: two-dimensional keyboard cursor.
        std::size_t selected_row = 0;
        std::size_t selected_column = 0;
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
        // Firmware text_box input scrolls in line units (short/repeat up/down);
        // back stays unconsumed so the dispatcher navigation layer owns it.
        std::int32_t scroll_lines = 0;
    };
    struct DialogTextBlock {
        std::string content;
        std::int32_t x = 0;
        std::int32_t y = 0;
        std::uint32_t horizontal = 0; // firmware Align: Left=0 Right=1 Center=4
        std::uint32_t vertical = 2;   // firmware Align: Top=2 Bottom=3 Center=4
    };

    struct DialogExObject {
        DialogTextBlock header_layout;
        DialogTextBlock text_layout;
        std::string left_button;
        std::string center_button;
        std::string right_button;
        std::uint32_t result_callback = 0;
        std::uint32_t context = 0;
        std::uint32_t icon_ptr = 0;
        std::int32_t icon_x = 0;
        std::int32_t icon_y = 0;
        std::optional<DecodedIcon> icon; // decoded eagerly in set_icon
    };
    struct ViewHolderObject {
        std::uint32_t view_handle = 0;
        std::uint32_t back_callback = 0;
        std::uint32_t back_context = 0;
        bool attached = false;
        bool dirty = false;
    };
    struct ButtonMenuItem {
        std::string label;
        std::int32_t index = 0;
        std::uint32_t callback = 0;
        std::uint32_t context = 0;
        std::uint32_t type = 0; // ButtonMenuItemType
    };
    struct ButtonMenuObject {
        std::vector<ButtonMenuItem> items;
        std::string header;
        std::int32_t selected = 0;
    };
    struct EmptyScreenObject {
        std::uint32_t unused = 0;
    };
    struct PopupObject {
        std::string header;
        std::string text;
        std::uint32_t header_x = 64, header_y = 8;
        std::uint32_t text_x = 64, text_y = 32;
        std::uint32_t header_h_align = 4, header_v_align = 2; // Center / Top
        std::uint32_t text_h_align = 4, text_v_align = 2;
        std::uint32_t callback = 0;
        std::uint32_t context = 0;
        std::uint32_t icon_ptr = 0;
        std::int32_t icon_x = 0, icon_y = 0;
        // Frame zero decoded eagerly in popup_set_icon — guest memory is
        // only reachable inside an invocation, not at draw time.
        std::optional<DecodedIcon> icon;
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
        // Firmware TextInputModel state: the default text is shown inverted
        // and the first glyph typed replaces it wholesale; minimum_length
        // gates completion through the on-keyboard save key.
        bool clear_default_text = false;
        std::uint32_t minimum_length = 0;
        std::uint32_t validator_callback = 0;
        std::uint32_t validator_context = 0;
        // Firmware allocates one FuriString per text input as the validator's
        // error out-param. Opaque to guest code, so a handle-table string is
        // a faithful stand-in — every furi_string api resolves it back.
        std::uint32_t validator_string_handle = 0;
        std::string validator_error;
        bool validator_visible = false;
        std::uint32_t validator_shown_tick = 0;
        // Momentum/unleashed extension: apps ask for the filename-illegal
        // symbol keys (non-filename text entry, e.g. URLs). Narval's keyboard
        // has no symbols page, so the flag is stored state without rendering
        // effect — truthful no-op until a symbols page exists.
        bool show_illegal_symbols = false;
    };
    struct ValidatorIsFileObject {
        std::string folder;
        std::string extension;
        std::string current_name;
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
        // Materialized firmware struct ViewDispatcher in guest memory; the
        // object also lives in the handle table and dispatcher_ptr_map_
        // translates struct pointer -> handle for API args.
        std::uint32_t struct_ptr = 0;
        // Materialized struct ViewPort reachable through struct_ptr + 0x14;
        // apps that hook the dispatcher's viewport read draw/input callbacks
        // straight out of it.
        std::uint32_t view_port_ptr = 0;
        // App-installed overrides on the dispatcher's internal viewport (set
        // through view_port_*_callback_set with the struct pointer).
        std::uint32_t vp_draw_callback = 0;
        std::uint32_t vp_draw_context = 0;
        std::uint32_t vp_input_callback = 0;
        std::uint32_t vp_input_context = 0;
        std::uint32_t event_loop_handle = 0;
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
    Result<void> view_port_is_enabled(ApiInvocation& invocation);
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
    Result<void> view_holder_alloc(ApiInvocation& invocation);
    Result<void> view_holder_free(ApiInvocation& invocation);
    Result<void> view_holder_set_view(ApiInvocation& invocation);
    Result<void> view_holder_set_back_callback(ApiInvocation& invocation);
    Result<void> view_holder_attach_to_gui(ApiInvocation& invocation);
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
    Result<void> view_dispatcher_enable_queue(ApiInvocation& invocation);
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
    Result<void> submenu_get_selected_item(ApiInvocation& invocation);
    Result<void> submenu_add_item_ex(ApiInvocation& invocation);
    Result<void> submenu_add_lockable_item(ApiInvocation& invocation);
    Result<void> submenu_change_item_label(ApiInvocation& invocation);
    Result<void> submenu_remove_item(ApiInvocation& invocation);
    Result<void> canvas_reset(ApiInvocation& invocation);
    Result<void> icon_get_width(ApiInvocation& invocation);
    Result<void> icon_get_frame_data(ApiInvocation& invocation);
    Result<void> icon_get_frame_count(ApiInvocation& invocation);
    Result<void> elements_string_fit_width(ApiInvocation& invocation);
    Result<void> dialog_message_set_icon(ApiInvocation& invocation);
    Result<void> button_menu_alloc(ApiInvocation& invocation);
    Result<void> button_menu_free(ApiInvocation& invocation);
    Result<void> button_menu_get_view(ApiInvocation& invocation);
    Result<void> button_menu_add_item(ApiInvocation& invocation);
    Result<void> button_menu_set_header(ApiInvocation& invocation);
    Result<void> button_menu_set_selected_item(ApiInvocation& invocation);
    Result<void> button_menu_reset(ApiInvocation& invocation);
    Result<void> empty_screen_alloc(ApiInvocation& invocation);
    Result<void> empty_screen_free(ApiInvocation& invocation);
    Result<void> empty_screen_get_view(ApiInvocation& invocation);
    Result<void> view_dispatcher_get_event_loop(ApiInvocation& invocation);
    Result<void> scene_manager_get_current_scene(ApiInvocation& invocation);
    Result<void> elements_text_box(ApiInvocation& invocation);
    void draw_button_menu_host(ButtonMenuObject& menu);
    bool handle_button_menu_key(ButtonMenuObject& menu, InputKey key, InputType type);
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
    Result<void> view_set_custom_callback(ApiInvocation& invocation);
    Result<void> view_set_update_callback(ApiInvocation& invocation);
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
    Result<void> widget_add_line_element(ApiInvocation& invocation);
    Result<void> widget_add_circle_element(ApiInvocation& invocation);
    void draw_widget_host(WidgetObject& widget);
    Result<void> variable_item_list_alloc(ApiInvocation& invocation);
    Result<void> variable_item_list_free(ApiInvocation& invocation);
    Result<void> variable_item_list_reset(ApiInvocation& invocation);
    Result<void> variable_item_list_get_view(ApiInvocation& invocation);
    Result<void> variable_item_list_add(ApiInvocation& invocation);
    Result<void> variable_item_list_get_selected_item_index(ApiInvocation& invocation);
    Result<void> variable_item_list_get(ApiInvocation& invocation);
    Result<void> canvas_set_bitmap_mode(ApiInvocation& invocation);
    Result<void> variable_item_list_set_enter_callback(ApiInvocation& invocation);
    Result<void> variable_item_set_current_value_index(ApiInvocation& invocation);
    Result<void> variable_item_get_current_value_index(ApiInvocation& invocation);
    Result<void> variable_item_set_current_value_text(ApiInvocation& invocation);
    Result<void> variable_item_get_context(ApiInvocation& invocation);
    Result<void> variable_item_set_values_count(ApiInvocation& invocation);
    Result<void> text_input_alloc(ApiInvocation& invocation);
    Result<void> text_input_free(ApiInvocation& invocation);
    Result<void> text_input_reset(ApiInvocation& invocation);
    Result<void> text_input_get_view(ApiInvocation& invocation);
    Result<void> text_input_set_header_text(ApiInvocation& invocation);
    Result<void> text_input_set_result_callback(ApiInvocation& invocation);
    Result<void> text_input_set_minimum_length(ApiInvocation& invocation);
    Result<void> text_input_show_illegal_symbols(ApiInvocation& invocation);
    Result<void> text_input_set_validator(ApiInvocation& invocation);
    Result<void> text_input_get_validator_callback(ApiInvocation& invocation);
    Result<void> text_input_get_validator_callback_context(ApiInvocation& invocation);
    Result<void> validator_is_file_alloc_init(ApiInvocation& invocation);
    Result<void> validator_is_file_free(ApiInvocation& invocation);
    Result<void> validator_is_file_callback(ApiInvocation& invocation);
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
    Result<void> dialog_message_show_storage_error(ApiInvocation& invocation);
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
    Result<void> elements_bold_rounded_frame(ApiInvocation& invocation);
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
    void draw_aligned_multiline_host(CanvasObject& canvas, const std::string& content,
        std::int32_t x, std::int32_t y, std::uint32_t horizontal, std::uint32_t vertical);
    void draw_elements_button_host(CanvasObject& canvas, const std::string& label, std::uint32_t kind);
    void draw_elements_text_box_host(CanvasObject& canvas, std::int32_t box_x, std::int32_t box_y,
        std::int32_t width, std::int32_t height, std::uint32_t h_align, std::uint32_t v_align,
        const std::string& text, bool strip_to_dots);
    Result<void> draw_button_element(ApiInvocation& invocation, int alignment);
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
    void dispatch_view_stack_draw(ViewStackObject& stack, bool composite = false);
    bool handle_view_stack_key(ViewStackObject& stack, std::uint32_t stack_handle,
                               InputKey key, InputType type, GuestMemory& memory,
                               std::int32_t start_index);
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
    // Lazily materializes the canvas struct + guest framebuffer mirror and
    // returns the value passed to guests wherever firmware passes `Canvas*`.
    std::uint32_t canvas_arg();
    // Wraps a draw work item's prepare (snapshot + mirror refresh) and adds a
    // finish hook that merges guest-modified mirror bytes into framebuffer_.
    void attach_framebuffer_mirror(GuestWorkItem& item);
    void emit_back_navigation(const std::shared_ptr<ViewDispatcherObject>& dispatcher);
    std::optional<bool> invoke_scene_event(std::shared_ptr<struct SceneManagerObjectT>& manager, std::uint32_t event_type, std::uint32_t event_data);
    Result<void> view_dispatcher_set_tick_event_callback(ApiInvocation& invocation);
    Result<void> canvas_clear(ApiInvocation& invocation);
    Result<void> canvas_commit(ApiInvocation& invocation);
    Result<void> direct_draw_acquire(ApiInvocation& invocation);
    Result<void> direct_draw_release(ApiInvocation& invocation);
    Result<void> add_framebuffer_callback(ApiInvocation& invocation);
    Result<void> remove_framebuffer_callback(ApiInvocation& invocation);
    Result<void> accept_noop_void(ApiInvocation& invocation);
    Result<void> canvas_width(ApiInvocation& invocation);
    Result<void> canvas_height(ApiInvocation& invocation);
    Result<void> canvas_current_font_height(ApiInvocation& invocation);
    Result<void> canvas_set_custom_u8g2_font(ApiInvocation& invocation);
    Result<void> canvas_draw_triangle(ApiInvocation& invocation);
    Result<void> canvas_draw_icon_ex(ApiInvocation& invocation);
    Result<void> canvas_set_font_direction(ApiInvocation& invocation);
    Result<void> canvas_draw_circle(ApiInvocation& invocation);
    Result<void> canvas_draw_disc(ApiInvocation& invocation);
    Result<void> canvas_draw_rbox(ApiInvocation& invocation);
    Result<void> canvas_draw_xbm(ApiInvocation& invocation);
    Result<void> canvas_draw_bitmap(ApiInvocation& invocation);
    // Shared u8g2 bitmap blit honoring bitmap_transparency (canvas_draw_xbm
    // raw data and canvas_draw_bitmap decompressed data both end here).
    void draw_u8g2_bitmap(
        CanvasObject& canvas, std::int32_t x, std::int32_t y,
        std::uint32_t w, std::uint32_t h, const std::vector<std::uint8_t>& data);
    Result<void> canvas_get_font_params(ApiInvocation& invocation);
    Result<void> canvas_glyph_width(ApiInvocation& invocation);
    Result<void> canvas_string_width(ApiInvocation& invocation);
    void draw_circle_impl(CanvasObject& canvas, std::int32_t cx, std::int32_t cy, std::int32_t r, bool fill);

    Result<std::shared_ptr<CanvasObject>> canvas_from(ApiInvocation& invocation);
    Result<std::shared_ptr<ViewPortObject>> view_port_from(ApiInvocation& invocation, std::size_t index);
    // ViewDispatcher can arrive either as a handle (normal apps) or as the
    // materialized struct pointer (firmware-internal apps that reach in).
    std::shared_ptr<ViewDispatcherObject> resolve_dispatcher(std::uint32_t value);
    // Accepts either a ViewObject handle or a materialized struct View*.
    std::shared_ptr<ViewObject> resolve_view(std::uint32_t value);
    // Publishes a ViewObject: inserts the handle, materializes struct View in
    // guest memory, and returns the guest pointer (the value a real firmware
    // View* would carry).
    std::uint32_t publish_view(std::shared_ptr<ViewObject> view, ApiInvocation& invocation);
    void sync_view_struct(ViewObject& view, ApiInvocation& invocation);
    // Synthetic-thunk targets standing in for firmware-internal
    // view_dispatcher_draw_callback / view_dispatcher_input_callback: an app
    // that hooks the dispatcher viewport chains to these.
    Result<void> dispatcher_view_port_draw_thunk(ApiInvocation& invocation);
    Result<void> dispatcher_view_port_input_thunk(ApiInvocation& invocation);
    void dispatch_current_view_draw(const std::shared_ptr<ViewDispatcherObject>& dispatcher);
    // Draws a single view via its host widget renderer or queued guest draw
    // callback. composite=true draws onto the existing frame (view-stack
    // layers after the first); composite=false gives sole-frame semantics.
    // Returns false without touching the framebuffer when nothing draws.
    bool dispatch_view_draw(const std::shared_ptr<ViewObject>& view, bool composite);
    Result<bool> handle_dispatcher_input(std::shared_ptr<ViewDispatcherObject> dispatcher,
                                         InputKey key, InputType type, GuestMemory& memory);
    void enqueue_view_port_draw(std::uint32_t handle, const std::shared_ptr<ViewPortObject>& view_port);
    // gui-attached viewports, drawn bottom-to-top in one compositor pass:
    // firmware clears the framebuffer once per gui frame and invokes every
    // enabled viewport's draw callback on the shared canvas. Per-viewport
    // work items must NOT clear individually — the last one to run would
    // erase everything earlier viewports painted (mdc1200's second viewport
    // bails on an uninitialised mutex and wiped the real UI).
    std::vector<std::pair<std::uint32_t, std::uint32_t>> attached_view_ports_; // (layer, handle)
    bool gui_pass_requested_ = false;
    std::shared_ptr<FileBrowserObject> modal_file_browser_;
    // dialog_message_show is the blocking dialogs-service API: the guest waits
    // on WaitReason::DialogMessage until a key maps to a DialogMessageButton.
    std::shared_ptr<DialogExObject> modal_dialog_message_;
    std::optional<std::uint32_t> dialog_message_result_;
    // view_holder renders a plain View attached straight to the GUI record —
    // no view dispatcher involved.
    std::shared_ptr<ViewHolderObject> view_holder_;
    void set_canvas_pixel(CanvasObject& canvas, std::int32_t x, std::int32_t y);
    u8g2::Font active_font(const CanvasObject& canvas) const;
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
    void draw_rframe_host(CanvasObject& canvas, std::int32_t x, std::int32_t y,
        std::uint32_t w, std::uint32_t h, std::uint32_t radius);
    void draw_scrollbar(CanvasObject& canvas, std::uint32_t position, std::uint32_t count);
    // Decodes frame zero of a builtin firmware icon (cached — the keyboard
    // repaints the same icons every frame).
    std::optional<DecodedIcon> decode_builtin_icon(const char* name);
    bool handle_submenu_input_host(SubmenuObject& submenu, InputKey key, InputType type);
    std::shared_ptr<ViewDispatcherObject> active_dispatcher();

    // Virtual milliseconds of the latest pump tick — host widgets with
    // firmware timer behavior (the validator overlay autohide) read it;
    // pump_redraw refreshes it every slice.
    std::uint32_t current_tick_ = 0;

    HandleTable* handles_;
    GuestWorkQueue* work_queue_;
    GuestHeap* heap_;
    const VirtualFilesystem* vfs_ = nullptr;
    GuestInvoker* invoker_ = nullptr;
    DirectoryLister directory_lister_;
    StringWriter string_writer_;
    StringReader string_reader_;
    struct InputResultMeta {
        InputKey key;
        InputType type;
        std::uint32_t dispatcher_handle;
        // View-stack propagation continuation: when the guest input callback
        // at one stack level completes unconsumed, delivery resumes at
        // resume_index and walks further down, mirroring the downward loop
        // in firmware view_stack_input. stack_handle == 0 means no
        // continuation.
        std::uint32_t stack_handle = 0;
        std::int32_t resume_index = -1;
    };
    std::map<CallbackResult*, InputResultMeta> input_result_meta_;
    std::map<CallbackResult*, std::uint32_t> navigation_result_meta_;
    std::vector<std::shared_ptr<CallbackResult>> pending_input_results_;
    std::vector<std::shared_ptr<CallbackResult>> pending_navigation_results_;
    std::uint32_t attached_dispatcher_ = 0;
    MonoFramebuffer framebuffer_;
    std::uint32_t direct_draw_handle_ = 0;
    std::uint32_t canvas_handle_ = 0;
    std::uint32_t last_submenu_handle_ = 0;
    // Guest pointer of an app-embedded `struct Submenu` -> SubmenuObject handle
    // (firmware-internal apps embed the widget instead of submenu_alloc).
    std::map<std::uint32_t, std::uint32_t> embedded_submenu_map_;
    std::uint32_t resolve_submenu_handle(std::uint32_t value);
    std::map<std::uint32_t, std::uint32_t> embedded_popup_map_;
    std::uint32_t resolve_popup_handle(std::uint32_t value);
    // struct View guest pointer -> ViewObject handle, for apps passing
    // dereferenced materialized view pointers back into view_* APIs.
    std::map<std::uint32_t, std::uint32_t> view_ptr_map_;
    // Per-font materialized CanvasFontParameters blocks.
    std::map<std::uint32_t, std::uint32_t> font_params_ptrs_;
    // Guest-facing mirror of the framebuffer for canvas_get_buffer apps
    // (Arduboy ports and framebuffer hackers read/write it raw).
    GuestPtr guest_canvas_buffer_{0};
    bool guest_buffer_active_ = false;
    // Merges whichever buffer Canvas+0x34 names (guest mirror or a swapped
    // app-owned framebuffer) back into the host framebuffer.
    void merge_framebuffer_source(GuestMemory& memory);
    // Materialized `struct Canvas` for firmware-internal API consumers
    // (Arduboy-family runtimes, doom-style ports): they read the u8g2
    // framebuffer pointer at Canvas+0x34 and blit raw bytes into it without
    // calling canvas_commit. canvas_arg() hands the guest this pointer in
    // draw callbacks and from direct_draw_acquire.
    GuestPtr canvas_struct_{0};
    // Last fully-completed frame — what the physical display would show.
    // framebuffer_ itself can be mid-clear when a draw work item is in
    // flight, so dumps/UI read this snapshot instead.
    MonoFramebuffer published_frame_;
    bool has_published_frame_ = false;
    // gui_add_framebuffer_callback registrations: (function ptr, context).
    // Firmware runs every registered callback each frame on the compositor
    // canvas — raw-blitting apps (arduboy-family) do all drawing there.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> framebuffer_callbacks_;
    // Per-draw mirror bookkeeping: the draw item's prepare hook snapshots the
    // host framebuffer into the guest mirror; the finish hook copies back
    // only the bytes the guest modified.
    // Last framebuffer state published into the guest mirror buffer; the
    // from_guest sync diff-merges against it so stale mirror bytes never
    // clobber host-side canvas_* drawing.
    std::vector<std::byte> guest_fb_baseline_;
    std::uint32_t input_sequence_ = 0;
    // Boot-time input buffer, modeling firmware's gui input_queue: key events
    // arriving before any consumer attaches (dispatcher/viewport) are not
    // dropped but queued, then replayed once routing exists. Bounded like the
    // firmware queue.
    std::deque<std::pair<InputKey, InputType>> pending_input_events_;
    bool draining_input_ = false;
    std::uint32_t active_input_viewport_ = 0;
    // Synthetic-thunk addresses planted in materialized dispatcher ViewPorts.
    std::uint32_t dispatcher_draw_thunk_ = 0;
    std::uint32_t dispatcher_input_thunk_ = 0;
    // Materialized-struct translations: dispatcher struct ptr -> handle, and
    // dispatcher-internal view_port struct ptr -> dispatcher handle.
    std::map<std::uint32_t, std::uint32_t> dispatcher_ptr_map_;
    std::map<std::uint32_t, std::uint32_t> dispatcher_view_port_map_;
};

} // namespace narval
