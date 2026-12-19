# The fork's own name and ID, Elytra, which the browser name of the build (LADYBIRD_BROWSER_NAME) goes with, so that it
# is not taken for Ladybird.
set(ELYTRA_APPLICATION_ID "io.github.cleomenezesjr.Elytra")

pkg_check_modules(GTK4 REQUIRED IMPORTED_TARGET gtk4>=4.14)
pkg_check_modules(LIBADWAITA REQUIRED IMPORTED_TARGET libadwaita-1>=1.6)
pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0 gio-unix-2.0)
find_program(GLIB_COMPILE_RESOURCES glib-compile-resources REQUIRED)

# NB: The parts of the Qt frontend that speak to the Hub and keep the profile's stores have no Qt in them, so this
#     frontend builds them from where they are.
set(LADYBIRD_SHARED_UI_SOURCES
    ../Qt/ApplicationCore.cpp
    ../Qt/BookmarkStore.cpp
    ../Qt/DefaultBrowserLinux.cpp
    ../Qt/DownloadPresentation.cpp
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

# NB: Elytra's own style rules, apart from the files from GNOME Web under Epiphany/.
set(ELYTRA_RESOURCES_C "${CMAKE_CURRENT_BINARY_DIR}/elytra-resources.c")
add_custom_command(
    OUTPUT "${ELYTRA_RESOURCES_C}"
    COMMAND "${GLIB_COMPILE_RESOURCES}" --generate-source --manual-register --c-name ladybird_elytra
        --sourcedir "${CMAKE_CURRENT_SOURCE_DIR}"
        --target "${ELYTRA_RESOURCES_C}" "${CMAKE_CURRENT_SOURCE_DIR}/elytra.gresource.xml"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/elytra.gresource.xml" "${CMAKE_CURRENT_SOURCE_DIR}/elytra.css"
    VERBATIM
)

add_library(ladybird_impl STATIC
    ${LADYBIRD_SHARED_UI_SOURCES}
    "${ELYTRA_RESOURCES_C}"
    Application.cpp
    MprisPlayer.cpp
    PictureInPictureWindow.cpp
    Bookmarks.cpp
    BookmarksBar.cpp
    BookmarksPage.cpp
    BrowserWindow.cpp
    ContextMenu.cpp
    DevToolsConnection.cpp
    EventLoopImplementationGtk.cpp
    DebugMenu.cpp
    DownloadsButton.cpp
    Extensions.cpp
    Events.cpp
    HistoryMenu.cpp
    LocationEntry.cpp
    MenuBuilder.cpp
    PasskeyPrompt.cpp
    SuggestionProvider.cpp
    Pickers.cpp
    Inspector.cpp
    Screenshot.cpp
    Shortcuts.cpp
    SiteSecurityDialog.cpp
    WebCompatReportDialog.cpp
    BackgroundTabLoader.cpp
    Tab.cpp
    WebContentView.cpp
    Widgets/LadybirdWebView.cpp
)

# NB: GNOME Web's own widgets, under its license: see Epiphany/README.md.
set(EPIPHANY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/Epiphany")
set(EPIPHANY_RESOURCES_C "${CMAKE_CURRENT_BINARY_DIR}/epiphany-resources.c")
add_custom_command(
    OUTPUT "${EPIPHANY_RESOURCES_C}"
    COMMAND "${GLIB_COMPILE_RESOURCES}" --generate-source --manual-register --c-name ladybird_epiphany --sourcedir "${EPIPHANY_DIR}"
        --target "${EPIPHANY_RESOURCES_C}" "${EPIPHANY_DIR}/epiphany.gresource.xml"
    DEPENDS "${EPIPHANY_DIR}/epiphany.gresource.xml" "${EPIPHANY_DIR}/tab-sidebar.css" "${EPIPHANY_DIR}/screenshot.css" "${EPIPHANY_DIR}/incognito.css"
        "${EPIPHANY_DIR}/ephy-site-menu-button-symbolic.gpa" "${EPIPHANY_DIR}/ephy-shield-safe-symbolic.svg"
        "${EPIPHANY_DIR}/ephy-permission-generic-symbolic.svg" "${EPIPHANY_DIR}/channel-insecure-symbolic.svg"
        "${EPIPHANY_DIR}/ephy-sidebar-hide-symbolic.svg" "${EPIPHANY_DIR}/ephy-sidebar-hide-symbolic-rtl.svg"
        "${EPIPHANY_DIR}/ephy-download-symbolic.svg" "${EPIPHANY_DIR}/ephy-download-done-symbolic.svg"
    VERBATIM
)
add_library(ladybird_epiphany STATIC Epiphany/ephy-tab-sidebar.c Epiphany/ephy-downloads-paintable.c "${EPIPHANY_RESOURCES_C}")
target_include_directories(ladybird_epiphany PUBLIC "${EPIPHANY_DIR}")
target_link_libraries(ladybird_epiphany PUBLIC PkgConfig::GTK4 PkgConfig::LIBADWAITA)
# NB: The files stay as GNOME Web has them, so they are built with the warnings that GNOME Web builds them with.
target_compile_options(ladybird_epiphany PRIVATE -w)
target_link_libraries(ladybird_impl PUBLIC PkgConfig::GTK4 PkgConfig::LIBADWAITA ladybird_epiphany)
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

target_compile_definitions(ladybird_impl PRIVATE ELYTRA_APPLICATION_ID="${ELYTRA_APPLICATION_ID}")

add_executable(ladybird main.cpp)
target_link_libraries(ladybird PRIVATE ladybird_impl)
create_ladybird_bundle(ladybird)

# The flatpak points FONTCONFIG_FILE here, so that pages get the fonts of GNOME for the generic families.
install(FILES fonts.conf DESTINATION "${CMAKE_INSTALL_DATADIR}/ladybird" COMPONENT ladybird_Runtime)

# Elytra's desktop integration, in the place of Ladybird's, which the build of the flatpak leaves out with
# ENABLE_INSTALL_FREEDESKTOP_FILES=OFF.
set(ELYTRA_FREEDESKTOP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/freedesktop")
execute_process(
    COMMAND git rev-parse --short=10 HEAD
    WORKING_DIRECTORY "${LADYBIRD_SOURCE_DIR}"
    OUTPUT_VARIABLE ELYTRA_GIT_HASH
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)
set(ELYTRA_RELEASE_VERSION "${CMAKE_PROJECT_VERSION}-snapshot-${ELYTRA_GIT_HASH}")
string(TIMESTAMP ELYTRA_RELEASE_DATE "%Y-%m-%d" UTC)
configure_file("${ELYTRA_FREEDESKTOP_DIR}/${ELYTRA_APPLICATION_ID}.metainfo.xml.in" "${CMAKE_CURRENT_BINARY_DIR}/${ELYTRA_APPLICATION_ID}.metainfo.xml" @ONLY)
install(FILES "${ELYTRA_FREEDESKTOP_DIR}/${ELYTRA_APPLICATION_ID}.svg" DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps" COMPONENT ladybird_Runtime)
install(FILES "${ELYTRA_FREEDESKTOP_DIR}/${ELYTRA_APPLICATION_ID}.desktop" DESTINATION "${CMAKE_INSTALL_DATADIR}/applications" COMPONENT ladybird_Runtime)
install(FILES "${ELYTRA_FREEDESKTOP_DIR}/${ELYTRA_APPLICATION_ID}.service" DESTINATION "${CMAKE_INSTALL_DATADIR}/dbus-1/services" COMPONENT ladybird_Runtime)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/${ELYTRA_APPLICATION_ID}.metainfo.xml" DESTINATION "${CMAKE_INSTALL_DATADIR}/metainfo" COMPONENT ladybird_Runtime)
