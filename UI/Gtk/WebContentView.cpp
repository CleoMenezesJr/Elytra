/*
 * Copyright (c) 2026, Johan Dahlin <jdahlin@gmail.com>
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/Resource.h>
#include <LibGfx/Cursor.h>
#include <LibGfx/Palette.h>
#include <LibGfx/SharedImageBuffer.h>
#include <LibGfx/SystemTheme.h>
#include <LibURL/Parser.h>
#include <LibWebView/ContextMenuRequest.h>
#include <LibWebView/Utilities.h>
#include <LibCore/EventLoop.h>
#include <UI/Gtk/ContextMenu.h>
#include <UI/Gtk/Events.h>
#include <UI/Gtk/MenuBuilder.h>
#include <AK/Utf8View.h>
#include <UI/Gtk/WebContentView.h>
#include <UI/Qt/ApplicationCore.h>

#include <adwaita.h>
#include <unistd.h>

namespace Ladybird {

static GdkRGBA to_gdk_rgba(Gfx::Color color)
{
    return GdkRGBA {
        static_cast<float>(color.red()) / 255.0f,
        static_cast<float>(color.green()) / 255.0f,
        static_cast<float>(color.blue()) / 255.0f,
        static_cast<float>(color.alpha()) / 255.0f,
    };
}

static bool websites_prefer_dark()
{
    auto const& appearance = ApplicationCore::settings().appearance();
    auto preference = appearance.website_color_scheme;
    if (preference == WebView::ThemePreference::System)
        preference = appearance.interface_theme;
    switch (preference) {
    case WebView::ThemePreference::System:
        return adw_style_manager_get_dark(adw_style_manager_get_default());
    case WebView::ThemePreference::Light:
        return false;
    case WebView::ThemePreference::Dark:
        return true;
    }
    VERIFY_NOT_REACHED();
}

// The key that the page was sent, which the window's shortcuts get if the page does not take it.
struct DragData : Web::BrowserInputData {
    explicit DragData(Vector<URL::URL> urls)
        : urls(move(urls))
    {
    }

    Vector<URL::URL> urls;
};

struct KeyData : Web::BrowserInputData {
    KeyData(guint keyval, GdkModifierType state)
        : keyval(keyval)
        , state(state)
    {
    }

    guint keyval { 0 };
    GdkModifierType state {};
};

WebContentView::WebContentView(Optional<u64> hub_view_id, WebView::IsPrivate is_private)
    : RemoteView(hub_view_id, initial_state_for(nullptr, is_private))
    , m_widget(LADYBIRD_WEB_VIEW(g_object_ref_sink(ladybird_web_view_new())))
{
    ladybird_web_view_set_impl(m_widget, this);

    // NB: GTK shows frames in GPU memory as dma-buf textures, without copying them, where the display can import them.
    //     Elsewhere the Compositor copies them into CPU memory for GTK to upload.
    auto* dmabuf_formats = gdk_display_get_dmabuf_formats(gdk_display_get_default());
    if (!dmabuf_formats || gdk_dmabuf_formats_get_n_formats(dmabuf_formats) == 0) {
        m_gpu_memory_failed = true;
        set_presents_from_cpu_memory(true);
    }
    set_page_background_color_to_system_canvas(adw_style_manager_get_dark(adw_style_manager_get_default()));

    on_finish_handling_mouse_event = [this](Web::MouseEvent const& event, Web::EventResult result) {
        did_finish_handling_scroll(event, result);
    };

    on_ready_to_paint = [this] {
        m_texture_is_stale = true;
        gtk_widget_queue_draw(widget());
    };

    on_cursor_change = [this](Gfx::Cursor const& cursor) {
        update_cursor(cursor);
    };

    on_pointer_lock_change = [this](bool locked, String const& host) {
        if (locked)
            lock_pointer(host);
        else
            unlock_pointer();
    };

    // NB: GTK shows the title of what the pointer rests on once it rests there, as for any other widget's tooltip.
    on_enter_tooltip_area = [this](ByteString const& tooltip) {
        if (pointer_is_locked())
            return;
        gtk_widget_set_tooltip_text(widget(), tooltip.characters());
    };
    on_leave_tooltip_area = [this] {
        gtk_widget_set_tooltip_text(widget(), nullptr);
    };

    on_show_validation_message = [this](Gfx::IntPoint position, Utf16String const& message) {
        show_validation_message(position, message);
    };

    // NB: The options show in a menu of the system's, in the system's font, as the GNOME HIG has menus. The font size
    //     of the select is the page's look, which the Qt frontend copies into its own menu.
    on_request_select_dropdown = [this](u64 request_id, Gfx::IntRect select_rect, float, Vector<Web::HTML::SelectItem> items) {
        if (!items.is_empty() && items.first().has<Web::HTML::DataListSuggestion>()) {
            show_data_list_suggestions(request_id, select_rect, items);
            return;
        }
        show_select_dropdown(request_id, select_rect, items);
    };

    // NB: The page closes the dropdown, as when the select goes away, and so hears of no choice.
    on_close_select_dropdown = [this] {
        m_select_dropdown_request_id = {};
        close_popover_menu(m_select_dropdown);
        hide_data_list_suggestions();
    };

    setup_drop_target();
    on_finish_handling_drag_event = [this](Web::DragEvent const& event) {
        if (event.type != Web::DragEvent::Type::Drop || !event.browser_data || !on_urls_dropped)
            return;
        on_urls_dropped(as<DragData>(*event.browser_data).urls);
    };

    on_finish_handling_key_event = [this](Web::KeyEvent const& event) {
        if (event.type != Web::KeyEvent::Type::KeyDown || !event.browser_data || !on_unhandled_key)
            return;
        auto const& key_data = static_cast<KeyData const&>(*event.browser_data);
        on_unhandled_key(key_data.keyval, key_data.state);
    };

    // The input method composes text from keys, as with a dead key, a compose sequence or the IME of a language.
    m_im_context = gtk_im_multicontext_new();
    gtk_im_context_set_client_widget(m_im_context, widget());
    gtk_im_context_set_use_preedit(m_im_context, TRUE);
    g_signal_connect_swapped(m_im_context, "commit", G_CALLBACK(+[](WebContentView* self, char const* text) {
        self->input_method_committed(text);
    }),
        this);
    g_signal_connect_swapped(m_im_context, "preedit-changed", G_CALLBACK(+[](WebContentView* self) {
        self->input_method_preedit_changed();
    }),
        this);
    g_signal_connect_swapped(m_im_context, "retrieve-surrounding", G_CALLBACK(+[](WebContentView* self) -> gboolean {
        return self->input_method_retrieve_surrounding();
    }),
        this);
    g_signal_connect_swapped(m_im_context, "delete-surrounding", G_CALLBACK(+[](WebContentView* self, int offset, int n_chars) -> gboolean {
        return self->input_method_delete_surrounding(offset, n_chars);
    }),
        this);
    // NB: The page tells where its caret is and what is around it as they change, which the input method asks for.
    on_input_method_state_change = [this] {
        update_input_method();
    };

    m_style_manager_handler = g_signal_connect_swapped(adw_style_manager_get_default(), "notify::dark", G_CALLBACK(+[](WebContentView* self, GParamSpec*) {
        self->update_theme();
    }),
        this);
    m_accent_color_handler = g_signal_connect_swapped(adw_style_manager_get_default(), "notify::accent-color", G_CALLBACK(+[](WebContentView* self, GParamSpec*) {
        self->update_theme();
    }),
        this);
}

WebContentView::~WebContentView()
{
    m_pointer_lock = nullptr;
    hide_validation_message();
    g_signal_handlers_disconnect_by_data(m_im_context, this);
    gtk_im_context_set_client_widget(m_im_context, nullptr);
    g_object_unref(m_im_context);
    // NB: The widget goes along with the view, so its popovers leave it now, while nothing is left to pick in them.
    for (auto* popover : { m_context_menu, m_select_dropdown, m_data_list_popover }) {
        if (!popover)
            continue;
        g_signal_handlers_disconnect_by_data(popover, this);
        gtk_widget_unparent(popover);
    }
    g_signal_handler_disconnect(adw_style_manager_get_default(), m_style_manager_handler);
    g_signal_handler_disconnect(adw_style_manager_get_default(), m_accent_color_handler);
    ladybird_web_view_set_impl(m_widget, nullptr);
    g_clear_object(&m_texture);
    m_gpu_texture_holds->view_is_gone = true;
    g_object_unref(m_widget);
}

Hub::View::InitialState WebContentView::initial_state_for(GtkWidget*, WebView::IsPrivate is_private)
{
    // NB: The widget learns its scale and size once it is shown, which the view then tells the Hub.
    return {
        .is_private = is_private,
        .device_pixel_ratio = 1.0,
        // NB: The view tells the Hub of its monitor once it is shown, as it does of its scale. GDK does not tell a
        //     monitor's HDR headroom, so the page learns of none, as in the Qt frontend away from macOS.
        .display_id = {},
        .high_dynamic_range_headroom = {},
        .system_theme = system_theme(),
        // NB: Wayland does not tell a window where the screens are.
        .screen_rects = {},
        .owner_view_id = {},
        // NB: Each view shows its own frames in its widget, so none has a page host.
        .page_host_id = {},
        .websites_prefer_dark = websites_prefer_dark(),
    };
}

Core::AnonymousBuffer WebContentView::system_theme()
{
    auto theme_file = websites_prefer_dark() ? "Dark"sv : "Default"sv;
    auto theme_ini = MUST(Core::Resource::load_from_uri(MUST(String::formatted("resource://themes/{}.ini", theme_file))));
    auto theme = Gfx::load_system_theme(theme_ini->filesystem_path().to_byte_string()).release_value_but_fixme_should_propagate_errors();

    // Selected text is drawn in the accent color the user chose for GNOME, as GNOME Web draws it.
    auto* style_manager = adw_style_manager_get_default();
    if (!adw_style_manager_get_system_supports_accent_colors(style_manager))
        return theme;
    auto* rgba = adw_style_manager_get_accent_color_rgba(style_manager);
    auto accent = Gfx::Color(
        static_cast<u8>(rgba->red * 255),
        static_cast<u8>(rgba->green * 255),
        static_cast<u8>(rgba->blue * 255));
    gdk_rgba_free(rgba);

    auto palette = Gfx::Palette(Gfx::PaletteImpl::create_with_anonymous_buffer(theme));
    palette.set_color(Gfx::ColorRole::Accent, accent);
    // NB: The pages, Ladybird's own among them, draw AccentColor in it too, as their controls do in GNOME Web.
    palette.set_flag(Gfx::FlagRole::HasSystemAccent, true);
    // NB: A page that has its own color scheme picks the light or the dark selection, which follow the accent too.
    for (auto role : { Gfx::ColorRole::Selection, Gfx::ColorRole::LightSelection, Gfx::ColorRole::DarkSelection })
        palette.set_color(role, accent);
    return theme;
}

void WebContentView::update_theme()
{
    set_page_background_color_to_system_canvas(adw_style_manager_get_dark(adw_style_manager_get_default()));
    update_system_theme(system_theme());
    update_interface_color_scheme();
    gtk_widget_queue_draw(widget());
}

double WebContentView::scale_factor() const
{
    // NB: GTK 4.12 and later report the surface's fractional scale.
    if (auto* native = gtk_widget_get_native(widget())) {
        if (auto* surface = gtk_native_get_surface(native))
            return gdk_surface_get_scale(surface);
    }
    return gtk_widget_get_scale_factor(widget());
}

void WebContentView::did_allocate(int width, int height)
{
    auto device_pixel_ratio = scale_factor();
    m_viewport_size = { static_cast<int>(width * device_pixel_ratio), static_cast<int>(height * device_pixel_ratio) };
    set_device_pixel_ratio_and_viewport(device_pixel_ratio, m_viewport_size);
}

// NB: The page lays itself out again for a new zoom once it is told its viewport again, as the Qt frontend does.
void WebContentView::update_zoom()
{
    if (auto width = gtk_widget_get_width(widget()), height = gtk_widget_get_height(widget()); width > 0 && height > 0)
        did_allocate(width, height);
    gtk_widget_queue_draw(widget());
}

void WebContentView::did_change_scale_factor()
{
    did_allocate(gtk_widget_get_width(widget()), gtk_widget_get_height(widget()));
    update_screen_rects();
    update_display();
}

// Pages animate at the refresh rate of the monitor that the window is on, as in the Qt frontend.
void WebContentView::update_display()
{
    auto* native = gtk_widget_get_native(widget());
    auto* surface = native ? gtk_native_get_surface(native) : nullptr;
    if (!surface)
        return;

    // NB: The window learns of its monitor after it is shown, and of another one when it moves there.
    if (!g_object_get_data(G_OBJECT(surface), "ladybird-watches-monitor")) {
        g_object_set_data(G_OBJECT(surface), "ladybird-watches-monitor", GINT_TO_POINTER(1));
        g_signal_connect_object(surface, "enter-monitor", G_CALLBACK(+[](GdkSurface*, GdkMonitor*, GtkWidget* widget) {
            if (auto* view = ladybird_web_view_get_impl(LADYBIRD_WEB_VIEW(widget)))
                view->update_display();
        }),
            widget(), G_CONNECT_DEFAULT);
    }

    auto* monitor = gdk_display_get_monitor_at_surface(gdk_surface_get_display(surface), surface);
    if (!monitor)
        return;

    // NB: GDK has no identifier of a monitor that outlives it, and the compositor only groups the views of one display by
    //     it, as in the Qt frontend away from macOS and Windows.
    static u64 next_display_id = 1;
    static HashMap<GdkMonitor*, u64> display_ids;
    auto display_id = display_ids.ensure(monitor, [] { return next_display_id++; });
    auto refresh_rate = gdk_monitor_get_refresh_rate(monitor) / 1000.0;
    if (refresh_rate <= 0)
        refresh_rate = 60;

    if (m_monitor_display_id == display_id && m_monitor_refresh_rate == refresh_rate)
        return;
    m_monitor_display_id = display_id;
    m_monitor_refresh_rate = refresh_rate;
    set_display_metadata(display_id, refresh_rate, {});
}

void WebContentView::did_change_mapped(bool mapped)
{
    set_system_visibility_state(mapped ? Web::HTML::VisibilityState::Visible : Web::HTML::VisibilityState::Hidden);
    if (mapped) {
        did_change_scale_factor();
        gtk_widget_queue_draw(widget());
    }
}

void WebContentView::update_texture(Gfx::Bitmap const& bitmap, Gfx::IntSize size)
{
    auto format = bitmap.format() == Gfx::BitmapFormat::BGRA8888 ? GDK_MEMORY_B8G8R8A8_PREMULTIPLIED : GDK_MEMORY_B8G8R8X8;
    auto* bytes = g_bytes_new(bitmap.scanline_u8(0), bitmap.pitch() * size.height());
    auto* builder = gdk_memory_texture_builder_new();
    gdk_memory_texture_builder_set_bytes(builder, bytes);
    gdk_memory_texture_builder_set_stride(builder, bitmap.pitch());
    gdk_memory_texture_builder_set_width(builder, size.width());
    gdk_memory_texture_builder_set_height(builder, size.height());
    gdk_memory_texture_builder_set_format(builder, format);
    // NB: The texture before this one hints GSK that this is the next frame of it, so it may reuse what it uploaded.
    if (m_texture && m_texture_size == size)
        gdk_memory_texture_builder_set_update_texture(builder, m_texture);
    auto* texture = gdk_memory_texture_builder_build(builder);
    g_object_unref(builder);
    g_bytes_unref(bytes);

    g_clear_object(&m_texture);
    m_texture = texture;
    m_texture_source = &bitmap;
    m_texture_size = size;
    m_texture_is_stale = false;
}

namespace {

struct GpuTexture {
    AK_ALLOC_WITH_KMALLOC;

    Vector<int, Gfx::LinuxDmaBufHandle::MAXIMUM_PLANE_COUNT> fds;
    NonnullRefPtr<GpuTextureHolds> holds;
    i32 bitmap_id { 0 };
};

}

// The texture shows the backing store itself, so the Compositor gets the backing store back only once GTK is done
// with every texture of it.
void WebContentView::release_backing_store(u64 page_id, i32 bitmap_id)
{
    if (m_gpu_texture_holds->texture_counts.contains(bitmap_id)) {
        m_gpu_texture_holds->releases_waiting.set(bitmap_id, page_id);
        return;
    }
    RemoteView::release_backing_store(page_id, bitmap_id);
}

bool WebContentView::update_texture_from_gpu_memory(Gfx::LinuxDmaBufHandle const& dmabuf, i32 bitmap_id, Gfx::IntSize size)
{
    auto* builder = gdk_dmabuf_texture_builder_new();
    gdk_dmabuf_texture_builder_set_display(builder, gtk_widget_get_display(widget()));
    gdk_dmabuf_texture_builder_set_width(builder, size.width());
    gdk_dmabuf_texture_builder_set_height(builder, size.height());
    gdk_dmabuf_texture_builder_set_fourcc(builder, dmabuf.drm_format);
    gdk_dmabuf_texture_builder_set_modifier(builder, dmabuf.modifier);
    gdk_dmabuf_texture_builder_set_premultiplied(builder, TRUE);
    gdk_dmabuf_texture_builder_set_n_planes(builder, dmabuf.planes.size());

    // NB: The texture keeps its own descriptors, since the backing store and its descriptors can go before GTK is done.
    auto* data = new GpuTexture { .fds = {}, .holds = m_gpu_texture_holds, .bitmap_id = bitmap_id };
    for (size_t plane = 0; plane < dmabuf.planes.size(); ++plane) {
        auto const& layout = dmabuf.planes[plane];
        auto fd = dup(dmabuf.objects[layout.object_index].fd());
        data->fds.append(fd);
        gdk_dmabuf_texture_builder_set_fd(builder, plane, fd);
        gdk_dmabuf_texture_builder_set_stride(builder, plane, layout.pitch);
        gdk_dmabuf_texture_builder_set_offset(builder, plane, layout.offset);
    }

    auto destroy = [](gpointer user_data) {
        auto data = adopt_own(*static_cast<GpuTexture*>(user_data));
        for (auto fd : data->fds) {
            if (fd >= 0)
                close(fd);
        }
        auto& holds = *data->holds;
        auto count = holds.texture_counts.get(data->bitmap_id).value_or(1) - 1;
        if (count > 0) {
            holds.texture_counts.set(data->bitmap_id, count);
            return;
        }
        holds.texture_counts.remove(data->bitmap_id);
        if (auto page_id = holds.releases_waiting.take(data->bitmap_id); page_id.has_value() && !holds.view_is_gone)
            RemoteView::release_backing_store_to_page(*page_id, data->bitmap_id);
    };

    GError* error = nullptr;
    auto* texture = gdk_dmabuf_texture_builder_build(builder, destroy, data, &error);
    g_object_unref(builder);
    if (!texture) {
        dbgln("Unable to show a frame from GPU memory ({}), so the page's frames come in CPU memory from now on", error ? error->message : "unknown error");
        g_clear_error(&error);
        for (auto fd : data->fds) {
            if (fd >= 0)
                close(fd);
        }
        delete data;
        return false;
    }
    m_gpu_texture_holds->texture_counts.set(bitmap_id, m_gpu_texture_holds->texture_counts.get(bitmap_id).value_or(0) + 1);

    g_clear_object(&m_texture);
    m_texture = texture;
    m_texture_source = &dmabuf;
    m_texture_size = size;
    m_texture_is_stale = false;
    return true;
}

void WebContentView::snapshot(GtkSnapshot* snapshot)
{
    auto width = static_cast<float>(gtk_widget_get_width(widget()));
    auto height = static_cast<float>(gtk_widget_get_height(widget()));
    if (width <= 0 || height <= 0)
        return;

    auto background = to_gdk_rgba(page_background_color());
    auto frame = backing_stores().displayed_frame();
    RefPtr<Gfx::Bitmap const> bitmap;
    Gfx::LinuxDmaBufHandle const* dmabuf = nullptr;
    if (frame.has_value() && frame->shared_image_buffer) {
        // NB: A backing store in GPU memory that has a linear layout can be read through a mapping too, which reads
        //     GPU memory with the CPU, so GTK takes it from GPU memory wherever it can.
        if (!m_gpu_memory_failed && frame->bitmap_id.has_value())
            dmabuf = frame->shared_image_buffer->linux_dmabuf_handle();
        if (!dmabuf)
            bitmap = frame->shared_image_buffer->bitmap_if_present();
    }

    auto size = frame.has_value() ? frame->size : Gfx::IntSize {};
    if (dmabuf && !size.is_empty() && (m_texture_is_stale || m_texture_source != dmabuf || m_texture_size != size)) {
        if (!update_texture_from_gpu_memory(*dmabuf, *frame->bitmap_id, size)) {
            m_gpu_memory_failed = true;
            set_presents_from_cpu_memory(true);
            g_clear_object(&m_texture);
            m_texture_source = nullptr;
            dmabuf = nullptr;
        }
    }

    if ((!bitmap && !dmabuf) || size.is_empty()) {
        auto rect = GRAPHENE_RECT_INIT(0, 0, width, height);
        gtk_snapshot_append_color(snapshot, &background, &rect);
        return;
    }

    if (bitmap && (m_texture_is_stale || m_texture_source != bitmap.ptr() || m_texture_size != size))
        update_texture(*bitmap, size);

    auto device_pixel_ratio = frame->device_pixel_ratio;
    auto draw_width = static_cast<float>(size.width() / device_pixel_ratio);
    auto draw_height = static_cast<float>(size.height() / device_pixel_ratio);

    if (scales_frames_to_fit()) {
        auto destination = rect_fitting_frame(size, { static_cast<int>(width * device_pixel_ratio), static_cast<int>(height * device_pixel_ratio) });
        auto full = GRAPHENE_RECT_INIT(0, 0, width, height);
        gtk_snapshot_append_color(snapshot, &background, &full);
        auto rect = GRAPHENE_RECT_INIT(
            static_cast<float>(destination.x() / device_pixel_ratio),
            static_cast<float>(destination.y() / device_pixel_ratio),
            static_cast<float>(destination.width() / device_pixel_ratio),
            static_cast<float>(destination.height() / device_pixel_ratio));
        gtk_snapshot_append_scaled_texture(snapshot, m_texture, GSK_SCALING_FILTER_LINEAR, &rect);
        return;
    }

    auto rect = GRAPHENE_RECT_INIT(0, 0, draw_width, draw_height);
    gtk_snapshot_append_texture(snapshot, m_texture, &rect);

    // While the page catches up with a resize, the background fills what its frame does not cover.
    if (draw_width < width) {
        auto right = GRAPHENE_RECT_INIT(draw_width, 0, width - draw_width, height);
        gtk_snapshot_append_color(snapshot, &background, &right);
    }
    if (draw_height < height) {
        auto bottom = GRAPHENE_RECT_INIT(0, draw_height, draw_width, height - draw_height);
        gtk_snapshot_append_color(snapshot, &background, &bottom);
    }
}

void WebContentView::update_cursor(Gfx::Cursor const& cursor)
{
    // NB: The cursor stays hidden while the pointer is locked.
    if (pointer_is_locked())
        return;
    cursor.visit(
        [this](Gfx::StandardCursor standard_cursor) {
            auto name = ByteString { standard_cursor_to_css_name(standard_cursor) };
            gtk_widget_set_cursor_from_name(widget(), name.characters());
        },
        [this](Gfx::ImageCursor const& image_cursor) {
            // A page's own cursor image shows with its hotspot, as in the Qt frontend, and the arrow stands in for an image
            // that cannot be read.
            auto const* bitmap = image_cursor.bitmap.is_valid() ? image_cursor.bitmap.bitmap() : nullptr;
            if (!bitmap) {
                gtk_widget_set_cursor_from_name(widget(), "default");
                return;
            }
            auto premultiplied = bitmap->alpha_type() == Gfx::AlphaType::Premultiplied;
            GdkMemoryFormat format;
            switch (bitmap->format()) {
            case Gfx::BitmapFormat::RGBA8888:
                format = premultiplied ? GDK_MEMORY_R8G8B8A8_PREMULTIPLIED : GDK_MEMORY_R8G8B8A8;
                break;
            case Gfx::BitmapFormat::BGRx8888:
                format = GDK_MEMORY_B8G8R8X8;
                break;
            case Gfx::BitmapFormat::RGBx8888:
                format = GDK_MEMORY_R8G8B8X8;
                break;
            default:
                format = premultiplied ? GDK_MEMORY_B8G8R8A8_PREMULTIPLIED : GDK_MEMORY_B8G8R8A8;
                break;
            }
            // NB: The bytes are copied, as the system may draw the cursor after the shared bitmap is gone.
            auto* bytes = g_bytes_new(bitmap->scanline_u8(0), bitmap->pitch() * bitmap->height());
            auto* texture = gdk_memory_texture_new(bitmap->width(), bitmap->height(), format, bytes, bitmap->pitch());
            g_bytes_unref(bytes);
            auto* fallback = gdk_cursor_new_from_name("default", nullptr);
            auto* cursor = gdk_cursor_new_from_texture(texture, image_cursor.hotspot.x(), image_cursor.hotspot.y(), fallback);
            gtk_widget_set_cursor(widget(), cursor);
            g_object_unref(cursor);
            g_object_unref(fallback);
            g_object_unref(texture);
        });
}

void WebContentView::did_change_focus(bool has_focus)
{
    set_has_system_focus(has_focus);
    if (has_focus) {
        gtk_im_context_focus_in(m_im_context);
        update_input_method();
    } else {
        gtk_im_context_focus_out(m_im_context);
    }
    if (!has_focus) {
        hide_validation_message();
        dismiss_data_list_suggestions({});
    }
    // NB: A view without the focus does not hold the pointer, which goes back to the user.
    if (!has_focus && pointer_is_locked())
        give_up_pointer_lock();
}

void WebContentView::lock_pointer(String host)
{
    // NB: A view that lost the focus while the page asked for the lock does not take the pointer.
    if (!gtk_widget_has_focus(widget())) {
        exit_pointer_lock();
        return;
    }

    auto lock_number = ++m_pointer_lock_number;
    m_pointer_lock = WaylandPointerLock::create(
        *widget(),
        [this] { did_capture_pointer(); },
        [this](double dx, double dy) {
            Web::MouseEvent event {
                .type = Web::MouseEvent::Type::MouseMove,
                // NB: The event goes where the locked pointer last was, which enqueue_locked_pointer_event() sets.
                .position = {},
                .screen_position = {},
                .modifiers = Web::UIEvents::KeyModifier::Mod_None,
            };
            enqueue_locked_pointer_event(move(event), dx, dy);
        },
        [this, lock_number] {
            // NB: The compositor ended the lock, as when the window lost the focus. The lock goes after the event that
            //     told of it, unless it ended already.
            Core::deferred_invoke([view_id = view_id(), lock_number] {
                auto* view = static_cast<WebContentView*>(RemoteView::find(view_id));
                if (view && view->pointer_is_locked() && view->m_pointer_lock_number == lock_number)
                    view->give_up_pointer_lock();
            });
        });
    // NB: Only a Wayland compositor can hold the pointer for GTK, which has no way to move the cursor back itself.
    // FIXME: Lock the pointer on X11 too, by grabbing it and moving the cursor back to the middle of the view.
    if (!m_pointer_lock) {
        exit_pointer_lock();
        return;
    }

    m_pointer_lock_host = move(host);
    // NB: Nothing shows where the hidden cursor rests.
    gtk_widget_set_tooltip_text(widget(), nullptr);
    m_pointer_lock_x = m_last_pointer_x;
    m_pointer_lock_y = m_last_pointer_y;
    gtk_widget_set_cursor_from_name(widget(), "none");
    if (on_pointer_lock_changed)
        on_pointer_lock_changed();
}

void WebContentView::unlock_pointer()
{
    if (!pointer_is_locked())
        return;
    m_pointer_lock = nullptr;
    m_pointer_lock_host = {};
    gtk_widget_set_cursor_from_name(widget(), "default");
    if (on_pointer_lock_changed)
        on_pointer_lock_changed();
}

void WebContentView::give_up_pointer_lock()
{
    unlock_pointer();
    exit_pointer_lock();
}

// NB: A locked pointer stays where it was locked, and its events tell how far it moved, in device pixels.
void WebContentView::enqueue_locked_pointer_event(Web::MouseEvent event, double dx, double dy)
{
    auto device_pixel_ratio = this->device_pixel_ratio();
    event.position = { static_cast<int>(m_pointer_lock_x * device_pixel_ratio), static_cast<int>(m_pointer_lock_y * device_pixel_ratio) };
    event.screen_position = event.position;
    event.locked_pointer_movement = Gfx::FloatPoint { static_cast<float>(dx * device_pixel_ratio), static_cast<float>(dy * device_pixel_ratio) };
    enqueue_input_event(move(event));
}

void WebContentView::enqueue_native_event(Web::MouseEvent::Type type, double x, double y, unsigned button, GdkModifierType state, int click_count)
{
    if (type == Web::MouseEvent::Type::MouseDown) {
        hide_validation_message();
        // NB: A click in the page, as outside the suggestions, dismisses them without a choice.
        dismiss_data_list_suggestions({});
    }
    // NB: The compositor reports how far a locked pointer moves, so the moves of the cursor do not count twice.
    if (pointer_is_locked() && type == Web::MouseEvent::Type::MouseMove)
        return;

    auto device_pixel_ratio = this->device_pixel_ratio();
    auto position = Web::DevicePixelPoint { static_cast<int>(x * device_pixel_ratio), static_cast<int>(y * device_pixel_ratio) };
    auto web_button = gdk_button_to_web(button);
    if (web_button == Web::UIEvents::MouseButton::None && (type == Web::MouseEvent::Type::MouseDown || type == Web::MouseEvent::Type::MouseUp))
        return;

    // NB: GDK reports the buttons that were down before the event, so a press adds its own button and a release takes
    //     it away.
    auto buttons = gdk_buttons_to_web(state);
    if (type == Web::MouseEvent::Type::MouseDown)
        buttons = static_cast<Web::UIEvents::MouseButton>(to_underlying(buttons) | to_underlying(web_button));
    else if (type == Web::MouseEvent::Type::MouseUp)
        buttons = static_cast<Web::UIEvents::MouseButton>(to_underlying(buttons) & ~to_underlying(web_button));

    Web::MouseEvent event {
        .type = type,
        .position = position,
        // FIXME: Wayland does not tell a window where it is on the screen.
        .screen_position = position,
        .button = web_button,
        .buttons = buttons,
        .modifiers = gdk_modifier_to_web(state),
        .click_count = click_count,
    };
    if (pointer_is_locked()) {
        enqueue_locked_pointer_event(move(event), 0, 0);
        return;
    }
    enqueue_input_event(move(event));
}

void WebContentView::cancel_mouse_press()
{
    Web::MouseEvent event {
        .type = Web::MouseEvent::Type::MouseCancel,
        .position = {},
        .screen_position = {},
        .button = Web::UIEvents::MouseButton::None,
        .buttons = Web::UIEvents::MouseButton::None,
        .modifiers = Web::UIEvents::KeyModifier::Mod_None,
        .click_count = 0,
    };
    enqueue_input_event(move(event));
}

void WebContentView::enqueue_pinch_event(double x, double y, double scale_delta, bool continues_gesture, GdkModifierType state)
{
    auto device_pixel_ratio = this->device_pixel_ratio();
    Web::PinchEvent event {
        .position = { static_cast<int>(x * device_pixel_ratio), static_cast<int>(y * device_pixel_ratio) },
        .modifiers = gdk_modifier_to_web(state),
        .scale_delta = scale_delta,
        .continues_gesture = continues_gesture,
    };
    enqueue_input_event(move(event));
}

// NB: The distance that the fingers go past the edge to go back or forward, in pixels, about as far as in GNOME Web.
static constexpr double swipe_distance = 150;

void WebContentView::begin_scroll_gesture()
{
    m_in_scroll_gesture = true;
    m_swipe_is_ours = false;
    m_swipe_distance = 0;
}

// NB: The page hears that the fingers left the touchpad, as from the platforms that tell the phases of a scroll.
void WebContentView::end_scroll_gesture()
{
    if (!exchange(m_in_scroll_gesture, false))
        return;
    auto device_pixel_ratio = this->device_pixel_ratio();
    auto position = Web::DevicePixelPoint { static_cast<int>(m_last_scroll_x * device_pixel_ratio), static_cast<int>(m_last_scroll_y * device_pixel_ratio) };
    Web::MouseEvent event {
        .type = Web::MouseEvent::Type::MouseWheel,
        .position = position,
        .screen_position = position,
        .wheel_delta_precision = Web::WheelDeltaPrecision::Precise,
        .scroll_gesture_phase = Web::ScrollGesturePhase::Ended,
    };
    enqueue_input_event(move(event));

    if (!exchange(m_swipe_is_ours, false))
        return;
    auto distance = exchange(m_swipe_distance, 0);
    if (on_swipe_progress)
        on_swipe_progress(0);
    if (distance <= -swipe_distance && can_navigate_back())
        traverse_the_history_by_delta(-1);
    else if (distance >= swipe_distance && can_navigate_forward())
        traverse_the_history_by_delta(1);
}

void WebContentView::swipe_by(double dx)
{
    auto distance = m_swipe_distance + dx;
    if ((distance < 0 && !can_navigate_back()) || (distance > 0 && !can_navigate_forward()))
        distance = 0;
    m_swipe_distance = distance;
    if (on_swipe_progress)
        on_swipe_progress(clamp(m_swipe_distance / swipe_distance, -1.0, 1.0));
}

// The page tells of the first step of a touchpad scroll whether no scroller can take it, and the gesture is then the
// browser's: the steps after it go to the swipe and no more to the page, as in the Qt frontend on macOS.
void WebContentView::did_finish_handling_scroll(Web::MouseEvent const& event, Web::EventResult result)
{
    if (result != Web::EventResult::NothingToScroll || !m_in_scroll_gesture || m_swipe_is_ours)
        return;
    if (event.type != Web::MouseEvent::Type::MouseWheel || event.scroll_gesture_phase != Web::ScrollGesturePhase::Ongoing)
        return;
    // NB: With no page that way, the gesture stays the page's, which may still scroll the other way.
    auto dx = event.wheel_delta_x / device_pixel_ratio();
    if ((dx < 0 && !can_navigate_back()) || (dx > 0 && !can_navigate_forward()))
        return;
    m_swipe_is_ours = true;
    swipe_by(dx);
}

void WebContentView::enqueue_scroll_event(double x, double y, double dx, double dy, GdkScrollUnit unit, GdkModifierType state)
{
    // NB: The field that the message points at moves away as the page scrolls.
    hide_validation_message();
    m_last_scroll_x = x;
    m_last_scroll_y = y;
    if (m_swipe_is_ours && unit == GDK_SCROLL_UNIT_SURFACE) {
        swipe_by(dx);
        return;
    }
    auto device_pixel_ratio = this->device_pixel_ratio();
    auto position = Web::DevicePixelPoint { static_cast<int>(x * device_pixel_ratio), static_cast<int>(y * device_pixel_ratio) };

    Web::MouseEvent event {
        .type = Web::MouseEvent::Type::MouseWheel,
        .position = position,
        .screen_position = position,
        .modifiers = gdk_modifier_to_web(state),
    };

    if (unit == GDK_SCROLL_UNIT_SURFACE) {
        // A touchpad scrolls by as many pixels as the fingers moved.
        event.wheel_delta_x = dx * device_pixel_ratio;
        event.wheel_delta_y = dy * device_pixel_ratio;
        event.wheel_delta_precision = Web::WheelDeltaPrecision::Precise;
        if (m_in_scroll_gesture)
            event.scroll_gesture_phase = Web::ScrollGesturePhase::Ongoing;
    } else {
        // A wheel scrolls by notches, of three lines each, as other browsers on GNOME do.
        static constexpr double pixels_per_notch = 3 * 40.0;
        event.wheel_delta_x = dx * pixels_per_notch * device_pixel_ratio;
        event.wheel_delta_y = dy * pixels_per_notch * device_pixel_ratio;
        event.wheel_tick_120ths_x = dx * 120;
        event.wheel_tick_120ths_y = dy * 120;
    }
    if (pointer_is_locked()) {
        enqueue_locked_pointer_event(move(event), 0, 0);
        return;
    }
    enqueue_input_event(move(event));
}

static Vector<Web::HTML::SelectedFile> selected_files_from(GSList const* files)
{
    Vector<Web::HTML::SelectedFile> selected_files;
    for (auto const* item = files; item; item = item->next) {
        // NB: Only a file on this computer can go to the page, not a link to one elsewhere.
        g_autofree char* path = g_file_get_path(G_FILE(item->data));
        if (!path)
            continue;
        if (auto file = WebView::create_selected_file(ByteString { path, strlen(path) }); file.is_error())
            warnln("Unable to open file {}: {}", path, file.error());
        else
            selected_files.append(file.release_value());
    }
    return selected_files;
}

static Vector<URL::URL> urls_from(GSList const* files)
{
    Vector<URL::URL> urls;
    for (auto const* item = files; item; item = item->next) {
        g_autofree char* uri = g_file_get_uri(G_FILE(item->data));
        if (auto url = URL::Parser::basic_parse(StringView { uri, strlen(uri) }); url.has_value())
            urls.append(url.release_value());
    }
    return urls;
}

void WebContentView::setup_drop_target()
{
    // Files from the file manager, and links from another browser, which come as a list of URIs.
    auto* target = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
    gtk_drop_target_set_preload(target, TRUE);

    g_signal_connect_swapped(target, "notify::value", G_CALLBACK(+[](WebContentView* self, GParamSpec*, GtkDropTarget* target) {
        auto const* value = gtk_drop_target_get_value(target);
        if (self->m_drag_has_started || !value || !G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST))
            return;
        self->m_drag_has_started = true;
        auto* files = static_cast<GSList*>(g_value_get_boxed(value));
        self->enqueue_drag_event(Web::DragEvent::Type::DragStart, selected_files_from(files));
    }),
        this);
    g_signal_connect_swapped(target, "enter", G_CALLBACK(+[](WebContentView* self, double x, double y) -> GdkDragAction {
        if (self->is_node_picker_active())
            return static_cast<GdkDragAction>(0);
        self->m_drag_x = x;
        self->m_drag_y = y;
        return GDK_ACTION_COPY;
    }),
        this);
    g_signal_connect_swapped(target, "motion", G_CALLBACK(+[](WebContentView* self, double x, double y) -> GdkDragAction {
        if (self->is_node_picker_active())
            return static_cast<GdkDragAction>(0);
        self->m_drag_x = x;
        self->m_drag_y = y;
        if (self->m_drag_has_started)
            self->enqueue_drag_event(Web::DragEvent::Type::DragMove);
        return GDK_ACTION_COPY;
    }),
        this);
    g_signal_connect_swapped(target, "leave", G_CALLBACK(+[](WebContentView* self) {
        // NB: A drop also leaves, after the drop itself, and the page already heard that the drag ended there.
        if (!exchange(self->m_drag_has_started, false))
            return;
        self->enqueue_drag_event(Web::DragEvent::Type::DragEnd);
    }),
        this);
    g_signal_connect_swapped(target, "drop", G_CALLBACK(+[](WebContentView* self, GValue const* value, double x, double y) -> gboolean {
        if (self->is_node_picker_active() || !G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST))
            return FALSE;
        auto* files = static_cast<GSList*>(g_value_get_boxed(value));
        self->m_drag_x = x;
        self->m_drag_y = y;
        if (!exchange(self->m_drag_has_started, false))
            self->enqueue_drag_event(Web::DragEvent::Type::DragStart, selected_files_from(files));
        self->enqueue_drag_event(Web::DragEvent::Type::Drop, {}, make<DragData>(urls_from(files)));
        // NB: The keys go to the page that took the drop, as the user works there next.
        gtk_widget_grab_focus(self->widget());
        return TRUE;
    }),
        this);
    gtk_widget_add_controller(widget(), GTK_EVENT_CONTROLLER(target));
}

void WebContentView::enqueue_drag_event(Web::DragEvent::Type type, Vector<Web::HTML::SelectedFile> files, OwnPtr<Web::BrowserInputData> browser_data)
{
    auto device_pixel_ratio = this->device_pixel_ratio();
    auto position = Web::DevicePixelPoint { static_cast<int>(m_drag_x * device_pixel_ratio), static_cast<int>(m_drag_y * device_pixel_ratio) };
    // NB: GTK tells nothing of the buttons and keys held during a drag. The left button drags, as the Qt frontend says.
    auto button = type == Web::DragEvent::Type::DragEnd ? Web::UIEvents::MouseButton::None : Web::UIEvents::MouseButton::Primary;
    enqueue_input_event(Web::DragEvent {
        .type = type,
        .position = position,
        // FIXME: Wayland does not tell a window where it is on the screen.
        .screen_position = position,
        .button = button,
        .buttons = button,
        .modifiers = Web::UIEvents::KeyModifier::Mod_None,
        .files = move(files),
        .browser_data = move(browser_data),
    });
}

void WebContentView::handle_key_event(GtkEventControllerKey* controller, Web::KeyEvent::Type type, guint keyval, guint keycode, GdkModifierType state)
{
    auto* event = gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(controller));
    // NB: Outside an editable field, as in a game, every key goes to the page as it is.
    if (!event || !input_method_state().is_enabled) {
        enqueue_native_event(type, keyval, keycode, state);
        return;
    }

    m_is_filtering_key = true;
    m_text_committed_while_filtering = {};
    auto was_composing = m_has_preedit;
    auto filtered = gtk_im_context_filter_keypress(m_im_context, event);
    m_is_filtering_key = false;
    auto committed = exchange(m_text_committed_while_filtering, {});

    if (type == Web::KeyEvent::Type::KeyUp) {
        // NB: The page hears a key go up as it heard it go down, unless the key was part of a composition.
        if (!filtered || (!was_composing && !m_has_preedit))
            enqueue_native_event(type, keyval, keycode, state);
        return;
    }

    if (!filtered) {
        enqueue_native_event(type, keyval, keycode, state);
        return;
    }
    if (!committed.has_value())
        return;

    // The key ends a composition with one character, as "á" from a dead key and "a": the page gets the key, typing that
    // character. Longer text, as from the IME of a language, goes into the field at once.
    Utf8View text { committed->view() };
    if (!was_composing && text.length() == 1) {
        enqueue_native_event(type, keyval, keycode, state, *text.begin());
        return;
    }
    commit_text_from_input_method(Utf16String::from_utf8(committed->view()));
}

void WebContentView::input_method_committed(char const* text)
{
    ByteString committed { text, strlen(text) };
    if (m_is_filtering_key) {
        m_text_committed_while_filtering = m_text_committed_while_filtering.has_value()
            ? ByteString::formatted("{}{}", *m_text_committed_while_filtering, committed)
            : committed;
        return;
    }
    // NB: An input method that answers later than the key, as IBus does, commits its text on its own.
    commit_text_from_input_method(Utf16String::from_utf8(committed.view()));
}

void WebContentView::input_method_preedit_changed()
{
    g_autofree char* preedit = nullptr;
    gtk_im_context_get_preedit_string(m_im_context, &preedit, nullptr, nullptr);
    auto text = preedit ? StringView { preedit, strlen(preedit) } : StringView {};
    m_has_preedit = !text.is_empty();
    // NB: The text being composed shows in the field, marked, until the input method commits it.
    set_marked_text_from_input_method(Utf16String::from_utf8(text));
}

bool WebContentView::input_method_retrieve_surrounding()
{
    auto const& state = input_method_state();
    if (!state.is_enabled)
        return false;
    auto before = state.text_before_cursor.to_byte_string();
    auto after = state.text_after_cursor.to_byte_string();
    auto text = ByteString::formatted("{}{}", before, after);
    auto cursor = static_cast<int>(before.length());
    gtk_im_context_set_surrounding_with_selection(m_im_context, text.characters(), static_cast<int>(text.length()), cursor, cursor);
    return true;
}

// NB: The input method replaces text around the caret, as when it corrects a word, by deleting it and committing more.
bool WebContentView::input_method_delete_surrounding(int offset, int n_chars)
{
    if (!input_method_state().is_enabled)
        return false;
    commit_text_from_input_method({}, offset, n_chars);
    return true;
}

// NB: The field's input mode tells the input method, and so the on-screen keyboard, what the field takes.
static GtkInputPurpose input_purpose_for(Web::HTML::InputMode mode)
{
    switch (mode) {
    case Web::HTML::InputMode::Telephone:
        return GTK_INPUT_PURPOSE_PHONE;
    case Web::HTML::InputMode::URL:
        return GTK_INPUT_PURPOSE_URL;
    case Web::HTML::InputMode::Email:
        return GTK_INPUT_PURPOSE_EMAIL;
    case Web::HTML::InputMode::Numeric:
        return GTK_INPUT_PURPOSE_DIGITS;
    case Web::HTML::InputMode::Decimal:
        return GTK_INPUT_PURPOSE_NUMBER;
    case Web::HTML::InputMode::None:
    case Web::HTML::InputMode::Text:
    case Web::HTML::InputMode::Search:
        return GTK_INPUT_PURPOSE_FREE_FORM;
    }
    VERIFY_NOT_REACHED();
}

void WebContentView::update_input_method()
{
    auto const& state = input_method_state();
    if (!state.is_enabled) {
        // NB: A composition does not go on in the field that the user left.
        if (m_has_preedit)
            gtk_im_context_reset(m_im_context);
        return;
    }
    // NB: A password does not go to an input method, which could learn it.
    // NB: A page that shows a keyboard of its own asks for none with inputmode=none.
    auto hints = state.input_mode == Web::HTML::InputMode::None ? GTK_INPUT_HINT_INHIBIT_OSK : GTK_INPUT_HINT_NONE;
    g_object_set(m_im_context,
        "input-purpose", state.is_sensitive ? GTK_INPUT_PURPOSE_PASSWORD : input_purpose_for(state.input_mode),
        "input-hints", hints,
        nullptr);
    if (state.caret_rect.has_value()) {
        auto device_pixel_ratio = this->device_pixel_ratio();
        auto const& caret = *state.caret_rect;
        // The window of the input method's candidates shows next to the caret.
        GdkRectangle rect {
            static_cast<int>(caret.x().value() / device_pixel_ratio),
            static_cast<int>(caret.y().value() / device_pixel_ratio),
            max(1, static_cast<int>(caret.width().value() / device_pixel_ratio)),
            max(1, static_cast<int>(caret.height().value() / device_pixel_ratio)),
        };
        gtk_im_context_set_cursor_location(m_im_context, &rect);
    }
}

void WebContentView::enqueue_native_event(Web::KeyEvent::Type type, guint keyval, guint, GdkModifierType state, Optional<u32> typed_code_point)
{
    // NB: The user goes on to fix the field, which the message no longer needs to point at.
    if (type == Web::KeyEvent::Type::KeyDown)
        hide_validation_message();
    auto modifiers = gdk_modifier_to_web(state);
    auto code_point = typed_code_point.value_or(gdk_keyval_to_unicode(keyval));
    auto should_insert_text = type == Web::KeyEvent::Type::KeyDown
        && code_point != 0
        && !(modifiers & (Web::UIEvents::KeyModifier::Mod_Ctrl | Web::UIEvents::KeyModifier::Mod_Alt | Web::UIEvents::KeyModifier::Mod_Super));
    auto key = gdk_keyval_to_web(keyval);
    if (key == Web::UIEvents::KeyCode::Key_Return)
        code_point = '\n';

    Web::KeyEvent event {
        .type = type,
        .key = key,
        .modifiers = modifiers,
        .code_point = code_point,
        .should_insert_text = should_insert_text,
        .browser_data = make<KeyData>(keyval, state),
    };
    enqueue_input_event(move(event));
}

GtkWidget* WebContentView::show_popover_menu(GMenuModel* model, GActionGroup* actions, char const* prefix, Gfx::IntPoint device_position)
{
    return show_popover_menu(model, actions, prefix, Gfx::IntRect { device_position, { 1, 1 } }, false);
}

GtkWidget* WebContentView::show_popover_menu(GMenuModel* model, GActionGroup* actions, char const* prefix, Gfx::IntRect device_rect, bool takes_width)
{
    gtk_widget_insert_action_group(widget(), prefix, actions);

    auto* popover = gtk_popover_menu_new_from_model(model);
    gtk_widget_set_parent(popover, widget());
    gtk_popover_set_has_arrow(GTK_POPOVER(popover), FALSE);
    gtk_widget_set_halign(popover, GTK_ALIGN_START);
    gtk_popover_set_position(GTK_POPOVER(popover), GTK_POS_BOTTOM);
    auto device_pixel_ratio = this->device_pixel_ratio();
    if (takes_width)
        gtk_widget_set_size_request(popover, static_cast<int>(device_rect.width() / device_pixel_ratio), -1);

    GdkRectangle rect {
        static_cast<int>(device_rect.x() / device_pixel_ratio),
        static_cast<int>(device_rect.y() / device_pixel_ratio),
        max(1, static_cast<int>(device_rect.width() / device_pixel_ratio)),
        max(1, static_cast<int>(device_rect.height() / device_pixel_ratio)),
    };
    gtk_popover_set_pointing_to(GTK_POPOVER(popover), &rect);
    gtk_popover_popup(GTK_POPOVER(popover));
    return popover;
}

void WebContentView::close_popover_menu(GtkWidget*& popover)
{
    if (!popover)
        return;
    // NB: GTK runs the action of the item picked after the popover closes, and finds the action through the popover's
    //     parent, so the popover leaves its parent only once GTK is done with it.
    auto* closing = exchange(popover, nullptr);
    g_signal_handlers_disconnect_by_data(closing, this);
    gtk_popover_popdown(GTK_POPOVER(closing));
    g_idle_add_once([](gpointer data) {
        auto* popover = GTK_WIDGET(data);
        if (gtk_widget_get_parent(popover))
            gtk_widget_unparent(popover);
        g_object_unref(popover);
    },
        g_object_ref(closing));
}

// The message tells what is wrong with a form field that the page did not take, pointing at the field. It does not take
// the keyboard from the field, and goes as the user goes on, or after a while.
void WebContentView::show_validation_message(Gfx::IntPoint device_position, Utf16String const& message)
{
    hide_validation_message();
    // NB: A message for a view that the user does not see, or a window they are not in, would show up out of nowhere.
    auto* root = GTK_WINDOW(gtk_widget_get_root(widget()));
    if (!gtk_widget_get_mapped(widget()) || !root || !gtk_window_is_active(root))
        return;

    auto text = message.to_utf8().to_byte_string();
    auto* label = gtk_label_new(text.characters());
    gtk_label_set_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 40);
    gtk_label_set_xalign(GTK_LABEL(label), 0);

    auto* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_append(GTK_BOX(box), gtk_image_new_from_icon_name("dialog-warning-symbolic"));
    gtk_box_append(GTK_BOX(box), label);

    m_validation_message = gtk_popover_new();
    gtk_popover_set_child(GTK_POPOVER(m_validation_message), box);
    gtk_popover_set_autohide(GTK_POPOVER(m_validation_message), FALSE);
    gtk_widget_set_can_focus(m_validation_message, FALSE);
    gtk_popover_set_position(GTK_POPOVER(m_validation_message), GTK_POS_BOTTOM);
    gtk_widget_set_parent(m_validation_message, widget());
    gtk_accessible_announce(GTK_ACCESSIBLE(widget()), text.characters(), GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_HIGH);

    auto device_pixel_ratio = this->device_pixel_ratio();
    GdkRectangle rect {
        static_cast<int>(device_position.x() / device_pixel_ratio),
        static_cast<int>(device_position.y() / device_pixel_ratio),
        1,
        1,
    };
    gtk_popover_set_pointing_to(GTK_POPOVER(m_validation_message), &rect);
    gtk_popover_popup(GTK_POPOVER(m_validation_message));

    m_validation_message_timeout = g_timeout_add_seconds_once(5, [](gpointer data) {
        auto* self = static_cast<WebContentView*>(data);
        self->m_validation_message_timeout = 0;
        self->hide_validation_message();
    },
        this);
}

void WebContentView::hide_validation_message()
{
    if (m_validation_message_timeout)
        g_source_remove(exchange(m_validation_message_timeout, 0));
    if (auto* popover = exchange(m_validation_message, nullptr))
        gtk_widget_unparent(popover);
}

void WebContentView::did_request_context_menu(WebView::ContextMenuRequest const& request)
{
    MenuBuilder menu { "context"sv };
    build_context_menu(menu, *this, request);
    show_context_menu(menu, request.widget_position);
}

void WebContentView::show_context_menu(MenuBuilder& menu, Gfx::IntPoint device_position)
{
    close_popover_menu(m_context_menu);
    if (menu.is_empty())
        return;
    auto* model = menu.take_menu();
    auto* actions = menu.take_actions();
    m_context_menu = show_popover_menu(model, actions, "context", device_position);
    g_object_unref(model);
    g_object_unref(actions);

    g_signal_connect_swapped(m_context_menu, "closed", G_CALLBACK(+[](WebContentView* self) {
        self->close_popover_menu(self->m_context_menu);
    }),
        this);
}

void WebContentView::show_select_dropdown(u64 request_id, Gfx::IntRect select_rect, Vector<Web::HTML::SelectItem> const& items)
{
    // NB: Each request hears back once, so the request that a new one replaces closes without a choice.
    if (m_select_dropdown_request_id.has_value())
        select_dropdown_closed(m_select_dropdown_request_id.release_value(), {});
    close_popover_menu(m_select_dropdown);

    m_select_dropdown_request_id = request_id;
    m_select_dropdown_choice = {};

    MenuBuilder menu { "select"sv };
    auto add_option = [&](Web::HTML::SelectItemOption const& option) {
        // NB: The labels are the page's text, in which an underscore must not become a mnemonic.
        auto label = option.label.to_utf8().to_byte_string().replace("_"sv, "__"sv, ReplaceMode::All);
        menu.add_check_item(label, option.selected, [this, id = option.id] {
            m_select_dropdown_choice = id;
        },
            !option.disabled);
    };
    for (auto const& item : items) {
        item.visit(
            [&](Web::HTML::SelectItemOption const& option) { add_option(option); },
            [&](Web::HTML::SelectItemOptionGroup const& group) {
                menu.add_section(group.label.to_utf8().to_byte_string());
                for (auto const& option : group.items)
                    add_option(option);
                menu.add_section();
            },
            [&](Web::HTML::SelectItemSeparator const&) { menu.add_section(); },
            [&](Web::HTML::DataListSuggestion const&) {});
    }

    auto* model = menu.take_menu();
    auto* actions = menu.take_actions();
    // NB: The menu points at the whole select, so GTK opens it above the select when there is no room below.
    m_select_dropdown = show_popover_menu(model, actions, "select", select_rect, true);
    g_object_unref(model);
    g_object_unref(actions);

    // NB: The popover closes before GTK runs the action of the option picked, so the page hears of the choice once
    //     that action ran.
    g_signal_connect_swapped(m_select_dropdown, "closed", G_CALLBACK(+[](WebContentView* self) {
        self->close_popover_menu(self->m_select_dropdown);
        Core::deferred_invoke([view_id = self->view_id()] {
            if (auto* view = static_cast<WebContentView*>(RemoteView::find(view_id)))
                view->select_dropdown_did_close();
        });
    }),
        this);
}

// NB: The suggestions of a datalist show below the input as the user types, as the location bar's do: the popover takes
//     no focus, so typing goes on in the input and the page moves the highlight with the arrow keys.
void WebContentView::show_data_list_suggestions(u64 request_id, Gfx::IntRect input_rect, Vector<Web::HTML::SelectItem> const& items)
{
    // NB: The user dismissed these suggestions; the page asks again once the input changes.
    if (m_data_list_request_id == request_id && m_data_list_popover && !gtk_widget_get_visible(m_data_list_popover))
        return;
    if (!gtk_widget_has_focus(widget())) {
        hide_data_list_suggestions();
        select_dropdown_closed(request_id, {});
        return;
    }
    m_data_list_request_id = request_id;

    if (!m_data_list_popover) {
        m_data_list = GTK_LIST_BOX(gtk_list_box_new());
        gtk_list_box_set_selection_mode(m_data_list, GTK_SELECTION_SINGLE);
        gtk_list_box_set_activate_on_single_click(m_data_list, TRUE);
        gtk_widget_set_focusable(GTK_WIDGET(m_data_list), FALSE);
        g_signal_connect_swapped(m_data_list, "row-activated", G_CALLBACK(+[](WebContentView* self, GtkListBoxRow* row) {
            auto id = static_cast<u32>(reinterpret_cast<uintptr_t>(g_object_get_data(G_OBJECT(row), "suggestion-id")));
            self->dismiss_data_list_suggestions(id);
        }),
            this);

        auto* scrolled = gtk_scrolled_window_new();
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scrolled), TRUE);
        gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scrolled), 300);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), GTK_WIDGET(m_data_list));

        m_data_list_popover = gtk_popover_new();
        gtk_popover_set_child(GTK_POPOVER(m_data_list_popover), scrolled);
        gtk_popover_set_has_arrow(GTK_POPOVER(m_data_list_popover), FALSE);
        gtk_popover_set_autohide(GTK_POPOVER(m_data_list_popover), FALSE);
        gtk_popover_set_position(GTK_POPOVER(m_data_list_popover), GTK_POS_BOTTOM);
        gtk_widget_set_can_focus(m_data_list_popover, FALSE);
        gtk_widget_set_halign(m_data_list_popover, GTK_ALIGN_START);
        gtk_widget_add_css_class(m_data_list_popover, "menu");
        gtk_widget_add_css_class(m_data_list_popover, "suggestions");
        gtk_widget_set_parent(m_data_list_popover, widget());
    }

    gtk_list_box_remove_all(m_data_list);
    GtkListBoxRow* highlighted = nullptr;
    for (auto const& item : items) {
        if (!item.has<Web::HTML::DataListSuggestion>())
            continue;
        auto const& suggestion = item.get<Web::HTML::DataListSuggestion>();
        auto* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
        auto* value = gtk_label_new(suggestion.value.to_utf8().to_byte_string().characters());
        gtk_label_set_xalign(GTK_LABEL(value), 0);
        gtk_label_set_ellipsize(GTK_LABEL(value), PANGO_ELLIPSIZE_END);
        gtk_widget_set_hexpand(value, TRUE);
        gtk_box_append(GTK_BOX(box), value);
        if (!suggestion.label.is_empty()) {
            auto* label = gtk_label_new(suggestion.label.to_utf8().to_byte_string().characters());
            gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
            gtk_widget_add_css_class(label, "dim-label");
            gtk_box_append(GTK_BOX(box), label);
        }
        auto* row = gtk_list_box_row_new();
        gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
        gtk_widget_set_focusable(row, FALSE);
        g_object_set_data(G_OBJECT(row), "suggestion-id", reinterpret_cast<gpointer>(static_cast<uintptr_t>(suggestion.id)));
        gtk_list_box_append(m_data_list, row);
        if (suggestion.highlighted)
            highlighted = GTK_LIST_BOX_ROW(row);
    }
    if (highlighted)
        gtk_list_box_select_row(m_data_list, highlighted);
    else
        gtk_list_box_unselect_all(m_data_list);

    auto device_pixel_ratio = this->device_pixel_ratio();
    GdkRectangle rect {
        static_cast<int>(input_rect.x() / device_pixel_ratio),
        static_cast<int>(input_rect.y() / device_pixel_ratio),
        max(1, static_cast<int>(input_rect.width() / device_pixel_ratio)),
        max(1, static_cast<int>(input_rect.height() / device_pixel_ratio)),
    };
    gtk_widget_set_size_request(m_data_list_popover, rect.width, -1);
    gtk_popover_set_pointing_to(GTK_POPOVER(m_data_list_popover), &rect);
    if (!gtk_widget_get_visible(m_data_list_popover))
        gtk_popover_popup(GTK_POPOVER(m_data_list_popover));
    // NB: The highlighted suggestion stays in sight as the page moves the highlight past the ones that show.
    if (auto* viewport = gtk_widget_get_parent(GTK_WIDGET(m_data_list)); highlighted && GTK_IS_VIEWPORT(viewport))
        gtk_viewport_scroll_to(GTK_VIEWPORT(viewport), GTK_WIDGET(highlighted), nullptr);
}

void WebContentView::hide_data_list_suggestions()
{
    if (m_data_list_popover && gtk_widget_get_visible(m_data_list_popover))
        gtk_popover_popdown(GTK_POPOVER(m_data_list_popover));
}

void WebContentView::dismiss_data_list_suggestions(Optional<u32> choice)
{
    if (!m_data_list_popover || !gtk_widget_get_visible(m_data_list_popover) || !m_data_list_request_id.has_value())
        return;
    hide_data_list_suggestions();
    select_dropdown_closed(*m_data_list_request_id, choice);
}

void WebContentView::select_dropdown_did_close()
{
    if (auto request_id = m_select_dropdown_request_id; request_id.has_value()) {
        m_select_dropdown_request_id = {};
        select_dropdown_closed(*request_id, exchange(m_select_dropdown_choice, {}));
    }
}

Optional<RemoteView::ScreenRects> WebContentView::screen_rects() const
{
    auto* display = gdk_display_get_default();
    if (!display)
        return {};

    ScreenRects screen_rects;
    auto* monitors = gdk_display_get_monitors(display);
    for (guint i = 0; i < g_list_model_get_n_items(monitors); ++i) {
        auto* monitor = GDK_MONITOR(g_list_model_get_item(monitors, i));
        GdkRectangle geometry;
        gdk_monitor_get_geometry(monitor, &geometry);
        auto scale = gdk_monitor_get_scale(monitor);
        Web::DevicePixelRect rect {
            static_cast<int>(geometry.x * scale),
            static_cast<int>(geometry.y * scale),
            static_cast<int>(geometry.width * scale),
            static_cast<int>(geometry.height * scale),
        };
        screen_rects.rects.append(rect);
        // NB: Wayland does not tell what the panels of the desktop take from a screen.
        screen_rects.available_rects.append(rect);
        g_object_unref(monitor);
    }
    if (screen_rects.rects.is_empty())
        return {};
    return screen_rects;
}

}
