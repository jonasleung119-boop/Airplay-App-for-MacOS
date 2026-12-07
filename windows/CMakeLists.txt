cmake_minimum_required(VERSION 3.16)
project(AirPlayTabWindows LANGUAGES C CXX)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
set(OPENSSL_USE_STATIC_LIBS TRUE)
find_package(OpenSSL REQUIRED)

pkg_search_module(PLIST REQUIRED libplist-2.0)
pkg_check_modules(FDK_AAC fdk-aac)

set(UX_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../Sources/CUxPlay/src")
set(UX_INC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../Sources/CUxPlay/include")

file(GLOB UX_ROOT_SRCS "${UX_SRC_DIR}/*.c")
file(GLOB UX_PLAYFAIR_SRCS "${UX_SRC_DIR}/playfair/*.c")
file(GLOB UX_FAIRPLAY_V2_SRCS "${UX_SRC_DIR}/fairplay_v2/*.c")
file(GLOB UX_LLHTTP_SRCS "${UX_SRC_DIR}/llhttp/*.c")
file(GLOB UX_MDNSD_SRCS "${UX_SRC_DIR}/mdnsd/*.c")

add_library(uxplay_core STATIC
    ${UX_ROOT_SRCS}
    ${UX_PLAYFAIR_SRCS}
    ${UX_FAIRPLAY_V2_SRCS}
    ${UX_LLHTTP_SRCS}
    ${UX_MDNSD_SRCS}
)

target_include_directories(uxplay_core PUBLIC
    "${UX_INC_DIR}"
    "${UX_SRC_DIR}"
    "${UX_SRC_DIR}/playfair"
    "${UX_SRC_DIR}/fairplay_v2"
    "${UX_SRC_DIR}/llhttp"
    "${UX_SRC_DIR}/mdnsd"
    ${PLIST_INCLUDE_DIRS}
    ${OPENSSL_INCLUDE_DIR}
)

target_compile_definitions(uxplay_core PUBLIC
    WIN32
    _WIN32
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    NOHOLD
    PLIST_210
    PLIST_230
    LIBPLIST_STATIC
    OPENSSL_API_COMPAT=0x10101000L
    STANDALONE
)

# Prefer static archives on MinGW UCRT64 so AirPlayTab.exe has zero external DLL dependencies.
find_library(LIBPLIST_STATIC NAMES libplist-2.0.a HINTS ${PLIST_LIBRARY_DIRS})
find_library(LIBCRYPTO_STATIC NAMES libcrypto.a HINTS ${OPENSSL_LIBRARIES})
find_library(LIBPTHREAD_STATIC NAMES libwinpthread.a libpthread.a)

if(LIBPLIST_STATIC)
    set(PLIST_LINK_TARGET "${LIBPLIST_STATIC}")
else()
    set(PLIST_LINK_TARGET ${PLIST_LIBRARIES})
endif()

if(LIBCRYPTO_STATIC)
    set(CRYPTO_LINK_TARGET "${LIBCRYPTO_STATIC}")
else()
    set(CRYPTO_LINK_TARGET OpenSSL::Crypto)
endif()

if(LIBPTHREAD_STATIC)
    set(PTHREAD_LINK_TARGET "${LIBPTHREAD_STATIC}")
else()
    set(PTHREAD_LINK_TARGET pthread)
endif()

target_link_libraries(uxplay_core PUBLIC
    ${CRYPTO_LINK_TARGET}
    ${PLIST_LINK_TARGET}
    ${PTHREAD_LINK_TARGET}
    ws2_32
    iphlpapi
    bcrypt
    crypt32
    user32
)

set(WIN_APP_SRCS
    src/main.cpp
    src/win_video.cpp
    src/win_audio.cpp
    src/win_bridge_client.cpp
    src/AirPlayTab.rc
)

add_executable(AirPlayTab WIN32 ${WIN_APP_SRCS})

target_include_directories(AirPlayTab PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${UX_INC_DIR}"
)

target_compile_definitions(AirPlayTab PRIVATE
    WIN32
    _WIN32
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
)

if(FDK_AAC_FOUND)
    find_library(LIBFDK_AAC_STATIC NAMES libfdk-aac.a HINTS ${FDK_AAC_LIBRARY_DIRS})
    target_compile_definitions(AirPlayTab PRIVATE HAVE_FDK_AAC=1)
    target_include_directories(AirPlayTab PRIVATE ${FDK_AAC_INCLUDE_DIRS})
    if(LIBFDK_AAC_STATIC)
        target_link_libraries(AirPlayTab PRIVATE "${LIBFDK_AAC_STATIC}")
    else()
        target_link_libraries(AirPlayTab PRIVATE ${FDK_AAC_LIBRARIES})
    endif()
endif()

target_link_libraries(AirPlayTab PRIVATE
    uxplay_core
    d3d11
    dxgi
    d3dcompiler
    mfplat
    mfuuid
    mfreadwrite
    ole32
    oleaut32
    comctl32
    gdi32
    user32
    shell32
    dwmapi
    avrt
    mmdevapi
)

if(MINGW)
    target_link_options(AirPlayTab PRIVATE
        -municode
        -static
        -static-libgcc
        -static-libstdc++
    )
endif()

# Also build portable CLI bridge tool (for remote / cross-network relay)
add_executable(airplay-bridge
    ../bridge/airplay_bridge.c
    ${UX_MDNSD_SRCS}
    "${UX_SRC_DIR}/compat.c"
    "${UX_SRC_DIR}/netutils.c"
    "${UX_SRC_DIR}/utils.c"
)

target_include_directories(airplay-bridge PRIVATE
    "${UX_SRC_DIR}"
    "${UX_SRC_DIR}/mdnsd"
)

target_compile_definitions(airplay-bridge PRIVATE
    WIN32
    _WIN32
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

target_link_libraries(airplay-bridge PRIVATE
    ${PTHREAD_LINK_TARGET}
    ws2_32
    iphlpapi
)

if(MINGW)
    target_link_options(airplay-bridge PRIVATE
        -static
        -static-libgcc
    )
endif()
