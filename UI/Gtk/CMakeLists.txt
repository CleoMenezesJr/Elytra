pkg_check_modules(GTK4 REQUIRED IMPORTED_TARGET gtk4>=4.14)
pkg_check_modules(LIBADWAITA REQUIRED IMPORTED_TARGET libadwaita-1>=1.6)
pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0 gio-unix-2.0)

# NB: The parts of the Qt frontend that speak to the Hub and keep the profile's stores have no Qt in them, so this
#     frontend builds them from where they are.
set(LADYBIRD_SHARED_UI_SOURCES
    ../Qt/ApplicationCore.cpp
    ../Qt/BookmarkStore.cpp
    ../Qt/DefaultBrowserLinux.cpp
    ../Qt/DownloadsPage.cpp
    ../Qt/ExternalURLActivationToken.cpp
    ../Qt/ExternalURLHandler.cpp
    ../Qt/HistoryPage.cpp
    ../Qt/HubConnection.cpp
    ../Qt/RemoteDownloads.cpp
    ../Qt/RemoteView.cpp
    ../Qt/RemoteViewHost.cpp
    ../Qt/SessionHistorySnapshotStorage.cpp
    ../Qt/SessionStore.cpp
    ../Qt/VersionPage.cpp
    ../Qt/WebUIPage.cpp
)

add_library(ladybird_impl STATIC
    ${LADYBIRD_SHARED_UI_SOURCES}
    Application.cpp
    Bookmarks.cpp
    BookmarksPage.cpp
    BrowserWindow.cpp
    ContextMenu.cpp
    EventLoopImplementationGtk.cpp
    Events.cpp
    LocationEntry.cpp
    MenuBuilder.cpp
    PasskeyPrompt.cpp
    SuggestionProvider.cpp
    Pickers.cpp
    Tab.cpp
    WebContentView.cpp
    Widgets/LadybirdWebView.cpp
)
target_link_libraries(ladybird_impl PUBLIC PkgConfig::GTK4 PkgConfig::LIBADWAITA)
target_link_libraries(ladybird_impl PRIVATE LibDatabase LibFileSystem LibUnicode PkgConfig::GIO)

# GTK cannot lock the pointer, which the page's Pointer Lock asks for, so the browser asks the Wayland compositor itself.
pkg_check_modules(GTK4_WAYLAND IMPORTED_TARGET gtk4-wayland)
pkg_check_modules(WAYLAND_CLIENT IMPORTED_TARGET wayland-client)
pkg_check_modules(WAYLAND_SCANNER wayland-scanner)
target_sources(ladybird_impl PRIVATE WaylandPointerLock.cpp)
if (GTK4_WAYLAND_FOUND AND WAYLAND_CLIENT_FOUND AND WAYLAND_SCANNER_FOUND)
    pkg_get_variable(WAYLAND_SCANNER_EXECUTABLE wayland-scanner wayland_scanner)
    # NB: The protocols are those that the Qt frontend locks the pointer with.
    foreach(protocol IN ITEMS pointer-constraints-unstable-v1 relative-pointer-unstable-v1)
        set(protocol_xml "${CMAKE_CURRENT_SOURCE_DIR}/../Qt/Protocols/${protocol}.xml")
        set(protocol_header "${CMAKE_CURRENT_BINARY_DIR}/${protocol}-client-protocol.h")
        set(protocol_code "${CMAKE_CURRENT_BINARY_DIR}/${protocol}-protocol.c")
        add_custom_command(
            OUTPUT "${protocol_header}"
            COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" client-header "${protocol_xml}" "${protocol_header}"
            DEPENDS "${protocol_xml}"
            VERBATIM
        )
        add_custom_command(
            OUTPUT "${protocol_code}"
            COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" private-code "${protocol_xml}" "${protocol_code}"
            DEPENDS "${protocol_xml}"
            VERBATIM
        )
        target_sources(ladybird_impl PRIVATE "${protocol_header}" "${protocol_code}")
    endforeach()
    target_include_directories(ladybird_impl PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(ladybird_impl PRIVATE PkgConfig::GTK4_WAYLAND PkgConfig::WAYLAND_CLIENT)
    target_compile_definitions(ladybird_impl PRIVATE LADYBIRD_HAS_WAYLAND_POINTER_LOCK)
endif()

add_executable(ladybird main.cpp)
target_link_libraries(ladybird PRIVATE ladybird_impl)
create_ladybird_bundle(ladybird)
