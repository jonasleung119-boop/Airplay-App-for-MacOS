cmake_minimum_required(VERSION 3.16)
project(airplay_bridge LANGUAGES C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(UX_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../Sources/CUxPlay/src")
file(GLOB UX_MDNSD_SRCS "${UX_SRC_DIR}/mdnsd/*.c")

add_executable(airplay-bridge
    airplay_bridge.c
    ${UX_MDNSD_SRCS}
    "${UX_SRC_DIR}/compat.c"
    "${UX_SRC_DIR}/netutils.c"
    "${UX_SRC_DIR}/utils.c"
)

target_include_directories(airplay-bridge PRIVATE
    "${UX_SRC_DIR}"
    "${UX_SRC_DIR}/mdnsd"
)

target_link_libraries(airplay-bridge PRIVATE pthread)
if(WIN32)
    target_compile_definitions(airplay-bridge PRIVATE WIN32 _WIN32 WIN32_LEAN_AND_MEAN)
    target_link_libraries(airplay-bridge PRIVATE ws2_32 iphlpapi)
endif()
