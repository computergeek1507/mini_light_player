cmake_minimum_required(VERSION 3.20.4)

project(mini_light_player VERSION 0.0.1 LANGUAGES CXX)

set(CMAKE_INCLUDE_CURRENT_DIR ON)

# Off by default: a headless box (e.g. a Pi run under systemd) has no use for
# a terminal dashboard, and FTXUI needs a real attached console/terminal to
# do anything useful, unlike every other dependency this project pulls in.
option(MINIPLAYER_ENABLE_TUI "Build with an optional FTXUI terminal dashboard (--tui)" OFF)

add_compile_definitions(NO_ZLIB)

include(FetchContent)

#set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

configure_file(src/config.h.in ${CMAKE_CURRENT_SOURCE_DIR}/src/config.h)

file( GLOB_RECURSE BASE_SRC src/*cpp src/*h)

add_executable(${PROJECT_NAME} ${BASE_SRC} )

# The web interface is compiled into the binary, so there is only ever one file
# to copy around and it works on a show network with no internet access.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/web/index.html)
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/web/index.html WEB_INDEX_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," WEB_INDEX_BYTES "${WEB_INDEX_HEX}")
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/WebIndex.h CONTENT
"#pragma once
// Generated from web/index.html by CMake.
inline constexpr unsigned char kWebIndex[] = { @WEB_INDEX_BYTES@ };
" @ONLY)
target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)

# Makes narrow strings UTF-8 on Windows as they are everywhere else, so file
# names with accents survive the trip through JSON and the browser.
if(MSVC)
  target_sources(${PROJECT_NAME} PRIVATE packaging/windows/utf8.manifest)
elseif(MINGW)
  target_sources(${PROJECT_NAME} PRIVATE packaging/windows/utf8.rc)
endif()

# add dependencies
include(cmake/CPM.cmake)

find_package(Threads REQUIRED)

CPMAddPackage("gh:nlohmann/json@3.10.5")
# 1.11.0 bundles fmt 9.1.0, which does not compile on gcc 13 (fmt dropped a
# transitive <cstdint>). 1.15.x bundles fmt 11 and builds on current toolchains.
CPMAddPackage("gh:gabime/spdlog@1.15.3")
CPMAddPackage("gh:chriskohlhoff/asio#asio-1-28-0@1.28.0")
CPMAddPackage("gh:leethomason/tinyxml2#e05956094c27117f989d22f25b75633123d72a83")
# Pin a tag: tracking master silently changed the socket API mid-project.
CPMAddPackage("gh:andreacasalino/Minimal-Socket#v.3.1")

# Header only. Its own CMakeLists goes looking for OpenSSL and friends, none of
# which are wanted here.
CPMAddPackage(NAME httplib GITHUB_REPOSITORY yhirose/cpp-httplib GIT_TAG v0.72.0 DOWNLOAD_ONLY YES)
target_include_directories(${PROJECT_NAME} SYSTEM PRIVATE ${httplib_SOURCE_DIR})

# The AAC decoder for the sound of mp4 files. GPL 2 or later, like this project.
CPMAddPackage(NAME faad2 GITHUB_REPOSITORY knik0/faad2 GIT_TAG 2.11.3 EXCLUDE_FROM_ALL YES)
target_link_libraries(${PROJECT_NAME} PRIVATE faad)

# TLS for the Remote Falcon client, compiled in so there is no OpenSSL to
# install or to ship.
CPMAddPackage(
  NAME mbedtls
  GITHUB_REPOSITORY Mbed-TLS/mbedtls
  GIT_TAG v3.6.8
  OPTIONS "ENABLE_PROGRAMS OFF" "ENABLE_TESTING OFF" "GEN_FILES OFF" "MBEDTLS_FATAL_WARNINGS OFF"
          "DISABLE_PACKAGE_CONFIG_AND_INSTALL ON")
target_link_libraries(${PROJECT_NAME} PRIVATE mbedtls mbedx509 mbedcrypto)
target_compile_definitions(${PROJECT_NAME} PRIVATE CPPHTTPLIB_MBEDTLS_SUPPORT
  # Its thread support does not cover Windows. RemoteFalcon, the only user,
  # makes one call at a time instead.
  CPPHTTPLIB_MBEDTLS_SINGLE_THREADED)

if(MINIPLAYER_ENABLE_TUI)
  CPMAddPackage("gh:ArthurSonzogni/FTXUI@7.0.1")
endif()

cpmaddpackage(
  NAME
  zstd
  GITHUB_REPOSITORY
  facebook/zstd
  VERSION
  1.5.2
  SOURCE_SUBDIR
  build/cmake
  OPTIONS
  "ZSTD_LEGACY_SUPPORT OFF")

cpmaddpackage(NAME zlib VERSION 1.2.12.2 GITHUB_REPOSITORY horta/zlib)

if(zstd_ADDED)
  if(NOT TARGET ZSTD::zstd)
    add_library(ZSTD::zstd ALIAS libzstd_static)
    set_target_properties(
      libzstd_static PROPERTIES INTERFACE_INCLUDE_DIRECTORIES
                                "$<BUILD_INTERFACE:${zstd_SOURCE_DIR}/lib>")
  endif()
endif()

if(asio_ADDED)
    message(STATUS "asio ADDED")
  add_library(asio INTERFACE)

  target_include_directories(asio SYSTEM INTERFACE ${asio_SOURCE_DIR}/asio/include)

  target_compile_definitions(asio INTERFACE ASIO_STANDALONE ASIO_NO_DEPRECATED)

  target_link_libraries(asio INTERFACE Threads::Threads)

  if(WIN32)
    # macro see @ https://stackoverflow.com/a/40217291/1746503
    macro(get_win32_winnt version)
      if(CMAKE_SYSTEM_VERSION)
        set(ver ${CMAKE_SYSTEM_VERSION})
        string(REGEX MATCH "^([0-9]+).([0-9])" ver ${ver})
        string(REGEX MATCH "^([0-9]+)" verMajor ${ver})
        # Check for Windows 10, b/c we'll need to convert to hex 'A'.
        if("${verMajor}" MATCHES "10")
          set(verMajor "A")
          string(REGEX REPLACE "^([0-9]+)" ${verMajor} ver ${ver})
        endif("${verMajor}" MATCHES "10")
        # Remove all remaining '.' characters.
        string(REPLACE "." "" ver ${ver})
        # Prepend each digit with a zero.
        string(REGEX REPLACE "([0-9A-Z])" "0\\1" ver ${ver})
        set(${version} "0x${ver}")
      endif()
    endmacro()

    if(NOT DEFINED _WIN32_WINNT)
      get_win32_winnt(ver)
      set(_WIN32_WINNT ${ver})
    endif()

    message(STATUS "Set _WIN32_WINNET=${_WIN32_WINNT}")

    target_compile_definitions(asio INTERFACE _WIN32_WINNT=${_WIN32_WINNT} WIN32_LEAN_AND_MEAN)
  endif()
endif()

target_link_libraries(${PROJECT_NAME} PRIVATE spdlog nlohmann_json::nlohmann_json asio tinyxml2::tinyxml2 MinimalSocket Threads::Threads)

# miniaudio dlopen()s ALSA/PulseAudio at runtime, so no audio dev packages are
# needed to build, but it does need libdl and libm.
if(UNIX AND NOT APPLE)
  target_link_libraries(${PROJECT_NAME} PRIVATE ${CMAKE_DL_LIBS} m)
endif()

if(WIN32)
  target_link_libraries(${PROJECT_NAME} PRIVATE ws2_32 crypt32 bcrypt iphlpapi)
  # Empty, to match the plain #define in the sources that have their own.
  target_compile_definitions(${PROJECT_NAME} PRIVATE NOMINMAX=)
endif()

target_link_libraries(${PROJECT_NAME} PUBLIC ZLIB::zlibstatic)
target_link_libraries(${PROJECT_NAME} PUBLIC ZSTD::zstd)

if(MINIPLAYER_ENABLE_TUI)
  target_link_libraries(${PROJECT_NAME} PRIVATE ftxui::screen ftxui::dom ftxui::component)
  target_compile_definitions(${PROJECT_NAME} PRIVATE MINIPLAYER_ENABLE_TUI)
endif()

set_target_properties(${PROJECT_NAME} PROPERTIES
    MACOSX_BUNDLE_GUI_IDENTIFIER my.example.com
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}
    MACOSX_BUNDLE TRUE
)



if(WIN32)
  set_property(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT ${PROJECT_NAME})
endif()

source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR} FILES ${BASE_SRC})

