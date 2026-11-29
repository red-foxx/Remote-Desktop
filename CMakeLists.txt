cmake_minimum_required(VERSION 3.15)
project(RemoteDesktopCLI VERSION 1.0 LANGUAGES C CXX)

# Set C++ standard
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Source files
set(SOURCES
    src/main.cpp
    src/screen_capture.cpp
    src/video_codec.cpp
    src/video_pipeline.cpp
    src/input_control.cpp
    src/signaling.cpp
    src/kcp_channel.cpp
    src/video_stream.cpp
    src/input_handler.cpp
    src/app_config.cpp
    third_party/kcp/ikcp.c
)

# Create executable
add_executable(RemoteDesktopCLI ${SOURCES})
find_package(Threads REQUIRED)
target_link_libraries(RemoteDesktopCLI PRIVATE Threads::Threads)

find_package(CURL 7.86 REQUIRED)
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavcodec libavformat libavutil libswscale)
else()
    find_path(FFMPEG_INCLUDE_DIR libavcodec/avcodec.h REQUIRED)
    find_library(AVCODEC_LIBRARY avcodec REQUIRED)
    find_library(AVFORMAT_LIBRARY avformat REQUIRED)
    find_library(AVUTIL_LIBRARY avutil REQUIRED)
    find_library(SWSCALE_LIBRARY swscale REQUIRED)
    add_library(FFmpeg::FFmpeg INTERFACE IMPORTED)
    set_property(TARGET FFmpeg::FFmpeg PROPERTY INTERFACE_INCLUDE_DIRECTORIES "${FFMPEG_INCLUDE_DIR}")
    set_property(TARGET FFmpeg::FFmpeg PROPERTY INTERFACE_LINK_LIBRARIES
        "${AVCODEC_LIBRARY};${AVFORMAT_LIBRARY};${AVUTIL_LIBRARY};${SWSCALE_LIBRARY}")
endif()

find_package(SDL2 QUIET CONFIG)
if(TARGET SDL2::SDL2)
    set(REMOTE_DESKTOP_SDL_TARGET SDL2::SDL2)
elseif(SDL2_FOUND AND SDL2_LIBRARIES)
    add_library(RemoteDesktopSDL2 INTERFACE)
    target_include_directories(RemoteDesktopSDL2 INTERFACE ${SDL2_INCLUDE_DIRS})
    target_link_libraries(RemoteDesktopSDL2 INTERFACE ${SDL2_LIBRARIES})
    set(REMOTE_DESKTOP_SDL_TARGET RemoteDesktopSDL2)
else()
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(SDL2_PC QUIET IMPORTED_TARGET sdl2)
    endif()
    if(TARGET PkgConfig::SDL2_PC)
        set(REMOTE_DESKTOP_SDL_TARGET PkgConfig::SDL2_PC)
    else()
        find_path(SDL2_INCLUDE_DIR NAMES SDL.h PATH_SUFFIXES SDL2)
        find_library(SDL2_LIBRARY NAMES SDL2)
        if(SDL2_INCLUDE_DIR AND SDL2_LIBRARY)
            add_library(RemoteDesktopSDL2 UNKNOWN IMPORTED)
            set_target_properties(RemoteDesktopSDL2 PROPERTIES
                IMPORTED_LOCATION "${SDL2_LIBRARY}"
                INTERFACE_INCLUDE_DIRECTORIES "${SDL2_INCLUDE_DIR}")
            set(REMOTE_DESKTOP_SDL_TARGET RemoteDesktopSDL2)
        endif()
    endif()
endif()

if(NOT REMOTE_DESKTOP_SDL_TARGET)
    message(FATAL_ERROR
        "SDL2 development files were not found. Install libsdl2-dev on Linux, "
        "or install the SDL2 MinGW development package and set SDL2_DIR/SDL2 paths on Windows.")
endif()

if(TARGET SDL2::SDL2main)
    set(REMOTE_DESKTOP_SDL_MAIN_TARGET SDL2::SDL2main)
elseif(WIN32)
    find_library(SDL2MAIN_LIBRARY NAMES SDL2main)
    if(NOT SDL2MAIN_LIBRARY)
        message(FATAL_ERROR "SDL2main was not found. Install the SDL2 MinGW development package.")
    endif()
    set(REMOTE_DESKTOP_SDL_MAIN_TARGET ${SDL2MAIN_LIBRARY})
endif()

if(REMOTE_DESKTOP_SDL_MAIN_TARGET)
    target_link_libraries(RemoteDesktopCLI PRIVATE
        ${REMOTE_DESKTOP_SDL_MAIN_TARGET} ${REMOTE_DESKTOP_SDL_TARGET})
else()
    target_link_libraries(RemoteDesktopCLI PRIVATE ${REMOTE_DESKTOP_SDL_TARGET})
endif()

# Include directories
target_include_directories(RemoteDesktopCLI PRIVATE include third_party/kcp)
target_link_libraries(RemoteDesktopCLI PRIVATE CURL::libcurl)
if(TARGET PkgConfig::FFMPEG)
    target_link_libraries(RemoteDesktopCLI PRIVATE PkgConfig::FFMPEG)
else()
    target_link_libraries(RemoteDesktopCLI PRIVATE FFmpeg::FFmpeg)
endif()

# Link platform graphics and networking libraries.
if(WIN32)
    target_link_libraries(RemoteDesktopCLI PRIVATE ws2_32 d3d11 dxgi)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(X11 REQUIRED)
    find_library(XTST_LIBRARY NAMES Xtst)
    if(NOT XTST_LIBRARY)
        message(FATAL_ERROR "The XTest library (Xtst) was not found. Install libxtst-dev.")
    endif()
    target_include_directories(RemoteDesktopCLI PRIVATE ${X11_INCLUDE_DIR})
    target_link_libraries(RemoteDesktopCLI PRIVATE ${X11_LIBRARIES} ${XTST_LIBRARY})
else()
    message(FATAL_ERROR "RemoteDesktopCLI supports Windows and Linux only.")
endif()

# Set output directory
set_target_properties(RemoteDesktopCLI PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
)