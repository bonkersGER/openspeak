cmake_minimum_required(VERSION 3.25)
project(openspeak-client VERSION 0.1.44 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(LibDataChannel CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(Opus CONFIG REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)
find_package(unofficial-libvpx CONFIG REQUIRED)
find_package(webrtc-audio-processing CONFIG REQUIRED)
find_path(MINIAUDIO_INCLUDE_DIR miniaudio.h REQUIRED)

# Everything except user interfaces. The Qt client will link against this too.
add_library(openspeak_core STATIC
    core/audio_device.cpp
    core/audio_engine.cpp
    core/file_transfer.cpp
    core/h264_stream.cpp
    core/h264_tuning.cpp
    core/jitter_buffer.cpp
    core/log.cpp
    core/profile.cpp
    core/rtp.cpp
    core/screen_engine.cpp
    core/screen_sound.cpp
    core/session.cpp
    core/sound_mixer.cpp
    core/time_stretch.cpp
    core/video_codec.cpp
    core/video_frame.cpp
    core/video_rtp.cpp
    core/voice_gate.cpp
    core/voice_processor.cpp)
if(WIN32)
    # H.264 through Media Foundation, which drives the encoders of graphics cards.
    target_sources(openspeak_core PRIVATE core/gpu_frame_windows.cpp core/h264_codec_windows.cpp
                   core/key_watcher_windows.cpp core/shared_frame_windows.cpp)
    target_link_libraries(openspeak_core PRIVATE d3d11 d3dcompiler dxgi dxguid mfplat mfuuid ole32)
    # Windows "N" editions come without Media Foundation; OpenSpeak must start there all the same
    # and encode in VP9, so its DLL is loaded only when it is used, and only if it is there.
    target_link_libraries(openspeak_core INTERFACE delayimp)
    target_link_options(openspeak_core INTERFACE "/DELAYLOAD:mfplat.dll")
else()
    find_package(X11 REQUIRED COMPONENTS Xi)
    target_sources(openspeak_core PRIVATE core/key_watcher_x11.cpp)
    target_link_libraries(openspeak_core PRIVATE X11::X11 X11::Xi)
    # H.264 through the FFmpeg that Qt brings. scripts/get-qt.py fetches the headers, which it lacks.
    find_library(AVCODEC NAMES libavcodec.so.63 PATH_SUFFIXES lib)
    find_library(AVUTIL NAMES libavutil.so.61 PATH_SUFFIXES lib)
    find_path(FFMPEG_INCLUDE_DIR libavcodec/avcodec.h NO_DEFAULT_PATH
        PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../.tools/qt/ffmpeg-9.0.2/include)
    if(AVCODEC AND AVUTIL AND FFMPEG_INCLUDE_DIR)
        target_sources(openspeak_core PRIVATE core/h264_codec_ffmpeg.cpp)
        target_include_directories(openspeak_core SYSTEM PRIVATE ${FFMPEG_INCLUDE_DIR})
        target_link_libraries(openspeak_core PRIVATE ${AVCODEC} ${AVUTIL})
        # They ask for a function of OpenSSL that Qt has forgotten in what it puts between the two. Ours has it.
        target_link_options(openspeak_core INTERFACE -Wl,--allow-shlib-undefined)
    else()
        message(WARNING "No FFmpeg: everybody who shares a screen with this client has to use VP9")
        target_sources(openspeak_core PRIVATE core/h264_codec_other.cpp)
    endif()
endif()
target_include_directories(openspeak_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(openspeak_core SYSTEM PRIVATE ${MINIAUDIO_INCLUDE_DIR})
target_link_libraries(openspeak_core
    PUBLIC Threads::Threads
    PRIVATE LibDataChannel::LibDataChannel nlohmann_json::nlohmann_json Opus::opus OpenSSL::Crypto
        unofficial::libvpx::libvpx webrtc-audio-processing::webrtc-audio-processing ${CMAKE_DL_LIBS})

add_executable(openspeak-cli cli/main.cpp)
if(MSVC)
    target_sources(openspeak-cli PRIVATE cli/utf8.manifest)  # UTF-8 arguments and output
endif()
target_link_libraries(openspeak-cli PRIVATE openspeak_core)

enable_testing()
find_package(doctest CONFIG REQUIRED)
add_executable(openspeak-tests
    tests/audio_engine_test.cpp
    tests/device_retry_test.cpp
    tests/file_transfer_test.cpp
    tests/jitter_buffer_test.cpp
    tests/log_test.cpp
    tests/main.cpp
    tests/network_test.cpp
    tests/rtp_test.cpp
    tests/server_state_test.cpp
    tests/session_test.cpp
    tests/sound_mixer_test.cpp
    tests/time_stretch_test.cpp
    tests/video_test.cpp
    tests/voice_processor_test.cpp)
target_link_libraries(openspeak-tests PRIVATE openspeak_core doctest::doctest Opus::opus)
if(WIN32)
    target_link_libraries(openspeak-tests PRIVATE d3d11)
else()
    find_package(X11 REQUIRED COMPONENTS Xtst)
    target_sources(openspeak-tests PRIVATE tests/key_watcher_test.cpp)
    target_link_libraries(openspeak-tests PRIVATE X11::X11 X11::Xtst)
endif()
target_compile_definitions(openspeak-tests PRIVATE OPENSPEAK_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
add_test(NAME unit COMMAND openspeak-tests)

# Needs a running server, so it is not part of ctest. See scripts/e2e.ps1.
add_executable(openspeak-e2e tests/e2e.cpp)
target_link_libraries(openspeak-e2e PRIVATE openspeak_core)

# Compares how good shared screens look with each codec and setting; takes minutes, so it is not
# part of ctest either. See tests/quality_bench.cpp.
add_executable(openspeak-quality tests/quality_bench.cpp)
target_link_libraries(openspeak-quality PRIVATE openspeak_core)
if(WIN32)
    target_link_libraries(openspeak-quality PRIVATE d3d11 winmm)
endif()

set(targets openspeak_core openspeak-cli openspeak-tests openspeak-e2e openspeak-quality)

# Finds memory errors in tests, which otherwise only crash now and then. In its own build
# folder: cmake --preset windows -B build-asan -DOPENSPEAK_SANITIZE=ON
option(OPENSPEAK_SANITIZE "Build with AddressSanitizer" OFF)

option(OPENSPEAK_APP "Build the graphical client (needs Qt 6.8 or newer)" ON)
if(OPENSPEAK_APP)
    include(app/app.cmake)
    list(APPEND targets openspeak_ui openspeak openspeak-app-tests)
    if(NOT WIN32)
        list(APPEND targets openspeak-linux-tests)
    endif()
endif()

# Below, both systems get what makes a memory error harder to use for somebody who sends broken
# voice, pictures or files: jumps and returns only go where they should, and tables with addresses
# cannot be written. Not together with the sanitizer, which finds such errors itself.
include(CheckPIESupported)
check_pie_supported(LANGUAGES CXX)

foreach(target IN LISTS targets)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 $<$<CONFIG:Release>:/Z7>)
        if(OPENSPEAK_SANITIZE)
            target_compile_options(${target} PRIVATE /fsanitize=address)
            # The libraries from vcpkg are built without it, and must agree on the containers.
            target_compile_definitions(${target} PRIVATE _DISABLE_VECTOR_ANNOTATION _DISABLE_STRING_ANNOTATION)
            target_link_options(${target} PRIVATE /INCREMENTAL:NO /DEBUG)
        else()
            target_compile_options(${target} PRIVATE /sdl $<$<CONFIG:Release>:/guard:cf>)
            # libvpx leaves broken pictures with longjmp. The libraries from vcpkg are built without
            # /guard:cf, so the linker does not know where such jumps may go, and Windows would end
            # the program: nolongjmp leaves them unchecked.
            target_link_options(${target} PRIVATE $<$<CONFIG:Release>:/guard:cf,nolongjmp>)
            if(CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "ARM")
                target_link_options(${target} PRIVATE $<$<CONFIG:Release>:/CETCOMPAT>)
            endif()
        endif()
        target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        # Designated initializers leave out members on purpose.
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)
        # Finds overlapping texts in ordinary std::string operations, where there are none (GCC bug 105329).
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 13)
            target_compile_options(${target} PRIVATE -Wno-restrict)
        endif()
        if(OPENSPEAK_SANITIZE)
            target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
            target_link_options(${target} PRIVATE -fsanitize=address,undefined)
        elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            set_target_properties(${target} PROPERTIES POSITION_INDEPENDENT_CODE ON)
            # Some distributions already set another level, and it only works with optimization.
            target_compile_options(${target} PRIVATE -fstack-protector-strong
                "$<$<CONFIG:Release>:-U_FORTIFY_SOURCE;-D_FORTIFY_SOURCE=3>")
            target_link_options(${target} PRIVATE -Wl,-z,relro,-z,now)
        endif()
    endif()
endforeach()
