/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCompositing/PictureInPictureControls.h>
#include <UI/Gtk/PictureInPictureWindow.h>
#include <UI/Gtk/WebContentView.h>

#include <adwaita.h>

namespace Ladybird {

// The size of the monitor that a widget's window is on, in logical pixels.
static Gfx::IntSize monitor_size_of(GtkWidget* widget)
{
    auto* native = gtk_widget_get_native(widget);
    auto* surface = native ? gtk_native_get_surface(native) : nullptr;
    auto* display = gtk_widget_get_display(widget);
    auto* monitor = surface ? gdk_display_get_monitor_at_surface(display, surface) : nullptr;
    if (!monitor) {
        auto* monitors = gdk_display_get_monitors(display);
        if (g_list_model_get_n_items(monitors) > 0) {
            monitor = GDK_MONITOR(g_list_model_get_item(monitors, 0));
            g_object_unref(monitor);
        }
    }
    if (!monitor)
        return { 1280, 720 };
    GdkRectangle geometry;
    gdk_monitor_get_geometry(monitor, &geometry);
    return { geometry.width, geometry.height };
}

// A window that shows only the video, with the rounded corners of a GNOME window and no header bar, as in the Qt
// frontend. It is moved by dragging the video, and resized from its edges.
// NB: Wayland lets a window neither stay above the others nor say where it goes, so the user keeps it on top from its
//     window menu, and the desktop places it.
class PictureInPictureWindow final : public WebView::PictureInPictureWindow {
public:
    AK_ALLOC_WITH_KMALLOC;

    PictureInPictureWindow(RemoteView const& owner_view, u64 view_id, Gfx::IntSize video_size)
        : m_owner_view_id(owner_view.view_id())
    {
        m_view = make<WebContentView>(view_id, owner_view.is_private());

        m_window = GTK_WINDOW(adw_window_new());
        g_object_ref_sink(m_window);
        gtk_window_set_title(m_window, "Picture-in-Picture");
        adw_window_set_content(ADW_WINDOW(m_window), m_view->widget());

        // The page lays out a new window size only once its main thread is free, so until then its last frame is scaled
        // to keep the video filling the window.
        m_view->set_scales_frames_to_fit(true);
        m_view->enable_picture_in_picture_controls();
        m_view->on_picture_in_picture_control_activated = [this](auto control) {
            switch (control) {
            case Compositing::PictureInPictureControl::BackToTab:
                go_back_to_tab();
                break;
            case Compositing::PictureInPictureControl::Close:
                if (on_close)
                    on_close(VideoKeepsPlaying::No);
                break;
            }
        };
        auto handled_before = move(m_view->on_finish_handling_mouse_event);
        m_view->on_finish_handling_mouse_event = [this, handled_before = move(handled_before)](Web::MouseEvent const& event, Web::EventResult result) {
            if (handled_before)
                handled_before(event, result);
            if (event.type == Web::MouseEvent::Type::MouseDown)
                page_did_handle_press(result);
        };

        auto* owner_widget = static_cast<WebContentView const&>(owner_view).widget();
        auto size = initial_size(video_size, monitor_size_of(owner_widget));
        gtk_window_set_default_size(m_window, size.width(), size.height());
        set_size_limits(video_size);

        // NB: Closing only asks the page to leave Picture-in-Picture, after which the window goes with its page.
        g_signal_connect_swapped(m_window, "close-request", G_CALLBACK(+[](PictureInPictureWindow* self) -> gboolean {
            if (self->on_close)
                self->on_close(VideoKeepsPlaying::No);
            return TRUE;
        }),
            this);
        auto on_size_change = G_CALLBACK(+[](PictureInPictureWindow* self, GParamSpec*) {
            if (self->on_resize)
                self->on_resize(self->size());
        });
        g_signal_connect_swapped(m_window, "notify::default-width", on_size_change, this);
        g_signal_connect_swapped(m_window, "notify::default-height", on_size_change, this);

        // NB: The window sees each press before the page does, without taking it, so that a drag can move the window.
        auto* presses = gtk_event_controller_legacy_new();
        gtk_event_controller_set_propagation_phase(presses, GTK_PHASE_CAPTURE);
        g_signal_connect_swapped(presses, "event", G_CALLBACK(+[](PictureInPictureWindow* self, GdkEvent* event) -> gboolean {
            return self->handle_event(event);
        }),
            this);
        gtk_widget_add_controller(GTK_WIDGET(m_window), presses);

        gtk_window_present(m_window);
    }

    virtual ~PictureInPictureWindow() override
    {
        g_signal_handlers_disconnect_by_data(m_window, this);
        gtk_window_destroy(m_window);
        g_object_unref(m_window);
    }

    virtual Gfx::IntSize size() const override
    {
        int width = 0;
        int height = 0;
        gtk_window_get_default_size(m_window, &width, &height);
        return { width, height };
    }

    virtual String handle() const override { return m_view->handle(); }

    virtual void hide() override { gtk_widget_set_visible(GTK_WIDGET(m_window), FALSE); }

    virtual void set_video_size(Gfx::IntSize video_size) override
    {
        auto monitor_size = monitor_size_of(GTK_WIDGET(m_window));
        set_size_limits(video_size);
        auto new_size = size_for_video_size(size(), video_size, monitor_size);
        if (new_size != size())
            gtk_window_set_default_size(m_window, new_size.width(), new_size.height());
    }

private:
    // NB: Wayland has no hint for a window's aspect ratio, nor GTK for its largest size, so the window takes its video's
    //     shape when it opens or the shape changes, and is never smaller than suits the video.
    void set_size_limits(Gfx::IntSize video_size)
    {
        auto minimum = minimum_size(video_size);
        gtk_widget_set_size_request(m_view->widget(), minimum.width(), minimum.height());
    }

    // The window belongs to the tab it was opened from, which comes forward with its window to play the video there.
    void go_back_to_tab()
    {
        if (auto* owner = RemoteView::find(m_owner_view_id); owner && owner->on_activate_tab)
            owner->on_activate_tab();
        if (on_close)
            on_close(VideoKeepsPlaying::Yes);
    }

    // A drag moves the window, unless the page claims the press that starts it, as its media controls do to scrub. Every
    // press reaches the page, and a drag waits until the page has handled its press rather than guess while it is busy.
    gboolean handle_event(GdkEvent* event)
    {
        double x = 0;
        double y = 0;
        gdk_event_get_position(event, &x, &y);
        switch (gdk_event_get_event_type(event)) {
        case GDK_BUTTON_PRESS:
            if (gdk_button_event_get_button(event) != GDK_BUTTON_PRIMARY)
                return FALSE;
            m_press = Press { .x = x, .y = y, .device = gdk_event_get_device(event), .time = gdk_event_get_time(event), .claim = PressClaim::Unknown, .is_moving_window = false };
            return FALSE;
        case GDK_MOTION_NOTIFY: {
            if (!m_press.has_value())
                return FALSE;
            if (m_press->is_moving_window)
                return TRUE;
            if (m_press->claim != PressClaim::Window)
                return FALSE;
            int threshold = 8;
            g_object_get(gtk_widget_get_settings(GTK_WIDGET(m_window)), "gtk-dnd-drag-threshold", &threshold, nullptr);
            if (AK::abs(x - m_press->x) + AK::abs(y - m_press->y) < threshold)
                return FALSE;
            m_press->is_moving_window = true;
            // The window takes the press over, so the page sees it cancelled.
            m_view->cancel_mouse_press();
            if (auto* surface = gtk_native_get_surface(GTK_NATIVE(m_window)); surface && GDK_IS_TOPLEVEL(surface))
                gdk_toplevel_begin_move(GDK_TOPLEVEL(surface), m_press->device, GDK_BUTTON_PRIMARY, m_press->x, m_press->y, m_press->time);
            return TRUE;
        }
        case GDK_BUTTON_RELEASE: {
            // The page's press was cancelled once it moved the window, so the page does not see it end.
            auto press_moved_window = m_press.has_value() && m_press->is_moving_window;
            m_press.clear();
            return press_moved_window;
        }
        default:
            return FALSE;
        }
    }

    void page_did_handle_press(Web::EventResult result)
    {
        if (!m_press.has_value() || m_press->claim != PressClaim::Unknown)
            return;
        // A press that runs its default actions is handled too, so only one the page cancelled is claimed.
        m_press->claim = result == Web::EventResult::Cancelled ? PressClaim::Page : PressClaim::Window;
    }

    enum class PressClaim : u8 {
        Unknown,
        Page,
        Window,
    };
    struct Press {
        double x { 0 };
        double y { 0 };
        GdkDevice* device { nullptr };
        guint32 time { 0 };
        PressClaim claim { PressClaim::Unknown };
        bool is_moving_window { false };
    };

    u64 m_owner_view_id { 0 };
    OwnPtr<WebContentView> m_view;
    GtkWindow* m_window { nullptr };
    Optional<Press> m_press;
};

NonnullOwnPtr<WebView::PictureInPictureWindow> create_picture_in_picture_window(RemoteView const& owner_view, u64 view_id, Gfx::IntSize video_size)
{
    return make<PictureInPictureWindow>(owner_view, view_id, video_size);
}

}
