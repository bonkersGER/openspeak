# QRhi, for drawing with the graphics card, comes with GuiPrivate; its interface is kept stable all the same.
set(QT_NO_PRIVATE_MODULE_WARNING ON)
find_package(Qt6 6.8 REQUIRED COMPONENTS Gui GuiPrivate LinguistTools Multimedia Network ShaderTools Svg Test Widgets)
set(CMAKE_AUTOMOC ON)

add_library(openspeak_ui STATIC
    app/audio.cpp app/audio.hpp
    app/away.cpp app/away.hpp
    app/camera_capture.cpp app/camera_capture.hpp
    app/chat.cpp app/chat.hpp
    app/connect_page.cpp app/connect_page.hpp
    app/connection.cpp app/connection.hpp
    app/connection_stats.cpp app/connection_stats.hpp
    app/connection_status.cpp app/connection_status.hpp
    app/desktop_keys.hpp
    app/first_picture.cpp app/first_picture.hpp
    app/flow_layout.cpp app/flow_layout.hpp
    app/icons.cpp app/icons.hpp
    app/level_meter.cpp app/level_meter.hpp
    app/log_file.cpp app/log_file.hpp
    app/profile_store.cpp app/profile_store.hpp
    app/main_window.cpp app/main_window.hpp
    app/meeting_window.cpp app/meeting_window.hpp
    app/menu_entry.hpp
    app/menu_parts.cpp app/menu_parts.hpp
    app/message_input.cpp app/message_input.hpp
    app/picture.cpp app/picture.hpp
    app/remote_control.cpp app/remote_control.hpp
    app/screen_capture.cpp app/screen_capture.hpp
    app/sound_capture.hpp
    app/screen_window.cpp app/screen_window.hpp
    app/secrets.hpp
    app/server_finder.cpp app/server_finder.hpp
    app/server_page.cpp app/server_page.hpp
    app/settings.cpp app/settings.hpp
    app/settings_dialog.cpp app/settings_dialog.hpp
    app/share_dialog.cpp app/share_dialog.hpp
    app/sounds.cpp app/sounds.hpp
    app/theme.cpp app/theme.hpp
    app/tray.cpp app/tray.hpp
    app/updates.cpp app/updates.hpp
    app/video_view.cpp app/video_view.hpp)
target_link_libraries(openspeak_ui PUBLIC openspeak_core Qt6::Network Qt6::Svg Qt6::Widgets
    PRIVATE LibDataChannel::LibDataChannel Qt6::GuiPrivate Qt6::Multimedia)  # GuiPrivate: QRhi
if(WIN32)
    target_sources(openspeak_ui PRIVATE app/desktop_keys_windows.cpp app/last_input_windows.cpp
                   app/menu_entry_windows.cpp app/screen_capture_windows.cpp app/secrets_windows.cpp app/sound_capture_windows.cpp)
    target_link_libraries(openspeak_ui PRIVATE crypt32 d3d11 dbghelp dwmapi mmdevapi windowsapp winmm wintrust)
else()
    find_package(Qt6 6.8 REQUIRED COMPONENTS DBus)
    find_package(X11 REQUIRED COMPONENTS Xext)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(WAYLAND REQUIRED IMPORTED_TARGET wayland-client)
    target_sources(openspeak_ui PRIVATE app/desktop_keys_linux.cpp app/desktop_keys_linux.hpp
                   app/last_input_linux.cpp app/last_input_linux.hpp app/menu_entry_linux.cpp
                   app/notifications_linux.cpp app/notifications_linux.hpp
                   app/portal_linux.cpp app/portal_linux.hpp
                   app/screen_capture_linux.cpp app/screen_cast_linux.cpp app/screen_cast_linux.hpp
                   app/screen_cast_pipewire.cpp app/screen_grabber_linux.hpp app/screen_grabber_x11.cpp
                   app/secrets_linux.cpp app/secrets_linux.hpp
                   app/sound_capture_linux.cpp app/sound_capture_linux.hpp)
    pkg_check_modules(PULSE REQUIRED IMPORTED_TARGET libpulse)
    pkg_check_modules(XCB REQUIRED IMPORTED_TARGET xcb xcb-composite xcb-shm xcb-xfixes)
    # Only its headers: the library is looked for while running. See screen_cast_pipewire.cpp.
    pkg_check_modules(PIPEWIRE REQUIRED libpipewire-0.3)
    target_include_directories(openspeak_ui SYSTEM PRIVATE ${PIPEWIRE_INCLUDE_DIRS})
    target_link_libraries(openspeak_ui PRIVATE OpenSSL::Crypto Qt6::DBus X11::X11 X11::Xext PkgConfig::WAYLAND
        PkgConfig::PULSE PkgConfig::XCB ${CMAKE_DL_LIBS})

    # What the compositor and we say to each other, made from its description.
    enable_language(C)
    pkg_get_variable(protocols wayland-protocols pkgdatadir)
    pkg_get_variable(scanner wayland-scanner wayland_scanner)
    set(idle ${protocols}/staging/ext-idle-notify/ext-idle-notify-v1.xml)
    set(generated ${CMAKE_CURRENT_BINARY_DIR}/wayland)
    file(MAKE_DIRECTORY ${generated})
    foreach(kind client-header server-header private-code)
        string(REPLACE "-header" "-protocol.h" file ext-idle-notify-v1-${kind})
        string(REPLACE "private-code" "protocol.c" file ${file})
        add_custom_command(OUTPUT ${generated}/${file} DEPENDS ${idle}
            COMMAND ${scanner} ${kind} ${idle} ${generated}/${file} VERBATIM)
        list(APPEND wayland_files ${generated}/${file})
    endforeach()
    add_library(openspeak_wayland STATIC ${wayland_files})
    target_include_directories(openspeak_wayland PUBLIC ${generated})
    set_target_properties(openspeak_wayland PROPERTIES AUTOMOC OFF POSITION_INDEPENDENT_CODE ON)
    target_link_libraries(openspeak_wayland PUBLIC PkgConfig::WAYLAND)
    target_link_libraries(openspeak_ui PRIVATE openspeak_wayland)
endif()
# Known, but not compiled: wherever the texts for translation are collected, those of the other systems stay.
file(GLOB of_systems RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} CONFIGURE_DEPENDS
    app/*_windows.cpp app/*_linux.cpp app/*_x11.cpp app/*_pipewire.cpp)
get_target_property(compiled openspeak_ui SOURCES)
list(REMOVE_ITEM of_systems ${compiled})
set_source_files_properties(${of_systems} PROPERTIES HEADER_FILE_ONLY ON SKIP_AUTOMOC ON)
target_sources(openspeak_ui PRIVATE ${of_systems})
# Qt would otherwise turn ordinary words like "slots" into macros. The version is set in
# CMakeLists.txt only, and also reaches the file properties and the installer.
target_compile_definitions(openspeak_ui PUBLIC QT_NO_KEYWORDS
    OPENSPEAK_VERSION="${PROJECT_VERSION}"
    OPENSPEAK_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    OPENSPEAK_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    OPENSPEAK_VERSION_PATCH=${PROJECT_VERSION_PATCH})

qt_add_executable(openspeak WIN32 app/main.cpp)
if(WIN32)
    target_sources(openspeak PRIVATE app/openspeak.rc)
endif()
target_link_libraries(openspeak PRIVATE openspeak_ui)
if(NOT WIN32)
    # Where Linux looks for programs. See scripts/build-appimage.py for the libraries.
    set(app_id io.github.bonkersger.OpenSpeak)
    set_target_properties(openspeak PROPERTIES INSTALL_RPATH $ORIGIN/../lib)
    install(TARGETS openspeak RUNTIME DESTINATION bin)
    install(FILES linux/${app_id}.desktop DESTINATION share/applications)
    install(FILES linux/${app_id}.metainfo.xml DESTINATION share/metainfo)
    install(FILES app/icons/openspeak.svg DESTINATION share/icons/hicolor/scalable/apps RENAME ${app_id}.svg)
endif()

qt_add_executable(openspeak-app-tests tests/app_test.cpp)
target_link_libraries(openspeak-app-tests PRIVATE openspeak_ui Qt6::Test)
target_compile_definitions(openspeak-app-tests PRIVATE
    OPENSPEAK_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME app COMMAND openspeak-app-tests)
set_tests_properties(app PROPERTIES SKIP_RETURN_CODE 77)

if(NOT WIN32)
    pkg_check_modules(PIPEWIRE_SERVICE REQUIRED IMPORTED_TARGET libpipewire-0.3)
    pkg_check_modules(PULSE_SIMPLE REQUIRED IMPORTED_TARGET libpulse-simple)
    pkg_check_modules(WAYLAND_SERVER REQUIRED IMPORTED_TARGET wayland-server)
    find_package(X11 REQUIRED COMPONENTS Xtst)
    qt_add_executable(openspeak-linux-tests tests/linux_test.cpp)
    target_link_libraries(openspeak-linux-tests PRIVATE openspeak_ui openspeak_wayland
        PkgConfig::PIPEWIRE_SERVICE PkgConfig::PULSE_SIMPLE PkgConfig::WAYLAND_SERVER
        Qt6::DBus Qt6::Test X11::X11 X11::Xtst)
    find_program(DBUS_RUN_SESSION dbus-run-session REQUIRED)
    add_test(NAME linux COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:openspeak-linux-tests>)
    # Real pictures of windows, from the X server that all tests run with. On Windows, that takes a desktop.
    add_test(NAME capture COMMAND openspeak-app-tests windowsAreCaptured closedWindowsAreNoticed)
    set_tests_properties(capture PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT
        "QT_QPA_PLATFORM=xcb;OPENSPEAK_CAPTURE=1;OPENSPEAK_TEST_NAME=OpenSpeakTest-capture")
endif()

# Embedded into the executables: resources of static libraries need extra care.
file(GLOB icons RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} CONFIGURE_DEPENDS app/icons/*.svg)
foreach(program openspeak openspeak-app-tests)
    qt_add_resources(${program} icons PREFIX / BASE app FILES ${icons})
    # Translated for every graphics interface when building; nothing is compiled while running.
    # Not for OpenGL ES 2, which cannot read single pixels of a texture.
    qt_add_shaders(${program} shaders PRECOMPILE PREFIX / BASE app GLSL "300es,330" HLSL 50 MSL 12
        FILES app/shaders/video.vert app/shaders/video.frag)
endforeach()
# One call for both: two would update the same file at the same time.
qt_add_translations(TARGETS openspeak openspeak-app-tests
    TS_FILES app/i18n/openspeak_de.ts
    SOURCE_TARGETS openspeak_ui
    RESOURCE_PREFIX /i18n
    LUPDATE_OPTIONS -no-obsolete -locations none)

if(WIN32)
    # Puts the Qt libraries next to the programs, so that they start by double click.
    foreach(program openspeak openspeak-app-tests)
        add_custom_command(TARGET ${program} POST_BUILD
            COMMAND $<TARGET_FILE:Qt6::windeployqt> --no-compiler-runtime --no-opengl-sw
                --no-system-d3d-compiler --verbose 0 $<TARGET_FILE:${program}>
            COMMENT "Copying Qt libraries for ${program}")
    endforeach()
    # Both write to the same folder and must not do so at the same time.
    add_dependencies(openspeak-app-tests openspeak)

    # A sanitizer catches the crash itself.
    if(NOT OPENSPEAK_SANITIZE)
        add_test(NAME crash-report COMMAND ${CMAKE_COMMAND} -DPROGRAM=$<TARGET_FILE:openspeak>
            -DFOLDER=${CMAKE_CURRENT_BINARY_DIR}/crash-test -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/crash_report.cmake)
    endif()
    # Crash reports only help with the matching symbols: openspeak.pdb, kept by the CI with
    # each build. /Z7 puts them into the objects, so that the static libraries bring theirs.
    target_link_options(openspeak PRIVATE $<$<CONFIG:Release>:/DEBUG:FULL /OPT:REF /OPT:ICF>)
endif()
