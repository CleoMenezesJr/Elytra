/*
 * Copyright (c) 2026, Johan Dahlin <jdahlin@gmail.com>
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/BrowserVersion.h>
#include <LibGfx/Bitmap.h>
#include <LibWebCommon/SecureContexts/AbstractOperations.h>
#include <LibWebView/CaptureAuthorizer.h>
#include <UI/Gtk/Application.h>
#include <UI/Gtk/BrowserWindow.h>
#include <UI/Gtk/Pickers.h>
#include <LibWebView/URL.h>
#include <UI/Gtk/Tab.h>
#include <UI/Gtk/WebCompatReportDialog.h>

namespace Ladybird {

static GdkTexture* texture_from_bitmap(Gfx::Bitmap const& bitmap)
{
    auto format = bitmap.format() == Gfx::BitmapFormat::BGRA8888 ? GDK_MEMORY_B8G8R8A8_PREMULTIPLIED : GDK_MEMORY_B8G8R8X8;
    auto* bytes = g_bytes_new(bitmap.scanline_u8(0), bitmap.pitch() * bitmap.height());
    auto* texture = gdk_memory_texture_new(bitmap.width(), bitmap.height(), format, bytes, bitmap.pitch());
    g_bytes_unref(bytes);
    return texture;
}

Tab::Tab(BrowserWindow& window, Optional<u64> hub_view_id, WebView::IsPrivate is_private)
    : Tab(window, DeferredTab {}, is_private)
{
    m_deferred_tab.clear();
    create_view(hub_view_id);
}

Tab::Tab(BrowserWindow& window, DeferredTab deferred_tab, WebView::IsPrivate is_private)
    : m_window(window)
    , m_is_private(is_private)
    , m_deferred_tab(move(deferred_tab))
{
    m_title = m_deferred_tab->title;
    // As in GNOME Web, the address of a hovered link shows in a bar over the bottom corner of the page.
    m_overlay = gtk_overlay_new();
    // NB: The developer tools go under the page, as in GNOME Web, and the page keeps what the user takes from it.
    m_content = adw_bin_new();
    g_object_ref_sink(m_content);
    adw_bin_set_child(ADW_BIN(m_content), m_overlay);

    m_link_label = gtk_label_new(nullptr);
    gtk_label_set_ellipsize(GTK_LABEL(m_link_label), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_max_width_chars(GTK_LABEL(m_link_label), 80);
    gtk_widget_set_halign(m_link_label, GTK_ALIGN_START);
    gtk_widget_set_valign(m_link_label, GTK_ALIGN_END);
    gtk_widget_set_can_target(m_link_label, FALSE);
    gtk_widget_add_css_class(m_link_label, "osd");
    gtk_widget_add_css_class(m_link_label, "toolbar");
    gtk_widget_set_visible(m_link_label, FALSE);
    gtk_overlay_add_overlay(GTK_OVERLAY(m_overlay), m_link_label);

    // NB: Each side has its arrow, so that a swipe that turns around fades one out and the other in.
    for (auto back : { true, false }) {
        auto* indicator = gtk_button_new_from_icon_name(back ? "go-previous-symbolic" : "go-next-symbolic");
        gtk_widget_add_css_class(indicator, "osd");
        gtk_widget_add_css_class(indicator, "circular");
        gtk_widget_add_css_class(indicator, "swipe-indicator");
        gtk_widget_set_halign(indicator, back ? GTK_ALIGN_START : GTK_ALIGN_END);
        gtk_widget_set_valign(indicator, GTK_ALIGN_CENTER);
        gtk_widget_set_can_target(indicator, FALSE);
        gtk_widget_set_can_focus(indicator, FALSE);
        gtk_widget_set_visible(indicator, FALSE);
        gtk_overlay_add_overlay(GTK_OVERLAY(m_overlay), indicator);
        (back ? m_swipe_back_indicator : m_swipe_forward_indicator) = indicator;
    }

    // NB: The cover takes the input that is meant for the page it hides.
    m_page_cover = adw_bin_new();
    gtk_widget_add_css_class(m_page_cover, "view");
    gtk_widget_set_visible(m_page_cover, FALSE);
    gtk_overlay_add_overlay(GTK_OVERLAY(m_overlay), m_page_cover);
}

void Tab::create_view(Optional<u64> hub_view_id)
{
    m_view = make<WebContentView>(hub_view_id, m_is_private);
    gtk_overlay_set_child(GTK_OVERLAY(m_overlay), m_view->widget());
    set_up_view_callbacks();
    update_crash_overlay();
}

void Tab::release_view_ui()
{
    if (!m_view)
        return;
    // A tab that goes away leaves its site's requests unanswered, which the site hears of as ignored.
    ignore_permission_prompts();
    if (m_paste_popover)
        close_paste_confirmation(false);
    // NB: The site hears that the user gave no answer, while the view is there for the answer to go to. The prompt goes
    //     before the view's other popovers, as it takes away its own.
    m_passkey_prompt = nullptr;
    // NB: The view's widget goes along with the tab, so the popovers it holds leave it now.
    for (auto* child = gtk_widget_get_first_child(m_view->widget()); child;) {
        auto* next = gtk_widget_get_next_sibling(child);
        if (GTK_IS_POPOVER(child))
            gtk_widget_unparent(child);
        child = next;
    }
    // NB: The dialog goes along with the tab, and tells the tab nothing as it goes.
    if (m_dialog) {
        g_signal_handlers_disconnect_by_data(m_dialog, this);
        adw_dialog_force_close(ADW_DIALOG(m_dialog));
        m_dialog = nullptr;
        m_prompt_entry = nullptr;
    }
    m_waiting_authentication_request.clear();
    m_shown_authentication_request.clear();
    m_navigation_covers_page = false;
    update_page_cover();
}

Tab::~Tab()
{
    if (m_page)
        g_signal_handlers_disconnect_by_data(m_page, this);
    g_signal_handlers_disconnect_by_data(adw_style_manager_get_default(), this);
    // NB: The Hub keeps the state of a discarded tab until it loads again, so a tab that goes before then lets it go.
    if (m_deferred_tab.has_value() && m_deferred_tab->discarded_tab_state_id.has_value())
        WebContentView::forget_state_of_discarded_tab(*m_deferred_tab->discarded_tab_state_id);
    release_view_ui();
    if (m_inspector)
        take_out_inspector();
    m_inspector.clear();
    g_object_unref(m_content);
    Application::background_tab_loader().did_close_tab();
}

Inspector& Tab::open_inspector()
{
    if (m_inspector)
        return *m_inspector;
    m_inspector = make<Inspector>(view().view_id());
    m_inspector->on_close = [this] { close_inspector(); };
    m_inspector->on_dock_changed = [this] {
        take_out_inspector();
        place_inspector();
    };
    place_inspector();
    return *m_inspector;
}

// NB: The tools leave the pane or their window, and the page is the pane's only child again.
void Tab::take_out_inspector()
{
    if (m_inspector_window) {
        auto* window = m_inspector_window;
        g_object_remove_weak_pointer(G_OBJECT(window), reinterpret_cast<gpointer*>(&m_inspector_window));
        m_inspector_window = nullptr;
        g_signal_handlers_disconnect_by_data(window, this);
        adw_window_set_content(ADW_WINDOW(window), nullptr);
        gtk_window_destroy(GTK_WINDOW(window));
        return;
    }
    if (!m_paned)
        return;
    g_object_ref(m_overlay);
    gtk_paned_set_start_child(GTK_PANED(m_paned), nullptr);
    gtk_paned_set_end_child(GTK_PANED(m_paned), nullptr);
    m_paned = nullptr;
    adw_bin_set_child(ADW_BIN(m_content), m_overlay);
    g_object_unref(m_overlay);
}

void Tab::place_inspector()
{
    auto* inspector = m_inspector->widget();
    auto dock = Inspector::dock();
    m_inspector->set_dock_layout(dock);

    if (dock == Inspector::Dock::Window) {
        // NB: The window belongs to the browser's, which it stays over and goes away with. The tools' own header bar
        //     is its header bar.
        auto* window = adw_window_new();
        gtk_window_set_application(GTK_WINDOW(window), gtk_window_get_application(m_window.gtk_window()));
        gtk_window_set_transient_for(GTK_WINDOW(window), m_window.gtk_window());
        gtk_window_set_destroy_with_parent(GTK_WINDOW(window), TRUE);
        gtk_window_set_default_size(GTK_WINDOW(window), 960, 640);
        gtk_window_set_title(GTK_WINDOW(window), ByteString::formatted("Developer Tools — {}", display_title()).characters());
        adw_window_set_content(ADW_WINDOW(window), inspector);
        g_signal_connect_swapped(window, "close-request", G_CALLBACK(+[](Tab* self) -> gboolean {
            self->close_inspector();
            return TRUE;
        }),
            this);
        m_inspector_window = window;
        g_object_add_weak_pointer(G_OBJECT(window), reinterpret_cast<gpointer*>(&m_inspector_window));
        gtk_window_present(GTK_WINDOW(window));
        return;
    }

    bool at_start = dock == Inspector::Dock::Left;
    auto length = dock == Inspector::Dock::Bottom ? gtk_widget_get_height(m_content) : gtk_widget_get_width(m_content);
    g_object_ref(m_overlay);
    adw_bin_set_child(ADW_BIN(m_content), nullptr);
    m_paned = gtk_paned_new(dock == Inspector::Dock::Bottom ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL);
    auto* paned = GTK_PANED(m_paned);
    gtk_paned_set_wide_handle(paned, TRUE);
    gtk_paned_set_start_child(paned, at_start ? inspector : m_overlay);
    gtk_paned_set_end_child(paned, at_start ? m_overlay : inspector);
    g_object_unref(m_overlay);
    gtk_paned_set_resize_start_child(paned, !at_start);
    gtk_paned_set_resize_end_child(paned, at_start);
    gtk_paned_set_shrink_start_child(paned, at_start);
    gtk_paned_set_shrink_end_child(paned, !at_start);

    // NB: The tools take about two fifths of the page at first, and keep what the user drags them to after.
    if (length <= 0)
        length = dock == Inspector::Dock::Bottom ? 700 : 1200;
    gtk_paned_set_position(paned, at_start ? length * 2 / 5 : length * 3 / 5);
    adw_bin_set_child(ADW_BIN(m_content), m_paned);
}

void Tab::close_inspector()
{
    if (!m_inspector)
        return;
    take_out_inspector();
    // NB: The inspector may be what asked to close, so it goes once it has returned.
    auto inspector = move(m_inspector);
    g_idle_add_once([](gpointer data) { delete static_cast<Inspector*>(data); }, inspector.leak_ptr());
    if (m_view)
        focus_view();
}

void Tab::toggle_inspector()
{
    if (m_inspector)
        close_inspector();
    else
        open_inspector();
}

void Tab::inspect_context_menu_element()
{
    open_inspector().inspect_context_menu_element();
}

void Tab::inspect_element_at(Gfx::IntPoint device_position)
{
    // NB: The page measures in CSS pixels, which the device's scale and the page's zoom both make bigger.
    auto scale = view().device_pixel_ratio() * view().zoom_level();
    if (scale <= 0)
        scale = 1;
    open_inspector().inspect_element_at(device_position.x() / scale, device_position.y() / scale);
}

void Tab::ensure_loaded()
{
    if (m_view)
        return;
    auto deferred_tab = m_deferred_tab.release_value();
    create_view({});
    if (deferred_tab.discarded_tab_state_id.has_value())
        m_view->restore_state_of_discarded_tab(*deferred_tab.discarded_tab_state_id);
    if (deferred_tab.session_tab_id.has_value())
        m_view->set_session_tab_id(*deferred_tab.session_tab_id);
    m_view->set_pinned(m_page && adw_tab_page_get_pinned(m_page));

    auto history = move(deferred_tab.history);
    if (!history.has_value() && deferred_tab.session_tab_id.has_value())
        history = m_window.session().load_tab_history(*deferred_tab.session_tab_id);
    if (deferred_tab.navigation.has_value())
        m_view->load(deferred_tab.navigation.release_value());
    else if (!history.has_value() || m_view->restore_session_history_from_snapshot(history.release_value()).is_error())
        m_view->load(deferred_tab.url);

    if (m_page) {
        adw_tab_page_set_loading(m_page, m_view->is_loading());
        update_audio_indicator();
    }
    // NB: Extensions hear of the tab's view now that it has one.
    m_window.report_window_to_hub();
}

void Tab::discard()
{
    // NB: The Hub decides which tabs to discard. The user may have selected or pinned the tab while the request was on
    //     its way, and a tab that asks the user something would lose the question.
    if (!m_view)
        return;
    if (m_window.is_current_tab(*this) || (m_page && adw_tab_page_get_pinned(m_page)) || m_dialog || m_current_permission_prompt.has_value()
        || !m_pending_permission_prompts.is_empty() || m_paste_popover || m_passkey_prompt || m_inspector || m_window.tab_is_busy(*this)) {
        m_view->decline_discard();
        return;
    }
    if (!m_view->session_tab_id().has_value()) {
        dbgln("Unable to discard tab {}", m_view->url());
        m_view->decline_discard();
        return;
    }

    // NB: The Hub has the final say, as the tab may have started to do something the user would miss since it asked.
    auto discarded_tab_state_id = m_view->keep_state_for_discarding();
    if (!discarded_tab_state_id.has_value())
        return;

    m_deferred_tab = DeferredTab {
        .session_tab_id = m_view->session_tab_id(),
        .url = m_view->url(),
        .title = m_title,
        .favicon_image = {},
        .history = m_view->session_history_snapshot(),
        .discarded_tab_state_id = discarded_tab_state_id,
        .navigation = {},
    };
    release_view_ui();
    set_hovered_link({});
    gtk_overlay_set_child(GTK_OVERLAY(m_overlay), nullptr);
    if (m_crash_overlay)
        gtk_widget_set_visible(GTK_WIDGET(m_crash_overlay), FALSE);
    m_find_result = {};
    // NB: The tab keeps its title and favicon, and shows that it does nothing until it loads again.
    m_view = nullptr;
    if (m_page) {
        adw_tab_page_set_loading(m_page, FALSE);
        update_audio_indicator();
    }
    m_window.report_window_to_hub();
}

URL::URL Tab::url() const
{
    if (m_view)
        return m_view->url();
    return m_deferred_tab->url;
}

Optional<SessionTabId> Tab::session_tab_id() const
{
    if (m_view)
        return m_view->session_tab_id();
    return m_deferred_tab->session_tab_id;
}

void Tab::set_session_tab_id(SessionTabId session_tab_id)
{
    if (m_view)
        m_view->set_session_tab_id(session_tab_id);
    else
        m_deferred_tab->session_tab_id = session_tab_id;
}

void Tab::clear_session_tab_id()
{
    if (m_view)
        m_view->clear_session_tab_id();
    else
        m_deferred_tab->session_tab_id = {};
}

// The browser's icons have their colors for a dark style in a media query, which GTK doesn't evaluate. With a dark
// style, the query's rules apply without it, and win over those before them.
static ByteString svg_for_style(StringView svg, bool dark)
{
    static constexpr auto dark_query = "@media (prefers-color-scheme: dark)"sv;
    auto query = svg.find(dark_query);
    if (!dark || !query.has_value())
        return svg;
    auto open = svg.find('{', *query);
    if (!open.has_value())
        return svg;
    size_t depth = 0;
    for (size_t i = *open; i < svg.length(); ++i) {
        if (svg[i] == '{') {
            ++depth;
        } else if (svg[i] == '}' && --depth == 0) {
            return ByteString::formatted("{}{}{}", svg.substring_view(0, *query), svg.substring_view(*open + 1, i - *open - 1), svg.substring_view(i + 1));
        }
    }
    return svg;
}

// NB: GTK draws an SVG itself, which GdkTexture would have a loader process decode, and that process may not run in the
//     sandbox. The icon is drawn at twice the size of a tab's icon, for screens that scale by two.
static GdkTexture* texture_from_svg(GBytes* bytes, GtkWidget* widget)
{
    static constexpr int size = 32;
    auto* svg = gtk_svg_new_from_bytes(bytes);
    auto* snapshot = gtk_snapshot_new();
    gdk_paintable_snapshot(GDK_PAINTABLE(svg), snapshot, size, size);
    auto* node = gtk_snapshot_free_to_node(snapshot);
    g_object_unref(svg);
    if (!node)
        return nullptr;
    auto* renderer = gsk_cairo_renderer_new();
    GdkTexture* texture = nullptr;
    if (gsk_renderer_realize_for_display(renderer, gtk_widget_get_display(widget), nullptr)) {
        auto bounds = GRAPHENE_RECT_INIT(0, 0, size, size);
        texture = gsk_renderer_render_texture(renderer, node, &bounds);
        gsk_renderer_unrealize(renderer);
    }
    g_object_unref(renderer);
    gsk_render_node_unref(node);
    return texture;
}

void Tab::apply_favicon_image(ByteBuffer const& image)
{
    if (!m_page)
        return;
    auto text = StringView { image.bytes() }.trim_whitespace();
    auto is_svg = text.starts_with("<svg"sv) || (text.starts_with("<?xml"sv) && text.contains("<svg"sv));
    GBytes* bytes = nullptr;
    if (is_svg) {
        auto svg = svg_for_style(StringView { image.bytes() }, adw_style_manager_get_dark(adw_style_manager_get_default()));
        bytes = g_bytes_new(svg.characters(), svg.length());
    } else {
        bytes = g_bytes_new(image.data(), image.size());
    }
    auto* texture = is_svg ? texture_from_svg(bytes, m_overlay) : gdk_texture_new_from_bytes(bytes, nullptr);
    if (texture) {
        adw_tab_page_set_icon(m_page, G_ICON(texture));
        g_object_unref(texture);
    }
    g_bytes_unref(bytes);
}

void Tab::detach_page()
{
    if (!m_page)
        return;
    g_signal_handlers_disconnect_by_data(m_page, this);
    m_page = nullptr;
}

void Tab::set_page(AdwTabPage* page)
{
    m_page = page;
    // NB: The Hub discards no pinned tab, so it hears which tabs are pinned.
    g_signal_connect_swapped(m_page, "notify::pinned", G_CALLBACK(+[](Tab* self, GParamSpec*) {
        if (self->m_view && self->m_page)
            self->m_view->set_pinned(adw_tab_page_get_pinned(self->m_page));
    }),
        this);
    if (m_view)
        m_view->set_pinned(adw_tab_page_get_pinned(m_page));
    update_page_title();
    adw_tab_page_set_loading(m_page, m_view && m_view->is_loading());
    adw_tab_page_set_indicator_activatable(m_page, TRUE);
    update_audio_indicator();
    if (m_deferred_tab.has_value() && m_deferred_tab->favicon_image.has_value()) {
        apply_favicon_image(*m_deferred_tab->favicon_image);
        // NB: The icon follows the style of the system, as the page's own would, until the tab loads.
        g_signal_connect_swapped(adw_style_manager_get_default(), "notify::dark", G_CALLBACK(+[](Tab* self, GParamSpec*) {
            if (self->m_deferred_tab.has_value() && self->m_deferred_tab->favicon_image.has_value())
                self->apply_favicon_image(*self->m_deferred_tab->favicon_image);
        }),
            this);
    }
}

// NB: As in GNOME Web, a tab playing sound, or muted, says so with an icon that mutes or unmutes it when clicked. A muted
//     tab keeps the icon, as it is the way to unmute it.
void Tab::update_audio_indicator()
{
    if (!m_page)
        return;
    if (!m_view) {
        adw_tab_page_set_indicator_icon(m_page, nullptr);
        return;
    }
    auto muted = m_view->page_mute_state() == Web::HTML::MuteState::Muted;
    auto playing = m_view->tab_indicator_visible(WebView::TabIndicator::PlayingAudio);
    if (!muted && !playing) {
        adw_tab_page_set_indicator_icon(m_page, nullptr);
        return;
    }
    auto* icon = g_themed_icon_new(muted ? "audio-volume-muted-symbolic" : "audio-volume-high-symbolic");
    adw_tab_page_set_indicator_icon(m_page, icon);
    adw_tab_page_set_indicator_tooltip(m_page, muted ? "Unmute Tab" : "Mute Tab");
    g_object_unref(icon);
}

ByteString Tab::display_title() const
{
    if (!m_title.is_empty())
        return m_title.to_utf8().to_byte_string();
    auto url = this->url();
    if (url.serialize().is_empty() || url == URL::about_blank())
        return "New Tab";
    return url.to_byte_string();
}

void Tab::update_page_title()
{
    if (!m_page)
        return;
    auto title = display_title();
    // NB: For debugging, the title may tell which process the page runs in, as in the Qt frontend.
    if (ApplicationCore::settings().config_variable_as_bool(WebView::ConfigVariableID::ShowWebContentProcessIDInTabTitle) && m_view && m_view->web_content_pid() > 0)
        title = ByteString::formatted("{} [{}]", title, m_view->web_content_pid());
    adw_tab_page_set_title(m_page, title.characters());
    adw_tab_page_set_tooltip(m_page, title.characters());
}

void Tab::focus_view()
{
    gtk_widget_grab_focus(view().widget());
}

void Tab::set_hovered_link(Optional<URL::URL const&> url)
{
    if (!url.has_value()) {
        gtk_widget_set_visible(m_link_label, FALSE);
        return;
    }
    auto text = url->to_byte_string();
    gtk_label_set_text(GTK_LABEL(m_link_label), text.characters());
    gtk_widget_set_visible(m_link_label, TRUE);
}

void Tab::set_up_view_callbacks()
{
    auto& view = *m_view;
    update_swipe_indicator_colors();

    view.on_title_change = [this](Utf16String const& title) {
        m_title = title;
        update_page_title();
        m_window.view_state_did_change(*this);
    };

    view.on_url_change = [this](URL::URL const&) {
        update_page_title();
        m_window.view_state_did_change(*this);
    };

    view.on_loading_state_change = [this](bool is_loading) {
        if (m_page)
            adw_tab_page_set_loading(m_page, is_loading);
        m_window.view_state_did_change(*this);
        Application::background_tab_loader().did_change_loading(*this);
    };

    view.on_state_change = [this](Hub::ViewState const&) {
        update_swipe_indicator_colors();
        update_audio_indicator();
        m_window.view_state_did_change(*this);
    };

    view.on_favicon_change = [this](Optional<Gfx::Bitmap const&> bitmap) {
        if (!m_page)
            return;
        if (!bitmap.has_value()) {
            adw_tab_page_set_icon(m_page, nullptr);
            return;
        }
        auto* texture = texture_from_bitmap(*bitmap);
        adw_tab_page_set_icon(m_page, G_ICON(texture));
        g_object_unref(texture);
    };

    view.on_link_hover = [this](URL::URL const& url) { set_hovered_link(url); };
    view.on_link_unhover = [this] { set_hovered_link({}); };

    view.on_activate_tab = [this] {
        m_window.activate_tab(*this);
        m_window.present();
    };

    view.on_close = [this] {
        m_window.close_tab(*this);
    };

    view.on_open_new_view = [this](Web::HTML::ActivateTab activate_tab, Web::HTML::WebViewHints hints, u64 view_id) {
        // A page that asks for a popup gets a window of its own, as in the Qt frontend.
        if (hints.popup) {
            Application::the().open_popup_window(hints, m_is_private, view_id, m_view ? m_view->device_pixel_ratio() : 1.0);
            return;
        }
        m_window.new_tab_for_hub_view(view_id, activate_tab);
    };

    view.on_urls_dropped = [this](Vector<URL::URL> const& urls) {
        // The first link opens here, where it was dropped, and the others in tabs after this one.
        if (urls.is_empty())
            return;
        m_view->load_from_user_input(urls.first());
        for (size_t i = 1; i < urls.size(); ++i) {
            if (WebView::is_url_handled_internally(urls[i]))
                m_window.new_tab_from_url(urls[i], Web::HTML::ActivateTab::No);
            else
                m_view->open_url_in_new_tab(urls[i], Web::HTML::ActivateTab::No);
        }
    };

    view.on_unhandled_key = [this](guint keyval, GdkModifierType state) {
        m_window.handle_unhandled_key(keyval, state);
    };

    view.on_request_file_picker = [this](Web::HTML::FileFilter const& accepted_file_types, Web::HTML::AllowMultipleFiles allow_multiple_files) {
        show_file_picker(*m_view, accepted_file_types, allow_multiple_files);
    };
    view.on_request_color_picker = [this](Color current_color) {
        show_color_picker(*m_view, current_color);
    };
    view.on_request_date_picker = [this](Utf16String const& input_type, Utf16String const& value, Utf16String const& minimum, Utf16String const& maximum) {
        show_date_picker(*m_view, input_type, value, minimum, maximum);
    };

    view.on_find_in_page = [this](size_t current_match_index, Optional<size_t> const& total_match_count) {
        m_find_result = FindResult { current_match_index, total_match_count };
        m_window.find_in_page_result_changed(*this);
    };

    view.on_request_permission = [this](WebView::PermissionPromptRequest const& request, WebView::PermissionPromptCallback on_outcome) {
        enqueue_permission_prompt(request, move(on_outcome));
    };
    view.on_cancel_permission_prompt = [this](WebView::PermissionPromptRequest const& request) {
        cancel_permission_prompt(request);
    };

    view.on_request_paste_confirmation = [this](Function<void(bool)> on_answer) {
        show_paste_confirmation(move(on_answer));
    };
    view.on_cancel_paste_confirmation = [this] {
        if (m_paste_popover) {
            m_paste_answer = nullptr;
            close_paste_confirmation(false);
        }
    };

    view.on_request_passkey_choice = [this](WebView::PasskeyChoiceKind kind, String const& rp_id, Vector<Utf16String> const& options, WebView::PasskeyChoiceCallback on_choice) {
        passkey_prompt().show_choice(kind, rp_id, options, move(on_choice));
    };
    view.on_request_security_key_prompt = [this](WebView::SecurityKeyPromptKind kind, String const& rp_id, ReadonlyBytes qr_code, Function<void()> on_cancel) {
        passkey_prompt().show_security_key_prompt(kind, rp_id, qr_code, move(on_cancel));
    };
    view.on_update_phone_prompt = [this](WebView::PhonePromptState state) {
        if (m_passkey_prompt)
            m_passkey_prompt->show_phone_state(state);
    };
    view.on_request_pin = [this](WebView::PinPromptReason reason, String const& rp_id, Function<void(Optional<String>)> on_pin) {
        passkey_prompt().show_pin_prompt(reason, rp_id, move(on_pin));
    };
    view.on_show_passkey_message = [this](WebView::PasskeyMessage message, String const& rp_id) {
        passkey_prompt().show_message(message, rp_id);
    };
    view.on_dismiss_passkey_prompt = [this] {
        if (m_passkey_prompt)
            m_passkey_prompt->dismiss();
    };

    view.on_pointer_lock_changed = [this] {
        m_window.pointer_lock_changed(*this);
    };

    view.on_fullscreen_window = [this] {
        m_window.enter_page_fullscreen(*this);
    };
    view.on_exit_fullscreen_window = [this] {
        m_window.exit_page_fullscreen(BrowserWindow::FullscreenExitInitiatedBy::Page, this);
    };
    // NB: Only the tab on display may change its window, as a page of a tab in the background could otherwise move the
    //     window under whatever the user is doing.
    view.on_maximize_window = [this] {
        if (m_window.is_current_tab(*this))
            gtk_window_maximize(m_window.gtk_window());
    };
    view.on_minimize_window = [this] {
        if (m_window.is_current_tab(*this))
            gtk_window_minimize(m_window.gtk_window());
    };
    view.on_restore_window = [this] {
        if (m_window.is_current_tab(*this))
            gtk_window_unmaximize(m_window.gtk_window());
    };

    view.on_request_website_issue_report = [this] {
        WebCompatReportDialog::present(m_window, *this);
    };

    view.on_swipe_progress = [this](double progress) {
        update_swipe_indicator(progress);
    };

    view.on_discard = [this] {
        // NB: The view goes with the discard, so it goes once the view has told of the request.
        //     The tab owns its view, so while the view is there, so is the tab.
        Core::deferred_invoke([this, view_id = m_view->view_id()] {
            if (RemoteView::find(view_id))
                discard();
        });
    };

    view.on_crash_overlay_state_change = [this](bool) {
        update_crash_overlay();
    };
    // NB: The report may be saved after the overlay shows, which then offers to review it.
    view.on_crash_report_saved = [this] {
        update_crash_overlay();
    };

    // NB: What the crashed page asked the user about, its replacement does not get an answer to.
    view.on_web_content_crashed = [this](auto) {
        ignore_permission_prompts();
        if (m_paste_popover)
            close_paste_confirmation(false);
    };

    view.on_request_alert = [this](Utf16String const& message) { show_alert(message); };
    view.on_request_confirm = [this](Utf16String const& message) { show_confirm(message); };
    view.on_request_prompt = [this](Utf16String const& message, Utf16String const& default_value) { show_prompt(message, default_value); };
    view.on_request_set_prompt_text = [this](Utf16String const& text) {
        if (m_prompt_entry) {
            auto utf8 = text.to_utf8().to_byte_string();
            gtk_editable_set_text(GTK_EDITABLE(m_prompt_entry), utf8.characters());
        }
    };
    view.on_request_before_unload = [this](String const&, Function<void(bool)> on_complete) {
        show_before_unload(move(on_complete));
    };
    view.on_request_authentication = [this](u64 request_id, URL::URL const& url, bool navigates_top_level_traversable) {
        m_waiting_authentication_request = AuthenticationRequest { request_id, url, navigates_top_level_traversable };
        show_the_waiting_authentication_request();
    };
    view.on_page_cover_change = [this](bool is_covered) {
        m_navigation_covers_page = is_covered;
        update_page_cover();
    };
    view.on_cancel_authentication_request = [this](u64 request_id) {
        if (m_waiting_authentication_request.has_value() && m_waiting_authentication_request->id == request_id)
            m_waiting_authentication_request.clear();
        if (m_shown_authentication_request != request_id)
            return;
        // NB: The request is gone, so the dialog closes without an answer.
        m_shown_authentication_request.clear();
        if (m_dialog)
            adw_dialog_force_close(ADW_DIALOG(m_dialog));
    };
    view.on_request_accept_dialog = [this] {
        if (m_dialog)
            g_signal_emit_by_name(m_dialog, "response", "ok");
    };
    view.on_request_dismiss_dialog = [this] {
        if (m_dialog)
            adw_dialog_close(ADW_DIALOG(m_dialog));
    };
}

void Tab::present_dialog(AdwAlertDialog* dialog)
{
    if (m_dialog) {
        // NB: A dialog for credentials that another dialog takes the place of signs in with none.
        answer_the_shown_authentication_request({}, {});
        adw_dialog_force_close(ADW_DIALOG(m_dialog));
    }
    m_dialog = dialog;
    set_hovered_link({});

    g_signal_connect_swapped(dialog, "closed", G_CALLBACK(+[](Tab* self, AdwDialog* dialog) {
        if (self->m_dialog == ADW_ALERT_DIALOG(dialog)) {
            self->m_dialog = nullptr;
            self->m_prompt_entry = nullptr;
        }
        self->show_the_waiting_authentication_request();
    }),
        this);

    // NB: A page's dialog belongs to its tab, so the user must first see the tab it comes from.
    m_window.activate_tab(*this);
    adw_dialog_present(ADW_DIALOG(dialog), m_view->widget());
}

// The heading of a page's dialog names the site it comes from, as GNOME Web's does, so the user knows who asks.
static ByteString dialog_heading_for(WebContentView const& view)
{
    auto origin = view.url().origin();
    if (origin.is_opaque())
        return "This Page Says";
    return ByteString::formatted("{} Says", origin.serialize());
}

void Tab::show_alert(Utf16String const& message)
{
    auto heading = dialog_heading_for(*m_view);
    auto body = message.to_utf8().to_byte_string();
    auto* dialog = ADW_ALERT_DIALOG(adw_alert_dialog_new(heading.characters(), body.characters()));
    adw_alert_dialog_add_response(dialog, "ok", "_OK");
    adw_alert_dialog_set_close_response(dialog, "ok");
    g_signal_connect_swapped(dialog, "response", G_CALLBACK(+[](Tab* self, char const*) {
        self->m_view->alert_closed();
    }),
        this);
    present_dialog(dialog);
}

void Tab::show_confirm(Utf16String const& message)
{
    auto heading = dialog_heading_for(*m_view);
    auto body = message.to_utf8().to_byte_string();
    auto* dialog = ADW_ALERT_DIALOG(adw_alert_dialog_new(heading.characters(), body.characters()));
    adw_alert_dialog_add_responses(dialog, "cancel", "_Cancel", "ok", "_OK", nullptr);
    adw_alert_dialog_set_response_appearance(dialog, "ok", ADW_RESPONSE_SUGGESTED);
    adw_alert_dialog_set_default_response(dialog, "ok");
    adw_alert_dialog_set_close_response(dialog, "cancel");
    g_signal_connect_swapped(dialog, "response", G_CALLBACK(+[](Tab* self, char const* response) {
        self->m_view->confirm_closed(StringView { response, strlen(response) } == "ok"sv);
    }),
        this);
    present_dialog(dialog);
}

void Tab::show_prompt(Utf16String const& message, Utf16String const& default_value)
{
    auto heading = dialog_heading_for(*m_view);
    auto body = message.to_utf8().to_byte_string();
    auto* dialog = ADW_ALERT_DIALOG(adw_alert_dialog_new(heading.characters(), body.characters()));
    adw_alert_dialog_add_responses(dialog, "cancel", "_Cancel", "ok", "_OK", nullptr);
    adw_alert_dialog_set_response_appearance(dialog, "ok", ADW_RESPONSE_SUGGESTED);
    adw_alert_dialog_set_default_response(dialog, "ok");
    adw_alert_dialog_set_close_response(dialog, "cancel");

    auto* entry = gtk_entry_new();
    auto initial_text = default_value.to_utf8().to_byte_string();
    gtk_editable_set_text(GTK_EDITABLE(entry), initial_text.characters());
    gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
    adw_alert_dialog_set_extra_child(dialog, entry);

    g_signal_connect_swapped(dialog, "response", G_CALLBACK(+[](Tab* self, char const* response) {
        Optional<Utf16String> text;
        if (StringView { response, strlen(response) } == "ok"sv && self->m_prompt_entry) {
            auto const* entered = gtk_editable_get_text(GTK_EDITABLE(self->m_prompt_entry));
            text = Utf16String::from_utf8(StringView { entered, strlen(entered) });
        }
        self->m_view->prompt_closed(text);
    }),
        this);
    present_dialog(dialog);
    m_prompt_entry = GTK_ENTRY(entry);
}

void Tab::show_the_waiting_authentication_request()
{
    if (!m_waiting_authentication_request.has_value() || m_dialog)
        return;
    auto request = m_waiting_authentication_request.release_value();

    auto is_the_site_of_the_tab = request.navigates_top_level_traversable || request.url.origin().is_same_site(m_view->url().origin());
    StringBuilder body;
    body.append(is_the_site_of_the_tab ? "This site is asking you to sign in."sv : "Another site than the one in this tab is asking you to sign in."sv);
    if (Web::SecureContexts::is_url_potentially_trustworthy(request.url) != Web::SecureContexts::Trustworthiness::PotentiallyTrustworthy)
        body.append(" Your connection to it is not private."sv);
    auto heading = request.url.origin().serialize().to_byte_string();
    auto body_text = body.to_byte_string();

    auto* dialog = ADW_ALERT_DIALOG(adw_alert_dialog_new(heading.characters(), body_text.characters()));
    adw_alert_dialog_add_responses(dialog, "cancel", "_Cancel", "sign-in", "_Sign In", nullptr);
    adw_alert_dialog_set_response_appearance(dialog, "sign-in", ADW_RESPONSE_SUGGESTED);
    adw_alert_dialog_set_default_response(dialog, "sign-in");
    adw_alert_dialog_set_close_response(dialog, "cancel");

    auto* list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
    gtk_widget_add_css_class(list, "boxed-list");
    auto* username_row = adw_entry_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(username_row), "Username");
    adw_entry_row_set_activates_default(ADW_ENTRY_ROW(username_row), TRUE);
    auto* password_row = adw_password_entry_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(password_row), "Password");
    adw_entry_row_set_activates_default(ADW_ENTRY_ROW(password_row), TRUE);
    gtk_list_box_append(GTK_LIST_BOX(list), username_row);
    gtk_list_box_append(GTK_LIST_BOX(list), password_row);
    adw_alert_dialog_set_extra_child(dialog, list);
    g_object_set_data(G_OBJECT(dialog), "username-row", username_row);
    g_object_set_data(G_OBJECT(dialog), "password-row", password_row);

    g_signal_connect(dialog, "response", G_CALLBACK(+[](AdwAlertDialog* dialog, char const* response, Tab* self) {
        if (StringView { response, strlen(response) } != "sign-in"sv) {
            self->answer_the_shown_authentication_request({}, {});
            return;
        }
        auto const* username = gtk_editable_get_text(GTK_EDITABLE(g_object_get_data(G_OBJECT(dialog), "username-row")));
        auto const* password = gtk_editable_get_text(GTK_EDITABLE(g_object_get_data(G_OBJECT(dialog), "password-row")));
        self->answer_the_shown_authentication_request(
            Utf16String::from_utf8(StringView { username, strlen(username) }),
            Utf16String::from_utf8(StringView { password, strlen(password) }));
    }),
        this);

    present_dialog(dialog);
    m_shown_authentication_request = request.id;
    update_page_cover();
    gtk_widget_grab_focus(username_row);
}

void Tab::answer_the_shown_authentication_request(Optional<Utf16String> username, Utf16String password)
{
    auto request_id = m_shown_authentication_request;
    if (!request_id.has_value())
        return;
    m_shown_authentication_request.clear();
    m_view->authentication_closed(*request_id, username, password);
}

void Tab::update_page_cover()
{
    // The cover comes with the dialog of the first request, and stays while the navigation asks.
    if (!m_navigation_covers_page)
        gtk_widget_set_visible(m_page_cover, FALSE);
    else if (m_shown_authentication_request.has_value())
        gtk_widget_set_visible(m_page_cover, TRUE);
}

void Tab::show_before_unload(Function<void(bool)> on_complete)
{
    auto* dialog = ADW_ALERT_DIALOG(adw_alert_dialog_new("Leave Page?", "Changes you made may not be saved."));
    adw_alert_dialog_add_responses(dialog, "stay", "_Stay", "leave", "_Leave", nullptr);
    adw_alert_dialog_set_response_appearance(dialog, "leave", ADW_RESPONSE_DESTRUCTIVE);
    adw_alert_dialog_set_default_response(dialog, "stay");
    adw_alert_dialog_set_close_response(dialog, "stay");

    auto* heap_callback = new Function<void(bool)>(move(on_complete));
    g_signal_connect_data(dialog, "response", G_CALLBACK(+[](AdwAlertDialog*, char const* response, gpointer user_data) {
        auto& callback = *static_cast<Function<void(bool)>*>(user_data);
        if (callback)
            exchange(callback, nullptr)(StringView { response, strlen(response) } == "leave"sv);
    }),
        heap_callback, [](gpointer user_data, GClosure*) {
            // NB: A dialog that goes without an answer, as when the tab does, leaves the page where it is.
            auto* callback = static_cast<Function<void(bool)>*>(user_data);
            if (*callback)
                (*callback)(false);
            delete callback; }, static_cast<GConnectFlags>(0));
    present_dialog(dialog);
}

void Tab::did_become_current(bool is_current)
{
    if (m_is_current == is_current)
        return;
    m_is_current = is_current;
    // NB: A prompt waits, unanswered, while its tab is not shown.
    if (is_current)
        present_permission_prompt();
    else
        hide_permission_prompt();
}

static ByteString requester_text(WebView::PermissionPromptRequest const& request)
{
    if (request.is_file)
        return "This file";
    if (request.top_level_origin.is_opaque())
        return "This page";
    auto host = request.top_level_origin.host().serialize().to_byte_string();
    if (auto port = request.top_level_origin.port(); port.has_value())
        return ByteString::formatted("{}:{}", host, *port);
    return host;
}

static StringView feature_text(Web::Permissions::PermissionName name)
{
    switch (name) {
    case Web::Permissions::PermissionName::Camera:
        return "use your camera"sv;
    case Web::Permissions::PermissionName::Geolocation:
        return "know your location"sv;
    case Web::Permissions::PermissionName::Microphone:
        return "use your microphone"sv;
    case Web::Permissions::PermissionName::Notifications:
        return "send you notifications"sv;
    }
    VERIFY_NOT_REACHED();
}

static char const* feature_icon_name(Web::Permissions::PermissionName name)
{
    switch (name) {
    case Web::Permissions::PermissionName::Camera:
        return "camera-web-symbolic";
    case Web::Permissions::PermissionName::Geolocation:
        return "mark-location-symbolic";
    case Web::Permissions::PermissionName::Microphone:
        return "audio-input-microphone-symbolic";
    case Web::Permissions::PermissionName::Notifications:
        return "preferences-system-notifications-symbolic";
    }
    VERIFY_NOT_REACHED();
}

void Tab::enqueue_permission_prompt(WebView::PermissionPromptRequest request, WebView::PermissionPromptCallback on_outcome)
{
    m_pending_permission_prompts.append({ move(request), move(on_outcome) });
    if (!m_current_permission_prompt.has_value())
        show_next_permission_prompt();
}

void Tab::cancel_permission_prompt(WebView::PermissionPromptRequest const& request)
{
    // NB: A request that was settled elsewhere closes without an answer.
    m_pending_permission_prompts.remove_all_matching([&](auto const& pending) { return pending.request.is_same_request_as(request); });
    if (!m_current_permission_prompt.has_value() || !m_current_permission_prompt->request.is_same_request_as(request))
        return;
    m_current_permission_prompt = {};
    hide_permission_prompt();
    show_next_permission_prompt();
}

void Tab::ignore_permission_prompts()
{
    auto pending = move(m_pending_permission_prompts);
    if (m_current_permission_prompt.has_value())
        finish_permission_prompt(Web::Permissions::PromptOutcome::Ignored);
    for (auto& entry : pending)
        entry.on_outcome(Web::Permissions::PromptOutcome::Ignored);
}

void Tab::show_next_permission_prompt()
{
    if (m_current_permission_prompt.has_value() || m_pending_permission_prompts.is_empty())
        return;
    m_current_permission_prompt = m_pending_permission_prompts.take_first();
    present_permission_prompt();
}

// The prompt comes from the top of the page, just below the address that names the site that asks.
void Tab::present_permission_prompt()
{
    if (!m_current_permission_prompt.has_value() || !m_is_current || m_permission_popover)
        return;
    auto const& request = m_current_permission_prompt->request;
    auto is_notice = request.kind == WebView::PermissionPromptKind::SystemDeniedNotice;
    auto feature = feature_text(request.name);

    auto* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_size_request(content, 320, -1);
    gtk_widget_set_margin_top(content, 6);
    gtk_widget_set_margin_bottom(content, 6);
    gtk_widget_set_margin_start(content, 6);
    gtk_widget_set_margin_end(content, 6);

    auto* header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    auto* icon = gtk_image_new_from_icon_name(feature_icon_name(request.name));
    gtk_image_set_icon_size(GTK_IMAGE(icon), GTK_ICON_SIZE_LARGE);
    gtk_widget_set_valign(icon, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(header), icon);
    auto title = is_notice ? ByteString::formatted(BROWSER_NAME " Can’t {}", feature) : ByteString::formatted("{} wants to {}", requester_text(request), feature);
    auto* title_label = gtk_label_new(title.characters());
    gtk_label_set_wrap(GTK_LABEL(title_label), TRUE);
    gtk_label_set_xalign(GTK_LABEL(title_label), 0);
    gtk_widget_add_css_class(title_label, "heading");
    gtk_box_append(GTK_BOX(header), title_label);
    gtk_box_append(GTK_BOX(content), header);

    auto add_body = [&](ByteString const& text) {
        auto* label = gtk_label_new(text.characters());
        gtk_label_set_wrap(GTK_LABEL(label), TRUE);
        gtk_label_set_xalign(GTK_LABEL(label), 0);
        gtk_widget_add_css_class(label, "dim-label");
        gtk_box_append(GTK_BOX(content), label);
    };
    // The system asks whether Ladybird may use the feature right after this prompt, where it has not been asked yet.
    if (request.show_os_hint)
        add_body(ByteString::formatted("Your system will then ask you to let " BROWSER_NAME " {}.", feature));
    if (is_notice)
        add_body(ByteString::formatted("Your system’s privacy settings don’t let " BROWSER_NAME " {}.", feature));

    // Where the site leaves the choice of device to the user, the allowing answers are for the one picked here.
    m_permission_device_picker = nullptr;
    if (!is_notice && request.devices.size() > 1) {
        auto* labels = gtk_string_list_new(nullptr);
        guint selected = 0;
        for (size_t i = 0; i < request.devices.size(); ++i) {
            auto const& device = request.devices[i];
            auto label = device.label.is_empty() ? ByteString { "Unnamed Device" } : device.label.to_byte_string();
            gtk_string_list_append(labels, label.characters());
            if (device.is_default)
                selected = i;
        }
        m_permission_device_picker = GTK_DROP_DOWN(gtk_drop_down_new(G_LIST_MODEL(labels), nullptr));
        gtk_drop_down_set_selected(m_permission_device_picker, selected);
        gtk_accessible_update_property(GTK_ACCESSIBLE(m_permission_device_picker), GTK_ACCESSIBLE_PROPERTY_LABEL, "Device", -1);
        gtk_box_append(GTK_BOX(content), GTK_WIDGET(m_permission_device_picker));
    }

    // NB: The browser recommends no answer, so no button is the suggested one.
    auto* buttons = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    auto add_button = [&](char const* label, Web::Permissions::PromptOutcome outcome, bool opens_settings = false) {
        auto* button = gtk_button_new_with_mnemonic(label);
        g_object_set_data(G_OBJECT(button), "outcome", GUINT_TO_POINTER(static_cast<guint>(outcome)));
        g_object_set_data(G_OBJECT(button), "opens-settings", GUINT_TO_POINTER(opens_settings));
        g_signal_connect(button, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer user_data) {
            auto& tab = *static_cast<Tab*>(user_data);
            if (g_object_get_data(G_OBJECT(button), "opens-settings") && tab.m_current_permission_prompt.has_value()) {
                if (auto device = WebView::capture_device_of(tab.m_current_permission_prompt->request.name); device.has_value()) {
                    if (auto* authorizer = ApplicationCore::the_core().capture_authorizer())
                        authorizer->open_system_settings(*device);
                }
            }
            auto outcome = static_cast<Web::Permissions::PromptOutcome>(GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "outcome")));
            tab.finish_permission_prompt(outcome);
        }),
            this);
        gtk_box_append(GTK_BOX(buttons), button);
    };
    if (is_notice) {
        // The notice decides nothing for the site, so either button only closes it.
        add_button("_Open Settings", Web::Permissions::PromptOutcome::Dismissed, true);
        add_button("_Not Now", Web::Permissions::PromptOutcome::Dismissed);
    } else if (request.name == Web::Permissions::PermissionName::Notifications) {
        // A notification grant has no one-time form: one that lapsed with the site's tab would end right when a
        // notification is wanted.
        add_button("_Allow", Web::Permissions::PromptOutcome::AllowAlways);
        add_button("_Never Allow", Web::Permissions::PromptOutcome::Block);
    } else {
        add_button("_Allow While Visiting the Site", Web::Permissions::PromptOutcome::AllowAlways);
        add_button("Allow _This Time", Web::Permissions::PromptOutcome::AllowOnce);
        add_button("_Never Allow", Web::Permissions::PromptOutcome::Block);
    }
    gtk_box_append(GTK_BOX(content), buttons);

    m_permission_popover = gtk_popover_new();
    gtk_popover_set_child(GTK_POPOVER(m_permission_popover), content);
    gtk_widget_set_parent(m_permission_popover, m_view->widget());
    gtk_popover_set_position(GTK_POPOVER(m_permission_popover), GTK_POS_BOTTOM);
    GdkRectangle start { 24, 0, 1, 1 };
    gtk_popover_set_pointing_to(GTK_POPOVER(m_permission_popover), &start);

    // NB: Leaving the prompt any other way than by its buttons, as by Escape or a click outside it, dismisses it.
    g_signal_connect_swapped(m_permission_popover, "closed", G_CALLBACK(+[](Tab* self) {
        if (self->m_current_permission_prompt.has_value())
            self->finish_permission_prompt(Web::Permissions::PromptOutcome::Dismissed);
    }),
        this);

    gtk_popover_popup(GTK_POPOVER(m_permission_popover));
    m_view->did_show_permission_prompt(request);
}

void Tab::hide_permission_prompt()
{
    auto* popover = exchange(m_permission_popover, nullptr);
    m_permission_device_picker = nullptr;
    if (!popover)
        return;
    // NB: The prompt stays unanswered, and comes back when its tab does.
    g_signal_handlers_disconnect_by_data(popover, this);
    gtk_popover_popdown(GTK_POPOVER(popover));
    gtk_widget_unparent(popover);
}

void Tab::finish_permission_prompt(Web::Permissions::PromptOutcome outcome)
{
    if (!m_current_permission_prompt.has_value())
        return;
    auto prompt = m_current_permission_prompt.release_value();
    m_current_permission_prompt = {};

    auto allowed = outcome == Web::Permissions::PromptOutcome::AllowAlways || outcome == Web::Permissions::PromptOutcome::AllowOnce;
    if (allowed && m_permission_device_picker) {
        auto index = gtk_drop_down_get_selected(m_permission_device_picker);
        if (index < prompt.request.devices.size())
            m_view->did_choose_permission_prompt_device(prompt.request, prompt.request.devices[index].id);
    }

    // NB: The popover goes once GTK is done with the click that answered it.
    if (auto* popover = exchange(m_permission_popover, nullptr)) {
        g_signal_handlers_disconnect_by_data(popover, this);
        gtk_popover_popdown(GTK_POPOVER(popover));
        g_idle_add_once([](gpointer data) {
            auto* popover = GTK_WIDGET(data);
            if (gtk_widget_get_parent(popover))
                gtk_widget_unparent(popover);
            g_object_unref(popover);
        },
            g_object_ref(popover));
    }
    m_permission_device_picker = nullptr;

    prompt.on_outcome(outcome);
    show_next_permission_prompt();
}

// A page may read the clipboard only once the user says so, as by a Paste button that comes up where the user is.
void Tab::show_paste_confirmation(Function<void(bool)> on_answer)
{
    if (m_paste_popover)
        close_paste_confirmation(false);
    m_paste_answer = move(on_answer);

    auto* button = gtk_button_new();
    gtk_button_set_child(GTK_BUTTON(button), adw_button_content_new());
    adw_button_content_set_icon_name(ADW_BUTTON_CONTENT(gtk_button_get_child(GTK_BUTTON(button))), "edit-paste-symbolic");
    adw_button_content_set_label(ADW_BUTTON_CONTENT(gtk_button_get_child(GTK_BUTTON(button))), "_Paste");
    adw_button_content_set_use_underline(ADW_BUTTON_CONTENT(gtk_button_get_child(GTK_BUTTON(button))), TRUE);
    g_signal_connect_swapped(button, "clicked", G_CALLBACK(+[](Tab* self) {
        self->close_paste_confirmation(true);
    }),
        this);

    m_paste_popover = gtk_popover_new();
    gtk_popover_set_child(GTK_POPOVER(m_paste_popover), button);
    gtk_widget_set_parent(m_paste_popover, m_view->widget());
    gtk_popover_set_position(GTK_POPOVER(m_paste_popover), GTK_POS_BOTTOM);
    GdkRectangle top { gtk_widget_get_width(m_view->widget()) / 2, 0, 1, 1 };
    gtk_popover_set_pointing_to(GTK_POPOVER(m_paste_popover), &top);
    g_signal_connect_swapped(m_paste_popover, "closed", G_CALLBACK(+[](Tab* self) {
        self->close_paste_confirmation(false);
    }),
        this);
    gtk_popover_popup(GTK_POPOVER(m_paste_popover));
    gtk_widget_grab_focus(button);
}

void Tab::close_paste_confirmation(bool answer)
{
    if (auto* popover = exchange(m_paste_popover, nullptr)) {
        g_signal_handlers_disconnect_by_data(popover, this);
        gtk_popover_popdown(GTK_POPOVER(popover));
        g_idle_add_once([](gpointer data) {
            auto* popover = GTK_WIDGET(data);
            if (gtk_widget_get_parent(popover))
                gtk_widget_unparent(popover);
            g_object_unref(popover);
        },
            g_object_ref(popover));
    }
    if (auto on_answer = move(m_paste_answer))
        on_answer(answer);
}

// NB: The dialogs of the ceremony belong to the tab, as AdwDialogs of its view, so that they show with the tab only.
PasskeyPrompt& Tab::passkey_prompt()
{
    if (!m_passkey_prompt)
        m_passkey_prompt = make<PasskeyPrompt>(*m_view->widget());
    return *m_passkey_prompt;
}

// NB: WCAG puts the relative luminance where black and white contrast equally with a background at about 0.179, so a
//     darker page gets the indicator's colors turned over.
static constexpr double dark_page_luminance_threshold = 0.179;

void Tab::update_swipe_indicator_colors()
{
    auto dark_page = m_view && m_view->page_background_color().relative_luminance() < dark_page_luminance_threshold;
    for (auto* indicator : { m_swipe_back_indicator, m_swipe_forward_indicator }) {
        if (!indicator || dark_page == gtk_widget_has_css_class(indicator, "on-dark-page"))
            continue;
        if (dark_page)
            gtk_widget_add_css_class(indicator, "on-dark-page");
        else
            gtk_widget_remove_css_class(indicator, "on-dark-page");
    }
}

// As GNOME Web's, a crashed page gives way to a page that says so, and offers to load it again.
void Tab::update_swipe_indicator(double progress)
{
    update_swipe_indicator_colors();
    // NB: The arrow comes in from the side it goes to, and is whole once the fingers went far enough.
    static constexpr int margin = 12;
    static constexpr int travel = 48;
    auto update = [&](GtkWidget* indicator, double amount) {
        if (amount <= 0) {
            gtk_widget_set_visible(indicator, FALSE);
            return;
        }
        auto offset = max(margin - static_cast<int>((1 - amount) * travel), 0);
        gtk_widget_set_margin_start(indicator, offset);
        gtk_widget_set_margin_end(indicator, offset);
        gtk_widget_set_opacity(indicator, amount < 1 ? amount * 0.7 : 1);
        gtk_widget_set_visible(indicator, TRUE);
    };
    update(m_swipe_back_indicator, -progress);
    update(m_swipe_forward_indicator, progress);
}

void Tab::update_crash_overlay()
{
    if (!m_view || !m_view->crash_overlay_active()) {
        if (m_crash_overlay) {
            auto had_focus = gtk_widget_has_focus(GTK_WIDGET(m_crash_overlay)) || gtk_widget_get_focus_child(GTK_WIDGET(m_crash_overlay));
            gtk_widget_set_visible(GTK_WIDGET(m_crash_overlay), FALSE);
            if (had_focus)
                focus_view();
        }
        return;
    }

    if (!m_crash_overlay) {
        m_crash_overlay = ADW_STATUS_PAGE(adw_status_page_new());
        adw_status_page_set_icon_name(m_crash_overlay, "computer-fail-symbolic");
        // NB: The status page hides the page behind it, which the user cannot use while it shows.
        gtk_widget_add_css_class(GTK_WIDGET(m_crash_overlay), "background");

        auto* column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
        gtk_widget_set_halign(column, GTK_ALIGN_CENTER);

        m_crash_overlay_url = GTK_LABEL(gtk_label_new(nullptr));
        gtk_label_set_ellipsize(m_crash_overlay_url, PANGO_ELLIPSIZE_MIDDLE);
        gtk_label_set_max_width_chars(m_crash_overlay_url, 60);
        gtk_label_set_selectable(m_crash_overlay_url, TRUE);
        gtk_widget_add_css_class(GTK_WIDGET(m_crash_overlay_url), "dim-label");
        gtk_box_append(GTK_BOX(column), GTK_WIDGET(m_crash_overlay_url));

        auto* reload_button = gtk_button_new_with_mnemonic("_Reload");
        gtk_widget_set_halign(reload_button, GTK_ALIGN_CENTER);
        gtk_widget_add_css_class(reload_button, "pill");
        gtk_widget_add_css_class(reload_button, "suggested-action");
        g_signal_connect_swapped(reload_button, "clicked", G_CALLBACK(+[](Tab* self) {
            self->m_view->reload();
        }),
            this);
        gtk_box_append(GTK_BOX(column), reload_button);
        m_crash_overlay_reload_button = reload_button;

        // NB: The report of the crash waits in Crash Reports for the user to look at it and send it, as the Qt
        //     frontend's crash screen offers.
        m_crash_overlay_review_button = gtk_button_new_with_mnemonic("Review _Crash Report…");
        gtk_widget_set_halign(m_crash_overlay_review_button, GTK_ALIGN_CENTER);
        gtk_widget_add_css_class(m_crash_overlay_review_button, "pill");
        g_signal_connect_swapped(m_crash_overlay_review_button, "clicked", G_CALLBACK(+[](Tab* self) {
            self->m_window.open_internal_page("about:crashes"sv);
        }),
            this);
        gtk_box_append(GTK_BOX(column), m_crash_overlay_review_button);

        adw_status_page_set_child(m_crash_overlay, column);
        gtk_overlay_add_overlay(GTK_OVERLAY(m_overlay), GTK_WIDGET(m_crash_overlay));
    }

    if (m_view->crash_overlay_is_for_memory_limit()) {
        adw_status_page_set_title(m_crash_overlay, "This Tab Ran Out of Memory");
        adw_status_page_set_description(m_crash_overlay, "This page used too much memory, so it was stopped.");
    } else {
        adw_status_page_set_title(m_crash_overlay, "This Tab Crashed");
        adw_status_page_set_description(m_crash_overlay, "Something went wrong while showing this page. Your other tabs are fine.");
    }
    auto url = m_view->crash_overlay_failed_url().to_byte_string();
    gtk_label_set_text(m_crash_overlay_url, url.characters());
    gtk_widget_set_visible(GTK_WIDGET(m_crash_overlay_url), !url.is_empty());
    gtk_widget_set_visible(m_crash_overlay_review_button, m_view->crash_report_name().has_value());

    gtk_widget_set_visible(GTK_WIDGET(m_crash_overlay), TRUE);
    set_hovered_link({});
    // NB: Enter reloads the page, as the Reload button has the focus.
    if (m_is_current)
        gtk_widget_grab_focus(m_crash_overlay_reload_button);
}

}
