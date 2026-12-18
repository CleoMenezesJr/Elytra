/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Function.h>
#include <AK/Weakable.h>
#include <AK/kmalloc.h>
#include <adwaita.h>

namespace Ladybird {

class BrowserWindow;
class Tab;

// One screenshot, as GNOME Web takes it: the page's frame stays still under a dimmed overlay, where the user drags
// over the part to capture, or picks the visible area or the whole page, and the capture is then shown to copy or save.
class ScreenshotSession : public Weakable<ScreenshotSession> {
public:
    AK_ALLOC_WITH_KMALLOC;

    ScreenshotSession(BrowserWindow&, Tab&);
    ~ScreenshotSession();

    void start();
    // Ends the session at once, without a capture.
    void cancel();

    Tab& tab() const { return m_tab; }

    // The session is over, and may be destroyed once the handler returns.
    Function<void()> on_finished;

    // Set before the session starts, the session picks a website issue report's screenshot, as the Qt frontend does: the
    // selection or the visible area, or none. The handler is called once, before on_finished, with chosen false when
    // the user cancelled, and with no texture when they went on without a screenshot.
    Function<void(bool chosen, GdkTexture*)> on_report_screenshot;

private:
    enum class Kind : u8 {
        VisibleArea,
        SelectedArea,
    };

    void frame_snapshot_ready(GdkTexture*);
    void add_overlay();
    void add_toolbar();
    void leave_page(Function<void()> after);
    void teardown_page();
    void finish();
    void fail(char const* message);
    void capture(Kind, graphene_rect_t const& selection = {});
    void capture_full_page();
    void continue_without_screenshot();
    void report_screenshot(bool chosen, GdkTexture*);

    static void draw_selection(GtkDrawingArea*, cairo_t*, int width, int height, gpointer);
    graphene_rect_t selection_rect() const;

    BrowserWindow& m_window;
    Tab& m_tab;
    GdkTexture* m_frame { nullptr };
    GtkWidget* m_overlay { nullptr };
    GtkWidget* m_selection_area { nullptr };
    GtkWidget* m_toolbar { nullptr };
    GtkEventController* m_key_controller { nullptr };
    AdwToast* m_hint_toast { nullptr };

    bool m_dragging { false };
    double m_drag_start_x { 0 };
    double m_drag_start_y { 0 };
    double m_drag_x { 0 };
    double m_drag_y { 0 };

    bool m_leaving { false };
    bool m_finished { false };
};

// Shows the capture with what can be done with it: copy it, save it, or take another one.
void show_screenshot_preview(BrowserWindow&, GdkTexture*, char const* heading, ByteString const& suggested_filename);

}
