cmake_minimum_required(VERSION 3.24)

set(_biv_version_file "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_biv_version_file}")
if(NOT EXISTS "${_biv_version_file}")
    message(FATAL_ERROR "Missing VERSION file at ${_biv_version_file}")
endif()
file(READ "${_biv_version_file}" BIV_VERSION)
string(STRIP "${BIV_VERSION}" BIV_VERSION)
if(NOT BIV_VERSION MATCHES "^([0-9]+(\\.[0-9]+)?(\\.[0-9]+)?(\\.[0-9]+)?)([+-].*)?$")
    message(FATAL_ERROR "Invalid version string '${BIV_VERSION}' in ${_biv_version_file}")
endif()
set(_biv_cmake_version "${CMAKE_MATCH_1}")

project(bowsers_image_viewer VERSION ${_biv_cmake_version} LANGUAGES CXX)

# The Windows cross toolchain is selected with -DCMAKE_TOOLCHAIN_FILE=... at
# configure time. Keep the normal native build path unchanged.
option(BIV_ENABLE_LINUX_DESKTOP_INTEGRATION "Install a Linux desktop entry and icon" ON)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# sqlite3.c (vendored below) is C, not C++.
enable_language(C)

if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    add_compile_options(-Wno-mismatched-new-delete)
endif()

# ---------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------
option(BIV_ENABLE_ARCHIVES "Enable opening images directly from .zip/.rar via libarchive" ON)
option(BIV_ENABLE_AVIF "Enable AVIF decoding via libavif" ON)
option(BIV_ENABLE_WEBP "Enable WebP decoding via libwebp" ON)
option(BIV_ENABLE_JXL "Enable JPEG XL decoding via libjxl" ON)
option(BIV_ENABLE_VIDEO "Enable video + animated GIF playback via FFmpeg and miniaudio" ON)
option(BIV_ENABLE_JPEG "Fast JPEG thumbnails via libjpeg-turbo DCT scaling (falls back to stb_image if not found)" ON)
option(BIV_ENABLE_PNG "Fast PNG thumbnails via libpng row streaming (falls back to stb_image if not found)" ON)
option(BIV_ENABLE_SVG "Enable SVG rasterization via lunasvg" ON)
option(BIV_WINDOWS_CONSOLE "Windows: build as a console app (opens a terminal window; handy for debugging)" OFF)

# ---------------------------------------------------------------------------
# Dependencies
# ---------------------------------------------------------------------------
include(FetchContent)
find_package(Threads REQUIRED)

set(SLINT_CARGO_RELEASE_PROFILE ON CACHE BOOL "Force Slint Cargo release profile" FORCE)

set(SLINT_FEATURE_INTERPRETER OFF CACHE BOOL "" FORCE)
set(SLINT_FEATURE_LIVE_PREVIEW OFF CACHE BOOL "" FORCE)
set(SLINT_FEATURE_RENDERER_FEMTOVG ON CACHE BOOL "" FORCE)
set(SLINT_FEATURE_RENDERER_SOFTWARE OFF CACHE BOOL "" FORCE)
set(SLINT_FEATURE_RENDERER_SKIA OFF CACHE BOOL "" FORCE)

# Slint C++ API. Pin an exact tag so pixel-rendering behavior (nearest vs
# smooth) stays consistent across builds; bump deliberately.
FetchContent_Declare(
    Slint
    GIT_REPOSITORY https://github.com/slint-ui/slint.git
    GIT_TAG        v1.19.1
    SOURCE_SUBDIR  api/cpp
    FIND_PACKAGE_ARGS 1.19.1
)

FetchContent_MakeAvailable(Slint)

# jemalloc only speeds up the build-time .slint compiler, and its C build is
# fragile on newer toolchains.
if(TARGET slint-compiler)
    get_target_property(slint_compiler_features slint-compiler CORROSION_FEATURES)
    list(REMOVE_ITEM slint_compiler_features jemalloc)
    set_property(TARGET slint-compiler PROPERTY CORROSION_FEATURES ${slint_compiler_features})
endif()

# stb_image: single header fetched at configure time.
FetchContent_Declare(
    stb
    GIT_REPOSITORY https://github.com/nothings/stb.git
    GIT_TAG        master
)
FetchContent_MakeAvailable(stb)

if(BIV_ENABLE_SVG)
    set(LUNASVG_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        lunasvg
        GIT_REPOSITORY https://github.com/sammycage/lunasvg.git
        GIT_TAG        v3.2.1
    )
    FetchContent_MakeAvailable(lunasvg)
endif()

if(BIV_ENABLE_ARCHIVES)
    find_package(LibArchive REQUIRED)
endif()

if(BIV_ENABLE_AVIF OR BIV_ENABLE_WEBP OR BIV_ENABLE_JXL)
    find_package(PkgConfig REQUIRED)
endif()

if(BIV_ENABLE_AVIF)
    pkg_check_modules(AVIF REQUIRED libavif)
endif()

if(BIV_ENABLE_WEBP)
    # libwebpdemux provides WebPAnimDecoder, used to pull a still first frame
    # out of animated WebP files.
    pkg_check_modules(WEBP REQUIRED libwebp libwebpdemux)
endif()

if(BIV_ENABLE_JXL)
    pkg_check_modules(JXL REQUIRED libjxl)
endif()

# Built with XMP support (EXIV2_ENABLE_XMP) so ratings can be stored as XMP.
find_package(exiv2 REQUIRED CONFIG NAMES exiv2)

# libjpeg-turbo decodes JPEGs at 1/2, 1/4 or 1/8 size directly, which is what
# makes thumbnails of large photos fast. Optional: without it thumbnails fall
# back to a full stb_image decode.
if(BIV_ENABLE_JPEG)
    find_package(JPEG)
    if(NOT JPEG_FOUND)
        message(WARNING "libjpeg-turbo not found: JPEG thumbnails will use the slower full-size decoder")
        set(BIV_ENABLE_JPEG OFF)
    endif()
endif()

# libpng hands over PNGs one row at a time, so a thumbnail is built without ever
# holding the full-size image, and it inflates through the system zlib (often
# zlib-ng, which is much faster than stb_image's own inflate). Optional: without
# it PNG thumbnails fall back to a full stb_image decode.
if(BIV_ENABLE_PNG)
    find_package(PNG)
    if(NOT PNG_FOUND)
        message(WARNING "libpng not found: PNG thumbnails will use the slower full-size decoder")
        set(BIV_ENABLE_PNG OFF)
    endif()
endif()

if(BIV_ENABLE_VIDEO)
    find_package(PkgConfig REQUIRED)
    # FFmpeg >= 6.0 (uses the AVChannelLayout API): libavformat demuxes mkv/mp4/
    # webm/gif/..., libavcodec decodes, libswscale converts frames to RGBA,
    # libswresample converts audio for the output device.
    pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
        libavformat>=60 libavcodec>=60 libavutil libswscale libswresample)

    # miniaudio: single public-domain header used for audio output (playback only).
    FetchContent_Declare(
        miniaudio
        URL https://raw.githubusercontent.com/mackron/miniaudio/0.11.25/miniaudio.h
        DOWNLOAD_NO_EXTRACT TRUE
    )
    FetchContent_MakeAvailable(miniaudio)
endif()

# ---------------------------------------------------------------------------
# clip: cross-platform clipboard (vendored)
# ---------------------------------------------------------------------------
set(CLIP_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CLIP_TESTS OFF CACHE BOOL "" FORCE)
set(CLIP_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/clip)

# ---------------------------------------------------------------------------
# sqlite3: public-domain amalgamation (vendored), backs the settings store
# (src/util/store_sqlite.*). Built as its own tiny static library so the
# single ~250k-line generated .c file only ever gets compiled once.
# ---------------------------------------------------------------------------
add_library(sqlite3 STATIC third_party/sqlite3/sqlite3.c)
target_include_directories(sqlite3 SYSTEM PUBLIC third_party/sqlite3)
target_compile_definitions(sqlite3 PRIVATE
    SQLITE_THREADSAFE=1
    SQLITE_OMIT_LOAD_EXTENSION      # config db never loads extensions; smaller attack surface
    SQLITE_DQS=0                    # reject double-quoted string literals (modern, safer default)
)
target_link_libraries(sqlite3 PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
if (NOT MSVC)
    target_link_libraries(sqlite3 PRIVATE m)
endif()

# ---------------------------------------------------------------------------
# Main executable
# ---------------------------------------------------------------------------
add_executable(bowsers_image_viewer
    src/main.cpp
    src/ui/app.cpp
    src/ui/toast.cpp
    src/ui/window_state.cpp
    src/ui/clipboard_copy.cpp
    src/image/rating.cpp
    src/ui/folder_model.cpp
    src/ui/image_loader.cpp
    src/ui/gl_api.cpp
    src/ui/gl_program.cpp
    src/ui/gpu_edits.cpp
    src/ui/gpu_filters.cpp
    src/ui/gpu_image.cpp
    src/ui/gpu_panorama.cpp
    src/ui/gpu_scopes.cpp
    src/ui/video_controller.cpp   # compiles to a no-op stub when BIV_ENABLE_VIDEO=OFF
    src/platform/windows_file_association.cpp
    src/platform/windows_console.cpp
    src/platform/windows_argv.cpp
    src/platform/windows_folder_sort.cpp
    src/platform/trash.cpp
    src/ui/sidebar/metadata.cpp
    src/image/image_document.cpp
    src/image/decode.cpp
    src/image/encode.cpp
    src/processing/edit_stack.cpp
    src/image/thumbnail.cpp
    src/image/box_downscaler.cpp
    src/image/resize.cpp
    src/image/image_formats/clip_decoder.cpp
    src/image/image_formats/kra_decoder.cpp
    src/image/image_formats/ora_decoder.cpp
    src/image/image_formats/format_registry.cpp
    third_party/stb/stb_image_resize2.h
    src/filesystem/directory_model.cpp
    src/filesystem/recursive_scanner.cpp
    src/filesystem/archive_source.cpp
    src/net/http_client.cpp
    src/net/tile_cache.cpp
    src/util/app_config.cpp
    src/util/store_sqlite.cpp
)

if (MINGW)
    target_link_libraries(bowsers_image_viewer PRIVATE stdc++exp)
endif()

set_property(TARGET bowsers_image_viewer PROPERTY SLINT_EMBED_RESOURCES embed-files)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/translations")
    set_property(TARGET bowsers_image_viewer PROPERTY SLINT_BUNDLE_TRANSLATIONS "${CMAKE_CURRENT_SOURCE_DIR}/translations")
endif()
set_property(TARGET bowsers_image_viewer PROPERTY SLINT_NO_DEFAULT_TRANSLATION_CONTEXT ON)

slint_target_sources(bowsers_image_viewer ui/app.slint EDITION 1.19)

target_compile_features(bowsers_image_viewer PRIVATE cxx_std_23)

configure_file(cmake/biv_version.hpp.in
    ${CMAKE_CURRENT_BINARY_DIR}/generated/biv_version.hpp @ONLY)

target_include_directories(bowsers_image_viewer PRIVATE
    ${CMAKE_CURRENT_BINARY_DIR}/generated
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/third_party/portable-file-dialogs
    ${CMAKE_SOURCE_DIR}/third_party
    ${stb_SOURCE_DIR}
)

target_link_libraries(bowsers_image_viewer PRIVATE Slint::Slint Threads::Threads clip sqlite3 ${CMAKE_DL_LIBS})

# A static Slint does not bring along the system libraries its dependencies use.
if(UNIX AND NOT APPLE AND NOT BUILD_SHARED_LIBS)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(FONTCONFIG REQUIRED IMPORTED_TARGET fontconfig)
    target_link_libraries(bowsers_image_viewer PRIVATE PkgConfig::FONTCONFIG)
endif()

if(WIN32)
    target_sources(bowsers_image_viewer PRIVATE assets/bowsers_image_viewer.rc)
    # shell32: file associations (windows_file_association.cpp) and the
    # shellbag PIDL helpers windows_folder_sort.cpp reads Explorer's
    # per-folder sort with. advapi32: the registry calls both of those use;
    # normally pulled in by default anyway, but linked explicitly since we
    # now depend on it directly rather than just transitively.
    target_link_libraries(bowsers_image_viewer PRIVATE shell32 shlwapi advapi32 winhttp ole32 uuid)

    # GUI subsystem: no terminal window on launch. MinGW gets -mwindows (its CRT
    # still calls main()); MSVC needs the entry point pointed at main() explicitly.
    # platform::attach_parent_console() restores --help/--version output when the
    # app is started from a terminal. Configure with -DBIV_WINDOWS_CONSOLE=ON to
    # get a normal console app back.
    if(NOT BIV_WINDOWS_CONSOLE)
        set_target_properties(bowsers_image_viewer PROPERTIES WIN32_EXECUTABLE TRUE)
        if(MSVC)
            target_link_options(bowsers_image_viewer PRIVATE /ENTRY:mainCRTStartup)
        endif()
    endif()
endif()
if(NOT WIN32)
    find_package(CURL)
    if(CURL_FOUND)
        target_compile_definitions(bowsers_image_viewer PRIVATE BIV_ENABLE_CURL=1)
        target_link_libraries(bowsers_image_viewer PRIVATE CURL::libcurl)
    endif()
endif()

if(TARGET Exiv2::exiv2lib)
    target_link_libraries(bowsers_image_viewer PRIVATE Exiv2::exiv2lib)
else()
    target_link_libraries(bowsers_image_viewer PRIVATE exiv2lib)
endif()

if(BIV_ENABLE_ARCHIVES)
    target_compile_definitions(bowsers_image_viewer PRIVATE BIV_ENABLE_ARCHIVES=1)
    target_include_directories(bowsers_image_viewer PRIVATE ${LibArchive_INCLUDE_DIRS})
    target_link_libraries(bowsers_image_viewer PRIVATE ${LibArchive_LIBRARIES})
endif()

if(BIV_ENABLE_AVIF)
    target_compile_definitions(bowsers_image_viewer PRIVATE BIV_ENABLE_AVIF=1)
    target_include_directories(bowsers_image_viewer PRIVATE ${AVIF_INCLUDE_DIRS})
    target_link_directories(bowsers_image_viewer PRIVATE ${AVIF_LIBRARY_DIRS})
    target_link_libraries(bowsers_image_viewer PRIVATE ${AVIF_LIBRARIES})
endif()

if(BIV_ENABLE_WEBP)
    target_compile_definitions(bowsers_image_viewer PRIVATE BIV_ENABLE_WEBP=1)
    target_include_directories(bowsers_image_viewer PRIVATE ${WEBP_INCLUDE_DIRS})
    target_link_directories(bowsers_image_viewer PRIVATE ${WEBP_LIBRARY_DIRS})
    target_link_libraries(bowsers_image_viewer PRIVATE ${WEBP_LIBRARIES})
endif()

if(BIV_ENABLE_JXL)
    target_compile_definitions(bowsers_image_viewer PRIVATE BIV_ENABLE_JXL=1)
    target_include_directories(bowsers_image_viewer PRIVATE ${JXL_INCLUDE_DIRS})
    target_link_directories(bowsers_image_viewer PRIVATE ${JXL_LIBRARY_DIRS})
    target_link_libraries(bowsers_image_viewer PRIVATE ${JXL_LIBRARIES})
endif()

if(BIV_ENABLE_JPEG)
    target_sources(bowsers_image_viewer PRIVATE src/image/image_formats/jpeg_scaled.cpp)
    target_compile_definitions(bowsers_image_viewer PRIVATE BIV_ENABLE_JPEG=1)
    target_link_libraries(bowsers_image_viewer PRIVATE JPEG::JPEG)
endif()

if(BIV_ENABLE_PNG)
    target_sources(bowsers_image_viewer PRIVATE src/image/image_formats/png_scaled.cpp)
    target_compile_definitions(bowsers_image_viewer PRIVATE BIV_ENABLE_PNG=1)
    target_link_libraries(bowsers_image_viewer PRIVATE PNG::PNG)
endif()

if(BIV_ENABLE_SVG)
    target_sources(bowsers_image_viewer PRIVATE src/image/image_formats/svg_scaled.cpp)
    target_compile_definitions(bowsers_image_viewer PRIVATE BIV_ENABLE_SVG=1)
    target_link_libraries(bowsers_image_viewer PRIVATE lunasvg)
endif()

if(BIV_ENABLE_VIDEO)
    target_sources(bowsers_image_viewer PRIVATE src/video/video_player.cpp)
    target_compile_definitions(bowsers_image_viewer PRIVATE BIV_ENABLE_VIDEO=1)
    target_include_directories(bowsers_image_viewer SYSTEM PRIVATE ${miniaudio_SOURCE_DIR})
    target_link_libraries(bowsers_image_viewer PRIVATE PkgConfig::FFMPEG ${CMAKE_DL_LIBS})
endif()

if(MSVC)
    target_compile_options(bowsers_image_viewer PRIVATE /W4 /utf-8)
    target_compile_options(bowsers_image_viewer PRIVATE
        $<$<CONFIG:Release>:/O2 /Ob3 /Oi /Ot /Gy /GL /GS- /Zc:inline>)
    target_link_options(bowsers_image_viewer PRIVATE
        $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF /INCREMENTAL:NO>)
    target_compile_options(sqlite3 PRIVATE
        $<$<CONFIG:Release>:/O2 /Ob3 /Oi /Ot /Gy /GL /GS->)
    target_compile_options(clip PRIVATE
        $<$<CONFIG:Release>:/O2 /Ob3 /Oi /Ot /Gy /GL>)
else()
    target_compile_options(bowsers_image_viewer PRIVATE -Wall -Wextra)
endif()

# Packages only ship this component, which keeps the install rules of fetched
# dependencies (e.g. Slint's headers and compiler) out of them.
set(BIV_INSTALL_COMPONENT app)

# Names the desktop entry, icons and window class. Must match the app id the
# program reports at runtime.
set(BIV_APP_ID "bowsers_image_viewer" CACHE STRING "Linux desktop entry and icon name")

install(TARGETS bowsers_image_viewer RUNTIME DESTINATION bin COMPONENT ${BIV_INSTALL_COMPONENT})

foreach(lib IN ITEMS clip lunasvg plutovg)
    if(TARGET ${lib})
        get_target_property(lib_type ${lib} TYPE)
        if(lib_type STREQUAL "SHARED_LIBRARY")
            install(TARGETS ${lib}
                RUNTIME DESTINATION bin
                LIBRARY DESTINATION lib
                COMPONENT ${BIV_INSTALL_COMPONENT})
        endif()
    endif()
endforeach()

if(UNIX AND NOT APPLE AND BIV_ENABLE_LINUX_DESKTOP_INTEGRATION)
    set(biv_metainfo io.github.Bowserinator.BowsersImageViewer.metainfo.xml)
    configure_file(share/applications/bowsers_image_viewer.desktop.in
        ${CMAKE_CURRENT_BINARY_DIR}/share/applications/${BIV_APP_ID}.desktop @ONLY)
    string(TIMESTAMP BIV_BUILD_DATE "%Y-%m-%d" UTC)
    configure_file(share/metainfo/${biv_metainfo}.in
        ${CMAKE_CURRENT_BINARY_DIR}/share/metainfo/${biv_metainfo} @ONLY)

    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/share/applications/${BIV_APP_ID}.desktop
        DESTINATION share/applications
        COMPONENT ${BIV_INSTALL_COMPONENT})
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/share/metainfo/${biv_metainfo}
        DESTINATION share/metainfo
        COMPONENT ${BIV_INSTALL_COMPONENT})

    install(FILES ui/icon.png
        DESTINATION share/icons/hicolor/512x512/apps
        RENAME ${BIV_APP_ID}.png
        COMPONENT ${BIV_INSTALL_COMPONENT})
    foreach(size IN ITEMS 16 24 32 48 64 128 256)
        install(FILES assets/icons/icon-${size}.png
            DESTINATION share/icons/hicolor/${size}x${size}/apps
            RENAME ${BIV_APP_ID}.png
            COMPONENT ${BIV_INSTALL_COMPONENT})
    endforeach()

    install(FILES LICENSE.md
        DESTINATION share/doc/bowsers-image-viewer
        RENAME copyright
        COMPONENT ${BIV_INSTALL_COMPONENT})
endif()

include(cmake/packaging.cmake)
