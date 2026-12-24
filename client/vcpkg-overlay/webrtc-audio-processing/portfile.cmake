vcpkg_check_linkage(ONLY_STATIC_LIBRARY)

# Not the archive of GitLab: the name of the folder in it changed back and forth in December 2026, and
# its checksum with it. This is the commit of the tag v2.1, and git checks what it gets against it.
vcpkg_from_git(
    OUT_SOURCE_PATH SOURCE_PATH
    URL https://gitlab.freedesktop.org/pulseaudio/webrtc-audio-processing.git
    REF 846fe90a289f58b7c9303a635142aa2c7caa93e5
    HEAD_REF master
)

# Newer Abseil versions no longer have this library, and nothing here needs it.
vcpkg_replace_string("${SOURCE_PATH}/meson.build" "  dependency('absl_bad_optional_access'),\n" "")
vcpkg_replace_string("${SOURCE_PATH}/meson.build" "subdir('examples')" "")

# GCC needs this include, other compilers get it by chance.
vcpkg_replace_string("${SOURCE_PATH}/webrtc/rtc_base/trace_event.h" "#include <string>" "#include <cstdint>\n#include <string>")

# absl::Nullable<X> and absl::Nonnull<X> were mere annotations for X. Newer Abseil
# versions dropped them.
file(GLOB_RECURSE sources "${SOURCE_PATH}/webrtc/*.h" "${SOURCE_PATH}/webrtc/*.cc")
foreach(source IN LISTS sources)
    file(READ "${source}" content)
    string(REGEX REPLACE "absl::(Nullable|Nonnull)<(([^<>]|<([^<>]|<[^<>]*>)*>)*)>" "\\2" replaced "${content}")
    if(NOT replaced STREQUAL content)
        file(WRITE "${source}" "${replaced}")
    endif()
endforeach()

vcpkg_configure_meson(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -Dcpp_std=c++20  # MSVC accepts the designated initializers only in this mode
)
vcpkg_install_meson()
vcpkg_fixup_pkgconfig()
vcpkg_copy_pdbs()

file(INSTALL "${CURRENT_PORT_DIR}/webrtc-audio-processing-config.cmake"
    DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/COPYING")
