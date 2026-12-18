/*
 * Copyright (c) 2026, Johan Dahlin <jdahlin@gmail.com>
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Gtk/WebContentView.h>
#include <UI/Gtk/Widgets/LadybirdWebView.h>

struct LadybirdWebView {
    GtkWidget parent_instance;
    // NB: The view owns the widget, and is gone before the widget is.
    Ladybird::WebContentView* impl;
    double pointer_x;
    double pointer_y;
    // The scale of the pinch at its last step, as GTK gives it from the start of the pinch.
    double pinch_scale;
};

struct LadybirdWebViewClass {
    GtkWidgetClass parent_class;
};

G_DEFINE_FINAL_TYPE(LadybirdWebView, ladybird_web_view, GTK_TYPE_WIDGET)

static void ladybird_web_view_snapshot(GtkWidget* widget, GtkSnapshot* snapshot)
{
    if (auto* impl = LADYBIRD_WEB_VIEW(widget)->impl)
        impl->snapshot(snapshot);
}

static void ladybird_web_view_measure(GtkWidget*, GtkOrientation, int, int* minimum, int* natural, int* minimum_baseline, int* natural_baseline)
{
    // NB: A page fits any size, and the window decides on one.
    *minimum = 0;
    *natural = 0;
    *minimum_baseline = -1;
    *natural_baseline = -1;
}

static void ladybird_web_view_size_allocate(GtkWidget* widget, int width, int height, int)
{
    if (auto* impl = LADYBIRD_WEB_VIEW(widget)->impl)
        impl->did_allocate(width, height);
    // NB: The menus, pickers and prompts of the page are popovers of this widget, which GTK places only as their parent
    //     allocates them.
    for (auto* child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child)) {
        if (GTK_IS_POPOVER(child))
            gtk_popover_present(GTK_POPOVER(child));
    }
}

static void ladybird_web_view_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(ladybird_web_view_parent_class)->map(widget);
    if (auto* impl = LADYBIRD_WEB_VIEW(widget)->impl)
        impl->did_change_mapped(true);
}

static void ladybird_web_view_unmap(GtkWidget* widget)
{
    if (auto* impl = LADYBIRD_WEB_VIEW(widget)->impl)
        impl->did_change_mapped(false);
    GTK_WIDGET_CLASS(ladybird_web_view_parent_class)->unmap(widget);
}

static void ladybird_web_view_dispose(GObject* object)
{
    // NB: A popover still open as the widget goes leaves along with it.
    auto* widget = GTK_WIDGET(object);
    while (auto* child = gtk_widget_get_first_child(widget))
        gtk_widget_unparent(child);
    G_OBJECT_CLASS(ladybird_web_view_parent_class)->dispose(object);
}

static void ladybird_web_view_class_init(LadybirdWebViewClass* klass)
{
    G_OBJECT_CLASS(klass)->dispose = ladybird_web_view_dispose;
    auto* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->snapshot = ladybird_web_view_snapshot;
    widget_class->measure = ladybird_web_view_measure;
    widget_class->size_allocate = ladybird_web_view_size_allocate;
    widget_class->map = ladybird_web_view_map;
    widget_class->unmap = ladybird_web_view_unmap;
    gtk_widget_class_set_css_name(widget_class, "ladybird-web-view");
    gtk_widget_class_set_accessible_role(widget_class, GTK_ACCESSIBLE_ROLE_DOCUMENT);
}

static Ladybird::WebContentView* impl_of(gpointer user_data)
{
    return LADYBIRD_WEB_VIEW(user_data)->impl;
}

static gboolean on_key_pressed(GtkEventControllerKey* controller, guint keyval, guint keycode, GdkModifierType state, gpointer user_data)
{
    auto* impl = impl_of(user_data);
    if (!impl)
        return GDK_EVENT_PROPAGATE;
    if (impl->is_node_picker_active()) {
        if (keyval == GDK_KEY_Escape)
            impl->node_picker_cancel();
        return GDK_EVENT_STOP;
    }
    // NB: The page gets every key first. What it does not take goes on to the window's shortcuts afterwards.
    impl->handle_key_event(controller, Web::KeyEvent::Type::KeyDown, keyval, keycode, state);
    return GDK_EVENT_STOP;
}

static void on_key_released(GtkEventControllerKey* controller, guint keyval, guint keycode, GdkModifierType state, gpointer user_data)
{
    auto* impl = impl_of(user_data);
    if (!impl || impl->is_node_picker_active())
        return;
    impl->handle_key_event(controller, Web::KeyEvent::Type::KeyUp, keyval, keycode, state);
}

static void on_pressed(GtkGestureClick* gesture, gint n_press, gdouble x, gdouble y, gpointer user_data)
{
    auto* impl = impl_of(user_data);
    if (!impl)
        return;
    gtk_widget_grab_focus(GTK_WIDGET(user_data));

    auto button = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(gesture));
    auto state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(gesture));
    gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);

    if (impl->is_node_picker_active()) {
        if (button == GDK_BUTTON_PRIMARY) {
            auto position = Web::DevicePixelPoint { static_cast<int>(x * impl->device_pixel_ratio()), static_cast<int>(y * impl->device_pixel_ratio()) };
            if (state & GDK_CONTROL_MASK)
                impl->node_picker_preview(position);
            else
                impl->node_picker_pick(position);
        }
        return;
    }

    // The mouse's back and forward buttons go through the history, as in every GNOME browser.
    if (button == 8) {
        impl->traverse_the_history_by_delta(-1);
        return;
    }
    if (button == 9) {
        impl->traverse_the_history_by_delta(1);
        return;
    }

    impl->enqueue_native_event(Web::MouseEvent::Type::MouseDown, x, y, button, state, n_press);
}

static void on_released(GtkGestureClick* gesture, gint n_press, gdouble x, gdouble y, gpointer user_data)
{
    auto* impl = impl_of(user_data);
    if (!impl || impl->is_node_picker_active())
        return;
    auto button = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(gesture));
    if (button == 8 || button == 9)
        return;
    auto state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(gesture));
    impl->enqueue_native_event(Web::MouseEvent::Type::MouseUp, x, y, button, state, n_press);
}

static void on_motion(GtkEventControllerMotion* controller, gdouble x, gdouble y, gpointer user_data)
{
    auto* self = LADYBIRD_WEB_VIEW(user_data);
    auto* impl = self->impl;
    if (!impl)
        return;
    // NB: A locked pointer stays where it was locked, which the cursor of a compositor that holds it does too.
    if (!impl->pointer_is_locked()) {
        self->pointer_x = x;
        self->pointer_y = y;
        impl->did_move_pointer_to(x, y);
    }
    if (impl->is_node_picker_active()) {
        impl->node_picker_hover({ static_cast<int>(x * impl->device_pixel_ratio()), static_cast<int>(y * impl->device_pixel_ratio()) });
        return;
    }
    auto state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(controller));
    impl->enqueue_native_event(Web::MouseEvent::Type::MouseMove, x, y, 0, state, 0);
}

static void on_leave(GtkEventControllerMotion*, gpointer user_data)
{
    auto* impl = impl_of(user_data);
    if (!impl || impl->is_node_picker_active())
        return;
    impl->enqueue_native_event(Web::MouseEvent::Type::MouseLeave, 0, 0, 0, static_cast<GdkModifierType>(0), 0);
}

static gboolean on_scroll(GtkEventControllerScroll* controller, gdouble dx, gdouble dy, gpointer user_data)
{
    auto* self = LADYBIRD_WEB_VIEW(user_data);
    auto* impl = self->impl;
    if (!impl)
        return GDK_EVENT_PROPAGATE;
    if (impl->is_node_picker_active())
        return GDK_EVENT_STOP;

    auto state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(controller));
    auto unit = gtk_event_controller_scroll_get_unit(controller);
    // NB: Scroll events carry no position, so they happen where the pointer last moved to.
    impl->enqueue_scroll_event(self->pointer_x, self->pointer_y, dx, dy, unit, state);
    return GDK_EVENT_STOP;
}

static void on_pinch_begin(GtkGesture*, GdkEventSequence*, gpointer user_data)
{
    LADYBIRD_WEB_VIEW(user_data)->pinch_scale = 1;
}

static void on_pinch_scale_changed(GtkGestureZoom* gesture, double scale, gpointer user_data)
{
    auto* self = LADYBIRD_WEB_VIEW(user_data);
    auto* impl = self->impl;
    if (!impl || scale <= 0 || self->pinch_scale <= 0)
        return;

    double x = self->pointer_x;
    double y = self->pointer_y;
    gtk_gesture_get_bounding_box_center(GTK_GESTURE(gesture), &x, &y);
    auto state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(gesture));
    auto continues_gesture = self->pinch_scale != 1;
    impl->enqueue_pinch_event(x, y, scale / self->pinch_scale - 1, continues_gesture, state);
    self->pinch_scale = scale;
}

static void ladybird_web_view_init(LadybirdWebView* self)
{
    auto* widget = GTK_WIDGET(self);
    gtk_widget_set_focusable(widget, TRUE);
    gtk_widget_set_hexpand(widget, TRUE);
    gtk_widget_set_vexpand(widget, TRUE);

    g_signal_connect_swapped(widget, "notify::scale-factor", G_CALLBACK(+[](LadybirdWebView* self, GParamSpec*) {
        if (self->impl)
            self->impl->did_change_scale_factor();
    }),
        self);

    auto* focus = gtk_event_controller_focus_new();
    g_signal_connect_swapped(focus, "enter", G_CALLBACK(+[](LadybirdWebView* self) {
        if (self->impl)
            self->impl->did_change_focus(true);
    }),
        self);
    g_signal_connect_swapped(focus, "leave", G_CALLBACK(+[](LadybirdWebView* self) {
        if (self->impl)
            self->impl->did_change_focus(false);
    }),
        self);
    gtk_widget_add_controller(widget, focus);

    auto* keys = gtk_event_controller_key_new();
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key_pressed), self);
    g_signal_connect(keys, "key-released", G_CALLBACK(on_key_released), self);
    gtk_widget_add_controller(widget, keys);

    auto* click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 0);
    g_signal_connect(click, "pressed", G_CALLBACK(on_pressed), self);
    g_signal_connect(click, "released", G_CALLBACK(on_released), self);
    gtk_widget_add_controller(widget, GTK_EVENT_CONTROLLER(click));

    auto* motion = gtk_event_controller_motion_new();
    g_signal_connect(motion, "motion", G_CALLBACK(on_motion), self);
    g_signal_connect(motion, "leave", G_CALLBACK(on_leave), self);
    gtk_widget_add_controller(widget, motion);

    auto* scroll = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES);
    g_signal_connect(scroll, "scroll", G_CALLBACK(on_scroll), self);
    // NB: Only a touchpad begins and ends its scrolls, and only its scrolls can go back or forward.
    g_signal_connect_swapped(scroll, "scroll-begin", G_CALLBACK(+[](LadybirdWebView* self) {
        if (self->impl)
            self->impl->begin_scroll_gesture();
    }),
        self);
    g_signal_connect_swapped(scroll, "scroll-end", G_CALLBACK(+[](LadybirdWebView* self) {
        if (self->impl)
            self->impl->end_scroll_gesture();
    }),
        self);
    gtk_widget_add_controller(widget, scroll);

    auto* zoom = gtk_gesture_zoom_new();
    g_signal_connect(zoom, "begin", G_CALLBACK(on_pinch_begin), self);
    g_signal_connect(zoom, "scale-changed", G_CALLBACK(on_pinch_scale_changed), self);
    gtk_widget_add_controller(widget, GTK_EVENT_CONTROLLER(zoom));
}

LadybirdWebView* ladybird_web_view_new()
{
    return LADYBIRD_WEB_VIEW(g_object_new(LADYBIRD_TYPE_WEB_VIEW, nullptr));
}

void ladybird_web_view_set_impl(LadybirdWebView* self, Ladybird::WebContentView* impl)
{
    self->impl = impl;
}

Ladybird::WebContentView* ladybird_web_view_get_impl(LadybirdWebView* self)
{
    return self->impl;
}
