cmake_minimum_required(VERSION 3.25)
project(midnight-wm VERSION 0.1.9 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(BUILD_CHAT_ONLY "Build only midnightbsd-chat and its tests" OFF)

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
include(GNUInstallDirs)
pkg_check_modules(GTK3 REQUIRED IMPORTED_TARGET gtk+-3.0)
pkg_check_modules(CHAT REQUIRED IMPORTED_TARGET libsoup-3.0 json-glib-1.0 sqlite3)

add_library(midnight_chat src/chat_core.cpp src/chat_tools.cpp src/private_state.cpp)
target_include_directories(midnight_chat PUBLIC src)
target_link_libraries(midnight_chat PUBLIC PkgConfig::CHAT Threads::Threads)
target_compile_options(midnight_chat PRIVATE -Wall -Wextra -Wpedantic)
add_executable(midnightbsd-chat src/chat.cpp)
target_link_libraries(midnightbsd-chat PRIVATE midnight_chat PkgConfig::GTK3)
target_compile_options(midnightbsd-chat PRIVATE -Wall -Wextra -Wpedantic)

if(NOT BUILD_CHAT_ONLY)
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET
  xcb xcb-icccm xcb-keysyms xcb-xfixes xcb-randr xcb-xinerama xcb-sync xcb-screensaver cairo-xcb pangocairo
  gio-2.0 gio-unix-2.0 gdk-pixbuf-2.0 garcon-1 sqlite3)

add_library(midnight_core src/folder_view.cpp src/content_size.cpp src/store.cpp src/model.cpp src/config.cpp src/shortcuts.cpp src/session.cpp src/private_state.cpp src/session_bus.cpp src/application_session.cpp src/application_checkpoint.cpp src/session_windows.cpp src/application_restore.cpp src/audio.cpp src/audio_mixer.cpp src/backlight.cpp src/battery.cpp src/application_defaults.cpp src/startup_applications.cpp src/network.cpp src/network_config.cpp src/bluetooth.cpp src/bluetooth_config.cpp src/display_config.cpp src/wallpaper.cpp
  src/screen_share.cpp
  src/session_reaper.cpp
  src/desktop_launcher.cpp src/thumbnail.cpp src/recent_files.cpp
  src/startup_notification.cpp src/browser_launcher.cpp src/terminal_launcher.cpp src/task_icon.cpp)
target_include_directories(midnight_core PUBLIC src)
target_link_libraries(midnight_core PUBLIC PkgConfig::DEPS)
if(CMAKE_SYSTEM_NAME MATCHES "^(MidnightBSD|FreeBSD)$")
  target_link_libraries(midnight_core PUBLIC util)
endif()
target_compile_options(midnight_core PRIVATE -Wall -Wextra -Wpedantic)

pkg_check_modules(XSMP REQUIRED IMPORTED_TARGET sm ice)
add_library(midnight_xsmp STATIC src/xsmp_properties.cpp)
target_link_libraries(midnight_xsmp PUBLIC midnight_core PkgConfig::XSMP)
target_compile_options(midnight_xsmp PRIVATE -Wall -Wextra -Wpedantic)

pkg_check_modules(PIPEWIRE IMPORTED_TARGET libpipewire-0.3)
pkg_check_modules(XTEST IMPORTED_TARGET xcb-xtest)
if(PIPEWIRE_FOUND AND XTEST_FOUND)
  add_executable(midnightbsd-portal-consent src/portal_consent.cpp)
  target_include_directories(midnightbsd-portal-consent PRIVATE src)
  target_link_libraries(midnightbsd-portal-consent PRIVATE PkgConfig::GTK3)
  target_compile_options(midnightbsd-portal-consent PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(midnight-wm src/main.cpp src/x11.cpp src/shell.cpp src/clipboard.cpp src/dnd.cpp
  src/tray.cpp src/status_notifier.cpp src/status_panel.cpp src/dbus_menu.cpp
  src/dbus_menu_popup.cpp src/autostart.cpp src/notifications.cpp src/xsettings.cpp
  src/file_manager1.cpp src/keyring_session.cpp src/media_player.cpp src/desktop_services.cpp
  $<$<BOOL:${PIPEWIRE_FOUND}>:$<$<BOOL:${XTEST_FOUND}>:src/portal_screencast.cpp>>
  $<$<BOOL:${PIPEWIRE_FOUND}>:$<$<BOOL:${XTEST_FOUND}>:src/portal_capture.cpp>>
  src/compositor.cpp)
target_link_libraries(midnight-wm PRIVATE midnight_core)
if(PIPEWIRE_FOUND AND XTEST_FOUND)
  target_link_libraries(midnight-wm PRIVATE PkgConfig::PIPEWIRE PkgConfig::XTEST)
  target_compile_definitions(midnight-wm PRIVATE
    MIDNIGHT_HAVE_PORTAL_MEDIA=1
    MIDNIGHT_WM_PORTAL_CONSENT_PROGRAM="${CMAKE_INSTALL_FULL_LIBEXECDIR}/midnightbsd-portal-consent")
endif()
if(CMAKE_SYSTEM_NAME MATCHES "^(MidnightBSD|FreeBSD)$")
  target_link_libraries(midnight-wm PRIVATE util)
endif()
target_compile_options(midnight-wm PRIVATE -Wall -Wextra -Wpedantic)

pkg_check_modules(GTK3 REQUIRED IMPORTED_TARGET gtk+-3.0)
add_executable(midnightbsd-settings src/settings.cpp)
target_link_libraries(midnightbsd-settings PRIVATE midnight_core PkgConfig::GTK3)
target_compile_options(midnightbsd-settings PRIVATE -Wall -Wextra -Wpedantic)
target_compile_definitions(midnightbsd-settings PRIVATE
  MIDNIGHT_WM_VERSION="${PROJECT_VERSION}"
  MIDNIGHT_WM_BACKGROUND_DIR="${CMAKE_INSTALL_FULL_DATADIR}/backgrounds/midnightbsd"
  MIDNIGHT_WM_NET_HELPER="${CMAKE_INSTALL_FULL_LIBEXECDIR}/midnightbsd-net-helper"
  MIDNIGHT_WM_DEVICE_HELPER="${CMAKE_INSTALL_FULL_LIBEXECDIR}/midnightbsd-device-helper")

add_executable(midnightbsd-net-helper src/net_helper.cpp src/network_config.cpp)
target_include_directories(midnightbsd-net-helper PRIVATE src)
target_compile_options(midnightbsd-net-helper PRIVATE -Wall -Wextra -Wpedantic)

pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)
add_executable(midnightbsd-device-helper src/device_helper.cpp src/bluetooth_config.cpp src/network_config.cpp)
target_include_directories(midnightbsd-device-helper PRIVATE src)
target_link_libraries(midnightbsd-device-helper PRIVATE PkgConfig::GIO)
target_compile_options(midnightbsd-device-helper PRIVATE -Wall -Wextra -Wpedantic)
target_compile_definitions(midnight_core PRIVATE
  MIDNIGHT_WM_BACKGROUND_DIR="${CMAKE_INSTALL_FULL_DATADIR}/backgrounds/midnightbsd")
target_compile_definitions(midnight-wm PRIVATE
  MIDNIGHT_WM_SEARCH_PROGRAM="${CMAKE_INSTALL_FULL_BINDIR}/midnightbsd-search"
  MIDNIGHT_WM_SETTINGS_PROGRAM="${CMAKE_INSTALL_FULL_BINDIR}/midnightbsd-settings"
  MIDNIGHT_WM_DATA_DIR="${CMAKE_INSTALL_FULL_DATADIR}/midnight-wm"
  MIDNIGHT_WM_VERSION="${PROJECT_VERSION}")

add_executable(midnightbsd-search src/search.cpp)
target_link_libraries(midnightbsd-search PRIVATE PkgConfig::GTK3)
target_compile_options(midnightbsd-search PRIVATE -Wall -Wextra -Wpedantic)

add_library(midnight_calc STATIC src/calc_core.cpp)
target_include_directories(midnight_calc PUBLIC src)
target_compile_options(midnight_calc PRIVATE -Wall -Wextra -Wpedantic)

add_executable(midnightbsd-calculator src/calculator.cpp)
target_link_libraries(midnightbsd-calculator PRIVATE midnight_calc PkgConfig::GTK3)
target_compile_options(midnightbsd-calculator PRIVATE -Wall -Wextra -Wpedantic)
target_compile_definitions(midnightbsd-calculator PRIVATE
  MIDNIGHT_WM_VERSION="${PROJECT_VERSION}")

pkg_check_modules(LIBICAL REQUIRED IMPORTED_TARGET libical>=3.0)
add_library(midnight_calendar STATIC src/calendar_core.cpp src/icalendar.cpp)
target_link_libraries(midnight_calendar PRIVATE PkgConfig::LIBICAL)
target_include_directories(midnight_calendar PUBLIC src)
target_compile_options(midnight_calendar PRIVATE -Wall -Wextra -Wpedantic)

add_executable(midnightbsd-calendar src/calendar.cpp)
target_link_libraries(midnightbsd-calendar PRIVATE midnight_calendar PkgConfig::GTK3)
target_compile_options(midnightbsd-calendar PRIVATE -Wall -Wextra -Wpedantic)
target_compile_definitions(midnightbsd-calendar PRIVATE
  MIDNIGHT_WM_VERSION="${PROJECT_VERSION}")

pkg_check_modules(POPPLER IMPORTED_TARGET poppler-glib)
if(POPPLER_FOUND)
  add_library(midnight_preview STATIC src/preview_core.cpp)
  target_include_directories(midnight_preview PUBLIC src)
  target_link_libraries(midnight_preview PUBLIC PkgConfig::DEPS)
  target_compile_options(midnight_preview PRIVATE -Wall -Wextra -Wpedantic)

  add_executable(midnightbsd-preview src/preview.cpp)
  target_link_libraries(midnightbsd-preview PRIVATE midnight_preview PkgConfig::GTK3 PkgConfig::POPPLER)
  target_compile_options(midnightbsd-preview PRIVATE -Wall -Wextra -Wpedantic)
  target_compile_definitions(midnightbsd-preview PRIVATE
    MIDNIGHT_WM_VERSION="${PROJECT_VERSION}")
  install(TARGETS midnightbsd-preview RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  install(FILES data/midnightbsd-preview.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
  install(FILES man/man1/midnightbsd-preview.1 DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)
endif()

pkg_check_modules(GSTREAMER IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0)
if(GSTREAMER_FOUND)
  pkg_check_modules(GLIB REQUIRED IMPORTED_TARGET glib-2.0)
  add_library(midnight_player STATIC src/player_core.cpp)
  target_link_libraries(midnight_player PRIVATE PkgConfig::GLIB)
  target_include_directories(midnight_player PUBLIC src)
  target_compile_options(midnight_player PRIVATE -Wall -Wextra -Wpedantic)

  add_executable(midnightbsd-player src/player.cpp)
  target_link_libraries(midnightbsd-player PRIVATE midnight_player PkgConfig::GTK3 PkgConfig::GSTREAMER)
  target_compile_options(midnightbsd-player PRIVATE -Wall -Wextra -Wpedantic)
  target_compile_definitions(midnightbsd-player PRIVATE
    MIDNIGHT_WM_VERSION="${PROJECT_VERSION}")
  install(TARGETS midnightbsd-player RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  install(FILES data/midnightbsd-player.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
  install(FILES man/man1/midnightbsd-player.1 DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)
endif()

add_executable(midnightbsd-system-monitor src/system_monitor.cpp src/battery.cpp)
target_link_libraries(midnightbsd-system-monitor PRIVATE PkgConfig::GTK3)
if(CMAKE_SYSTEM_NAME MATCHES "^(MidnightBSD|FreeBSD)$")
  target_link_libraries(midnightbsd-system-monitor PRIVATE util geom)
endif()
target_compile_options(midnightbsd-system-monitor PRIVATE -Wall -Wextra -Wpedantic)

pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)
add_executable(midnightbsd-open-folder src/open_folder.cpp)
target_include_directories(midnightbsd-open-folder PRIVATE src)
target_link_libraries(midnightbsd-open-folder PRIVATE PkgConfig::GIO)
target_compile_options(midnightbsd-open-folder PRIVATE -Wall -Wextra -Wpedantic)

add_executable(midnightbsd-session src/session_main.cpp src/session_manager.cpp)
target_link_libraries(midnightbsd-session PRIVATE midnight_xsmp Threads::Threads)
target_compile_options(midnightbsd-session PRIVATE -Wall -Wextra -Wpedantic)
target_compile_definitions(midnightbsd-session PRIVATE
  MIDNIGHT_WM_VERSION="${PROJECT_VERSION}"
  MIDNIGHT_WM_PROGRAM="${CMAKE_INSTALL_FULL_BINDIR}/midnight-wm")
install(TARGETS midnight-wm midnightbsd-search midnightbsd-calculator midnightbsd-calendar midnightbsd-system-monitor midnightbsd-settings midnightbsd-session midnightbsd-open-folder RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
if(PIPEWIRE_FOUND AND XTEST_FOUND)
  install(TARGETS midnightbsd-portal-consent RUNTIME DESTINATION ${CMAKE_INSTALL_LIBEXECDIR})
endif()
install(TARGETS midnightbsd-net-helper midnightbsd-device-helper RUNTIME DESTINATION ${CMAKE_INSTALL_LIBEXECDIR})
install(FILES data/org.midnightbsd.workspace.network.policy data/org.midnightbsd.workspace.devices.policy DESTINATION ${CMAKE_INSTALL_DATADIR}/polkit-1/actions)
install(FILES data/midnightbsd-settings.desktop data/midnightbsd-calculator.desktop data/midnightbsd-calendar.desktop data/midnightbsd-system-monitor.desktop data/org.midnightbsd.Workspace.Files.desktop data/midnightworkspace-mimeapps.list DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES data/midnight-wm.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/xsessions)
install(FILES data/config.ini data/MidnightBSDLogo.svg data/MidnightBSDLogo22x22.png
        DESTINATION ${CMAKE_INSTALL_DATADIR}/midnight-wm)
if(PIPEWIRE_FOUND AND XTEST_FOUND)
  file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/midnight.portal
    "[portal]\nDBusName=org.freedesktop.impl.portal.desktop.midnight\nInterfaces=org.freedesktop.impl.portal.Settings;org.freedesktop.impl.portal.ScreenCast;org.freedesktop.impl.portal.RemoteDesktop;\nUseIn=MidnightWorkspace;\n")
  file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/midnightworkspace-portals.conf
    "[preferred]\ndefault=gtk;\norg.freedesktop.impl.portal.Settings=midnight;\norg.freedesktop.impl.portal.ScreenCast=midnight;\norg.freedesktop.impl.portal.RemoteDesktop=midnight;\norg.freedesktop.impl.portal.FileChooser=gtk;\norg.freedesktop.impl.portal.AppChooser=gtk;\n# OpenURI is implemented by the portal frontend using AppChooser.\n")
  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/midnight.portal DESTINATION ${CMAKE_INSTALL_DATADIR}/xdg-desktop-portal/portals)
  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/midnightworkspace-portals.conf DESTINATION ${CMAKE_INSTALL_DATADIR}/xdg-desktop-portal)
else()
  install(FILES data/midnight.portal DESTINATION ${CMAKE_INSTALL_DATADIR}/xdg-desktop-portal/portals)
  install(FILES data/midnightworkspace-portals.conf DESTINATION ${CMAKE_INSTALL_DATADIR}/xdg-desktop-portal)
endif()
install(FILES README.md LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/midnight-wm)
install(FILES man/man1/midnight-wm.1 man/man1/midnightbsd-settings.1 man/man1/midnightbsd-search.1 man/man1/midnightbsd-calculator.1 man/man1/midnightbsd-calendar.1 man/man1/midnightbsd-system-monitor.1
              man/man1/midnightbsd-open-folder.1
        DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)
if(POPPLER_FOUND)
  install(TARGETS midnightbsd-preview RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  install(FILES data/midnightbsd-preview.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
  install(FILES man/man1/midnightbsd-preview.1 DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)
endif()
if(GSTREAMER_FOUND)
  install(TARGETS midnightbsd-player RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  install(FILES data/midnightbsd-player.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
  install(FILES man/man1/midnightbsd-player.1 DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)
endif()

enable_testing()
add_executable(folder_view_test tests/folder_view_test.cpp)
target_link_libraries(folder_view_test PRIVATE midnight_core)
add_test(NAME folder_view_test COMMAND folder_view_test)
add_executable(content_size_test tests/content_size_test.cpp)
target_link_libraries(content_size_test PRIVATE midnight_core)
add_test(NAME content_size_test COMMAND content_size_test)
add_executable(x11_timestamp_test tests/x11_timestamp_test.cpp)
target_include_directories(x11_timestamp_test PRIVATE src)
add_test(NAME x11_timestamp_test COMMAND x11_timestamp_test)
add_executable(display_text_test tests/display_text_test.cpp)
target_include_directories(display_text_test PRIVATE src)
add_test(NAME display_text_test COMMAND display_text_test)
add_executable(screen_share_test tests/screen_share_test.cpp)
target_link_libraries(screen_share_test PRIVATE midnight_core)
add_test(NAME screen_share_test COMMAND screen_share_test)
add_executable(calc_test tests/calc_test.cpp)
target_link_libraries(calc_test PRIVATE midnight_calc)
add_test(NAME calc_test COMMAND calc_test)
add_executable(calendar_test tests/calendar_test.cpp)
target_link_libraries(calendar_test PRIVATE midnight_calendar)
add_test(NAME calendar_test COMMAND calendar_test)
if(POPPLER_FOUND)
  add_executable(preview_test tests/preview_test.cpp)
  target_link_libraries(preview_test PRIVATE midnight_preview)
  add_test(NAME preview_test COMMAND preview_test)
endif()
if(GSTREAMER_FOUND)
  add_executable(player_test tests/player_test.cpp)
  target_link_libraries(player_test PRIVATE midnight_player)
  add_test(NAME player_test COMMAND player_test)
endif()
if(CMAKE_SYSTEM_NAME MATCHES "^(MidnightBSD|FreeBSD)$")
  add_library(battery_sysctl_fixture SHARED tests/battery_sysctl_fixture.cpp)
  target_link_libraries(battery_sysctl_fixture PRIVATE ${CMAKE_DL_LIBS})
endif()
add_executable(battery_test tests/battery_test.cpp)
target_link_libraries(battery_test PRIVATE midnight_core)
add_test(NAME battery_test COMMAND battery_test)
find_program(XVFB Xvfb)
find_package(Python3 COMPONENTS Interpreter)
if(PIPEWIRE_FOUND AND XTEST_FOUND AND XVFB AND Python3_Interpreter_FOUND)
  add_executable(portal_media_test tests/portal_media_test.cpp src/portal_screencast.cpp src/portal_capture.cpp)
  target_include_directories(portal_media_test PRIVATE src)
  target_link_libraries(portal_media_test PRIVATE midnight_core PkgConfig::PIPEWIRE PkgConfig::XTEST)
  target_compile_options(portal_media_test PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME portal_media_test COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/portal_media_test.py $<TARGET_FILE:portal_media_test>)
  set_tests_properties(portal_media_test PROPERTIES TIMEOUT 30)
endif()
if(XVFB AND Python3_Interpreter_FOUND)
  add_executable(compositor_test tests/compositor_test.cpp src/compositor.cpp)
  target_link_libraries(compositor_test PRIVATE midnight_core)
  add_test(NAME compositor_test COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/security_x11_test.py $<TARGET_FILE:compositor_test>)
  set_tests_properties(compositor_test PROPERTIES TIMEOUT 25)
  add_executable(security_x11_test tests/security_x11_test.cpp src/clipboard.cpp src/dnd.cpp)
  target_link_libraries(security_x11_test PRIVATE midnight_core)
  add_test(NAME security_x11_test COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/security_x11_test.py $<TARGET_FILE:security_x11_test>)
  set_tests_properties(security_x11_test PROPERTIES TIMEOUT 25)
  add_test(NAME ewmh_hints_test COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/ewmh_hints_test.py $<TARGET_FILE:midnight-wm>)
  set_tests_properties(ewmh_hints_test PROPERTIES TIMEOUT 25)
endif()

add_executable(wallpaper_test tests/wallpaper_test.cpp)
target_link_libraries(wallpaper_test PRIVATE midnight_core)
add_test(NAME wallpaper_test COMMAND wallpaper_test)
add_executable(task_icon_test tests/task_icon_test.cpp)
target_link_libraries(task_icon_test PRIVATE midnight_core)
add_test(NAME task_icon_test COMMAND task_icon_test)
add_executable(config_test tests/config_test.cpp)
target_link_libraries(config_test PRIVATE midnight_core)
add_test(NAME config_test COMMAND config_test)
add_executable(shortcuts_test tests/shortcuts_test.cpp)
target_link_libraries(shortcuts_test PRIVATE midnight_core)
add_test(NAME shortcuts_test COMMAND shortcuts_test)
add_executable(screen_resize_event tests/screen_resize_event.cpp)
target_link_libraries(screen_resize_event PRIVATE PkgConfig::DEPS)
add_executable(display_scale_test tests/display_scale_test.cpp)
target_include_directories(display_scale_test PRIVATE src)
add_test(NAME display_scale_test COMMAND display_scale_test)
add_executable(x_resources_test tests/x_resources_test.cpp)
target_include_directories(x_resources_test PRIVATE src)
add_test(NAME x_resources_test COMMAND x_resources_test)
add_executable(backlight_test tests/backlight_test.cpp)
target_link_libraries(backlight_test PRIVATE midnight_core)
add_test(NAME backlight_test COMMAND backlight_test)
add_executable(display_monitors_test tests/display_monitors_test.cpp)
target_include_directories(display_monitors_test PRIVATE src)
target_link_libraries(display_monitors_test PRIVATE PkgConfig::DEPS)
add_test(NAME display_monitors_test COMMAND display_monitors_test)
add_executable(store_test tests/store_test.cpp)
target_link_libraries(store_test PRIVATE midnight_core)
add_test(NAME store_test COMMAND store_test)
add_executable(application_defaults_test tests/application_defaults_test.cpp)
target_link_libraries(application_defaults_test PRIVATE midnight_core)
add_test(NAME application_defaults_test COMMAND application_defaults_test)
add_executable(network_test tests/network_test.cpp)
target_link_libraries(network_test PRIVATE midnight_core)
add_test(NAME network_test COMMAND network_test)
add_executable(network_config_test tests/network_config_test.cpp src/network_config.cpp)
target_include_directories(network_config_test PRIVATE src)
add_test(NAME network_config_test COMMAND network_config_test)
add_executable(sound_bluetooth_test tests/sound_bluetooth_test.cpp)
target_link_libraries(sound_bluetooth_test PRIVATE midnight_core)
add_test(NAME sound_bluetooth_test COMMAND sound_bluetooth_test)
add_executable(display_config_test tests/display_config_test.cpp)
target_link_libraries(display_config_test PRIVATE midnight_core)
add_test(NAME display_config_test COMMAND display_config_test)
add_executable(session_test tests/session_test.cpp)
target_link_libraries(session_test PRIVATE midnight_core)
add_test(NAME session_test COMMAND session_test)

add_executable(session_windows_test tests/session_windows_test.cpp)
target_link_libraries(session_windows_test PRIVATE midnight_core Threads::Threads)
add_test(NAME session_windows_test COMMAND session_windows_test)
add_executable(session_reaper_test tests/session_reaper_test.cpp)
target_link_libraries(session_reaper_test PRIVATE midnight_core)
add_test(NAME session_reaper_test COMMAND session_reaper_test)

add_executable(application_restore_test tests/application_restore_test.cpp)
target_link_libraries(application_restore_test PRIVATE midnight_core)
add_test(NAME application_restore_test COMMAND application_restore_test)

add_executable(application_checkpoint_test tests/application_checkpoint_test.cpp)
target_link_libraries(application_checkpoint_test PRIVATE midnight_core)
add_test(NAME application_checkpoint_test COMMAND application_checkpoint_test)

add_executable(xsmp_properties_test tests/xsmp_properties_test.cpp)
target_link_libraries(xsmp_properties_test PRIVATE midnight_xsmp)
add_test(NAME xsmp_properties_test COMMAND xsmp_properties_test)
add_executable(xsmp_restore_fixture tests/xsmp_restore_fixture.cpp)
target_link_libraries(xsmp_restore_fixture PRIVATE PkgConfig::XSMP PkgConfig::DEPS)
add_executable(desktop_relaunch_fixture tests/desktop_relaunch_fixture.cpp)
target_link_libraries(desktop_relaunch_fixture PRIVATE PkgConfig::DEPS)

add_executable(xsmp_logout_fixture tests/xsmp_logout_fixture.cpp)
target_link_libraries(xsmp_logout_fixture PRIVATE PkgConfig::XSMP)

add_executable(xsmp_client_fixture tests/xsmp_client.cpp)
target_link_libraries(xsmp_client_fixture PRIVATE PkgConfig::XSMP)

add_executable(model_test tests/model_test.cpp)
target_link_libraries(model_test PRIVATE midnight_core)
add_test(NAME model_test COMMAND model_test)
add_executable(autostart_test tests/autostart_test.cpp src/autostart.cpp)
target_link_libraries(autostart_test PRIVATE midnight_core)
add_test(NAME autostart_test COMMAND autostart_test)
add_executable(startup_applications_test tests/startup_applications_test.cpp src/autostart.cpp)
target_link_libraries(startup_applications_test PRIVATE midnight_core)
add_test(NAME startup_applications_test COMMAND startup_applications_test)
add_executable(keyring_session_test tests/keyring_session_test.cpp src/keyring_session.cpp)
target_link_libraries(keyring_session_test PRIVATE midnight_core)
add_test(NAME keyring_inherited_test COMMAND keyring_session_test inherited)
add_test(NAME keyring_fallback_test COMMAND keyring_session_test fallback)
set_tests_properties(keyring_fallback_test PROPERTIES SKIP_RETURN_CODE 77)
add_executable(desktop_launcher_test tests/desktop_launcher_test.cpp)
target_link_libraries(desktop_launcher_test PRIVATE midnight_core)
add_test(NAME desktop_launcher_test COMMAND desktop_launcher_test)
add_executable(desktop_layout_test tests/desktop_layout_test.cpp)
target_include_directories(desktop_layout_test PRIVATE src)
add_test(NAME desktop_layout_test COMMAND desktop_layout_test)
add_executable(browser_launcher_test tests/browser_launcher_test.cpp)
target_link_libraries(browser_launcher_test PRIVATE midnight_core)
add_test(NAME browser_fallback_test COMMAND browser_launcher_test fallback)
add_test(NAME browser_default_test COMMAND browser_launcher_test default)
add_executable(terminal_launcher_test tests/terminal_launcher_test.cpp)
target_link_libraries(terminal_launcher_test PRIVATE midnight_core)
add_test(NAME terminal_fallback_test COMMAND terminal_launcher_test fallback)
add_test(NAME terminal_mterm_test COMMAND terminal_launcher_test mterm)
add_test(NAME terminal_default_test COMMAND terminal_launcher_test default)
add_test(NAME terminal_env_test COMMAND terminal_launcher_test env)
add_executable(thumbnail_test tests/thumbnail_test.cpp)
target_link_libraries(thumbnail_test PRIVATE midnight_core)
add_test(NAME thumbnail_test COMMAND thumbnail_test)
add_executable(recent_files_test tests/recent_files_test.cpp)
target_link_libraries(recent_files_test PRIVATE midnight_core)
add_test(NAME recent_files_test COMMAND recent_files_test)
set(MIDNIGHT_WM_RANDR_MODULE_PATH "" CACHE PATH "Private Xorg dummy 0.4.x module root for optional RandR smoke checks")
find_program(DBUS_RUN_SESSION dbus-run-session)
if(DBUS_RUN_SESSION)
  if(Python3_Interpreter_FOUND)
    add_test(NAME xsmp_transport_test COMMAND ${Python3_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/xsmp_smoke.py
      --binary $<TARGET_FILE:midnightbsd-session>
      --fixture $<TARGET_FILE:xsmp_client_fixture>
      --output ${CMAKE_CURRENT_BINARY_DIR}/xsmp-test-results)
    set_tests_properties(xsmp_transport_test PROPERTIES TIMEOUT 140)
    if(MIDNIGHT_WM_RANDR_MODULE_PATH)
      find_program(XORG_SERVER Xorg REQUIRED)
      find_program(XRANDR xrandr REQUIRED)
      find_program(XAUTH xauth REQUIRED)
      if(NOT EXISTS "${MIDNIGHT_WM_RANDR_MODULE_PATH}/drivers/dummy_drv.so")
        message(FATAL_ERROR "RandR smoke checks require a dummy 0.4.x module in drivers/dummy_drv.so")
      endif()
      add_test(NAME session_randr_smoke COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/session_randr_smoke.py
        --module-path ${MIDNIGHT_WM_RANDR_MODULE_PATH}
        --binary $<TARGET_FILE:midnightbsd-session> --fixture $<TARGET_FILE:xsmp_restore_fixture>)
      set_tests_properties(session_randr_smoke PROPERTIES TIMEOUT 130 SKIP_RETURN_CODE 77)
    endif()
    if(XVFB)
      add_test(NAME application_restore_smoke COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/application_restore_smoke.py
        --binary $<TARGET_FILE:midnightbsd-session> --fixture $<TARGET_FILE:xsmp_restore_fixture>
        --output ${CMAKE_CURRENT_BINARY_DIR}/application-restore-results)
      set_tests_properties(application_restore_smoke PROPERTIES TIMEOUT 100)
      find_program(WMCTRL wmctrl)
      find_program(XDOTOOL xdotool)
      find_program(XPROP xprop)
      find_program(XWININFO xwininfo)
      if(WMCTRL AND XDOTOOL AND XPROP AND XWININFO)
        add_test(NAME desktop_relaunch_smoke COMMAND ${Python3_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/desktop_relaunch_smoke.py
          --binary $<TARGET_FILE:midnightbsd-session> --fixture $<TARGET_FILE:desktop_relaunch_fixture>)
        set_tests_properties(desktop_relaunch_smoke PROPERTIES TIMEOUT 100)
        add_test(NAME coordinated_logout_smoke COMMAND ${Python3_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/logout_smoke.py
          --binary $<TARGET_FILE:midnightbsd-session> --fixture $<TARGET_FILE:xsmp_logout_fixture>)
        set_tests_properties(coordinated_logout_smoke PROPERTIES TIMEOUT 100)
        add_test(NAME application_changed_resolution_smoke COMMAND ${Python3_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/application_restore_smoke.py --placements
          --width 3840 --height 2160 --restore-width 1280 --restore-height 720
          --binary $<TARGET_FILE:midnightbsd-session> --fixture $<TARGET_FILE:xsmp_restore_fixture>
          --output ${CMAKE_CURRENT_BINARY_DIR}/application-changed-resolution-results)
        set_tests_properties(application_changed_resolution_smoke PROPERTIES TIMEOUT 100)
        add_test(NAME application_placement_smoke COMMAND ${Python3_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/application_restore_smoke.py --placements
          --binary $<TARGET_FILE:midnightbsd-session> --fixture $<TARGET_FILE:xsmp_restore_fixture>
          --output ${CMAKE_CURRENT_BINARY_DIR}/application-placement-results)
        set_tests_properties(application_placement_smoke PROPERTIES TIMEOUT 100)
      endif()
    endif()
  endif()
  add_executable(desktop_services_test tests/desktop_services_test.cpp src/desktop_services.cpp)
  target_link_libraries(desktop_services_test PRIVATE midnight_core)
  add_test(NAME desktop_services_test COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:desktop_services_test>)
  add_test(NAME desktop_services_existing_test COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:desktop_services_test> existing)
  add_executable(file_manager1_test tests/file_manager1_test.cpp src/file_manager1.cpp)
  target_link_libraries(file_manager1_test PRIVATE midnight_core)
  add_test(NAME file_manager1_test COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:file_manager1_test>)
endif()

set(CPACK_PACKAGE_NAME "midnight-wm")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_SOURCE_PACKAGE_FILE_NAME "midnight-wm-${PROJECT_VERSION}")
set(CPACK_SOURCE_GENERATOR "TGZ")
set(CPACK_SOURCE_IGNORE_FILES "/build/;/.git/;/.cache/;/_CPack_Packages/;[.]core$;/packaging/mports/.*/distinfo$;/packaging/mports/.*/work/;[.]tar[.]gz$")
include(CPack)

add_executable(bluetooth_fixture tests/bluetooth_fixture.cpp)
add_executable(bluetooth_test tests/bluetooth_test.cpp)
target_link_libraries(bluetooth_test PRIVATE midnight_core)
add_test(NAME bluetooth_test COMMAND bluetooth_test $<TARGET_FILE:bluetooth_fixture>)
endif()

install(TARGETS midnightbsd-chat RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES data/midnightbsd-chat.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES data/icons/midnightbsd-chat.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES data/icons/midnightbsd-chat-48.png DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/48x48/apps RENAME midnightbsd-chat.png)
install(FILES man/man1/midnightbsd-chat.1 DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)

enable_testing()
find_program(XVFB Xvfb)
find_package(Python3 COMPONENTS Interpreter)
find_program(DBUS_RUN_SESSION dbus-run-session)

add_executable(chat_test tests/chat_test.cpp)
target_link_libraries(chat_test PRIVATE midnight_chat Threads::Threads)
if(XVFB AND Python3_Interpreter_FOUND AND DBUS_RUN_SESSION)
  add_executable(chat_lifecycle_test tests/chat_lifecycle_test.cpp)
  target_link_libraries(chat_lifecycle_test PRIVATE midnight_chat PkgConfig::GTK3)
  add_test(NAME chat_lifecycle_test COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/chat_lifecycle_test.py $<TARGET_FILE:chat_lifecycle_test>)
  set_tests_properties(chat_lifecycle_test PROPERTIES TIMEOUT 60)
endif()
if(Python3_Interpreter_FOUND)
  add_test(NAME chat_protocol_test COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/chat_protocol_test.py $<TARGET_FILE:chat_test>)
  set_tests_properties(chat_protocol_test PROPERTIES TIMEOUT 50)
endif()

add_executable(chat_tools_test tests/chat_tools_test.cpp)
target_link_libraries(chat_tools_test PRIVATE midnight_chat)
if(Python3_Interpreter_FOUND)
  add_test(NAME chat_tools_protocol COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/chat_tools_protocol.py $<TARGET_FILE:chat_tools_test>)
  set_tests_properties(chat_tools_protocol PROPERTIES TIMEOUT 50)
endif()
