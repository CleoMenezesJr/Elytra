/*
 * Copyright (c) 2026, Johan Dahlin <jdahlin@gmail.com>
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/HashMap.h>
#include <AK/RefCounted.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/LinuxDmaBufHandle.h>
#include <LibWebCommon/HTML/SelectItem.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <UI/Gtk/WaylandPointerLock.h>
#include <UI/Gtk/Widgets/LadybirdWebView.h>
#include <UI/Qt/RemoteView.h>

#include <gtk/gtk.h>

namespace Ladybird {

class MenuBuilder;

// A view of a page that the Hub hosts, shown in a GTK widget. The view copies each frame that the Compositor presents
// into a texture for GTK to draw.
// The backing stores in GPU memory that the textures GTK still holds show, and the releases to the page that wait for
// them. Shared with the textures, which can outlive their view.
struct GpuTextureHolds : public RefCounted<GpuTextureHolds> {
    HashMap<i32, int> texture_counts;
    HashMap<i32, u64> releases_waiting;
    bool view_is_gone { false };
};

class WebContentView final : public RemoteView {
public:
    AK_ALLOC_WITH_KMALLOC;

    WebContentView(Optional<u64> hub_view_id, WebView::IsPrivate);
    virtual ~WebContentView() override;

    GtkWidget* widget() const { return GTK_WIDGET(m_widget); }

    void snapshot(GtkSnapshot*);
    void did_allocate(int width, int height);
    void did_change_scale_factor();
    // The page sees the press of the primary button end without a click, as when the window takes it over to move.
    void cancel_mouse_press();
    void update_display();
    void did_change_focus(bool has_focus);
    void did_move_pointer_to(double x, double y)
    {
        m_last_pointer_x = x;
        m_last_pointer_y = y;
    }
    void did_change_mapped(bool mapped);

    void enqueue_native_event(Web::MouseEvent::Type, double x, double y, unsigned button, GdkModifierType, int click_count);
    void enqueue_native_event(Web::KeyEvent::Type, guint keyval, guint keycode, GdkModifierType, Optional<u32> typed_code_point = {});
    // A key goes through the input method first, which may take it to compose text, as with a dead key.
    void handle_key_event(GtkEventControllerKey*, Web::KeyEvent::Type, guint keyval, guint keycode, GdkModifierType);
    void enqueue_scroll_event(double x, double y, double dx, double dy, GdkScrollUnit, GdkModifierType);
    // A pinch of the touchpad zooms the page, by a scale relative to the last step of the pinch.
    void enqueue_pinch_event(double x, double y, double scale_delta, bool continues_gesture, GdkModifierType);

    // Two fingers that scroll sideways past what the page can scroll go back or forward in its history, as in GNOME Web.
    void begin_scroll_gesture();
    void end_scroll_gesture();
    // How far the fingers went towards going back (below 0) or forward (above 0), where 1 is far enough, and 0 once the
    // gesture is over.
    Function<void(double progress)> on_swipe_progress;

    // The site that holds the pointer, which the window tells the user of, or none.
    Optional<String> const& pointer_lock_host() const { return m_pointer_lock_host; }
    bool pointer_is_locked() const { return m_pointer_lock_host.has_value(); }
    Function<void()> on_pointer_lock_changed;

    // A menu of the page's, at a point of it in device pixels. Its items are the actions of the "context" prefix.
    void show_context_menu(MenuBuilder&, Gfx::IntPoint device_position);

    // A key the page did not take, which the window's shortcuts may then.
    Function<void(guint keyval, GdkModifierType)> on_unhandled_key;
    // Links and files the user dropped on the page, which the page did not take for itself.
    Function<void(Vector<URL::URL> const&)> on_urls_dropped;

private:
    // ^RemoteView
    virtual void did_request_context_menu(WebView::ContextMenuRequest const&) override;
    virtual Optional<ScreenRects> screen_rects() const override;
    virtual void update_zoom() override;

    static Hub::View::InitialState initial_state_for(GtkWidget*, WebView::IsPrivate);
    static Core::AnonymousBuffer system_theme();
    void update_theme();
    void update_cursor(Gfx::Cursor const&);
    double scale_factor() const;
    void update_texture(Gfx::Bitmap const&, Gfx::IntSize);
    bool update_texture_from_gpu_memory(Gfx::LinuxDmaBufHandle const&, i32 bitmap_id, Gfx::IntSize);
    virtual void release_backing_store(u64 page_id, i32 bitmap_id) override;

    // Shows a menu at a point of the page, given in device pixels, as a popover of the view's widget.
    GtkWidget* show_popover_menu(GMenuModel*, GActionGroup*, char const* prefix, Gfx::IntPoint);
    // The menu points at the rect, below it where it fits and above it otherwise, as wide as the rect if it takes its
    // width.
    GtkWidget* show_popover_menu(GMenuModel*, GActionGroup*, char const* prefix, Gfx::IntRect, bool takes_width);
    void close_popover_menu(GtkWidget*&);

    void show_validation_message(Gfx::IntPoint device_position, Utf16String const& message);
    void hide_validation_message();

    void lock_pointer(String host);
    void unlock_pointer();
    // The view lets go of the pointer at once, as when it loses the focus, and the page hears of it later.
    void give_up_pointer_lock();
    void enqueue_locked_pointer_event(Web::MouseEvent, double dx, double dy);

    void show_select_dropdown(u64 request_id, Gfx::IntRect select_rect, Vector<Web::HTML::SelectItem> const&);
    void show_data_list_suggestions(u64 request_id, Gfx::IntRect input_rect, Vector<Web::HTML::SelectItem> const&);
    void hide_data_list_suggestions();
    // The page hears once of the suggestions that it asked to show: the one the user picked, if any.
    void dismiss_data_list_suggestions(Optional<u32> choice);
    void select_dropdown_did_close();

    LadybirdWebView* m_widget { nullptr };
    Web::DevicePixelSize m_viewport_size;
    // The monitor the view last told the Hub of, and its refresh rate.
    Optional<u64> m_monitor_display_id;
    double m_monitor_refresh_rate { 0 };
    double m_last_pointer_x { 0 };
    double m_last_pointer_y { 0 };

    void did_finish_handling_scroll(Web::MouseEvent const&, Web::EventResult);
    bool m_in_scroll_gesture { false };
    bool m_swipe_is_ours { false };
    void swipe_by(double dx);
    double m_last_scroll_x { 0 };
    double m_last_scroll_y { 0 };
    double m_swipe_distance { 0 };

    // NB: The Compositor paints into a backing store again once another is presented, so a texture of a frame in CPU
    //     memory holds a copy, and one of a frame in GPU memory keeps its backing store from the Compositor.
    GdkTexture* m_texture { nullptr };
    void const* m_texture_source { nullptr };
    NonnullRefPtr<GpuTextureHolds> m_gpu_texture_holds { adopt_ref(*new GpuTextureHolds) };
    // Set once GTK could not show a frame from GPU memory, after which the view asks for frames in CPU memory.
    bool m_gpu_memory_failed { false };
    Gfx::IntSize m_texture_size;
    bool m_texture_is_stale { true };

    gulong m_style_manager_handler { 0 };
    gulong m_accent_color_handler { 0 };

    void update_input_method();
    void input_method_committed(char const* text);
    void input_method_preedit_changed();
    bool input_method_retrieve_surrounding();
    bool input_method_delete_surrounding(int offset, int n_chars);

    void setup_drop_target();
    void enqueue_drag_event(Web::DragEvent::Type, Vector<Web::HTML::SelectedFile> = {}, OwnPtr<Web::BrowserInputData> = {});

    // NB: GTK hands over what is dragged only some time after the drag comes in, and the page hears of the drag from then.
    bool m_drag_has_started { false };
    double m_drag_x { 0 };
    double m_drag_y { 0 };

    GtkIMContext* m_im_context { nullptr };
    // What the input method committed while it looked at the key being handled, which goes with that key.
    bool m_is_filtering_key { false };
    Optional<ByteString> m_text_committed_while_filtering;
    bool m_has_preedit { false };

    OwnPtr<WaylandPointerLock> m_pointer_lock;
    Optional<String> m_pointer_lock_host;
    u64 m_pointer_lock_number { 0 };
    // Where the pointer was when the page locked it, in the widget's coordinates, which every event of the locked
    // pointer happens at.
    double m_pointer_lock_x { 0 };
    double m_pointer_lock_y { 0 };

    GtkWidget* m_validation_message { nullptr };
    guint m_validation_message_timeout { 0 };

    GtkWidget* m_context_menu { nullptr };
    GtkWidget* m_select_dropdown { nullptr };
    // The request that the dropdown on display answers, once the user picks an option or closes it.
    Optional<u64> m_select_dropdown_request_id;
    Optional<u32> m_select_dropdown_choice;
    GtkWidget* m_data_list_popover { nullptr };
    GtkListBox* m_data_list { nullptr };
    Optional<u64> m_data_list_request_id;
};

}
