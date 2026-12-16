cmake_minimum_required(VERSION 3.20)
project(Bunbunmaru LANGUAGES C CXX)
include(FetchContent)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(MBEDTLS_USER_CONFIG_FILE "${CMAKE_CURRENT_SOURCE_DIR}/tls_config.h" CACHE STRING "" FORCE)
set(BUNBUNMARU_TLS_ARCHIVE "https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.8/mbedtls-3.6.8.tar.bz2"
    CACHE STRING "Pinned Mbed TLS source URL or local archive")
FetchContent_Declare(bun_tls URL "${BUNBUNMARU_TLS_ARCHIVE}"
    URL_HASH SHA256=bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b)
FetchContent_MakeAvailable(bun_tls)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_custom_command(OUTPUT roots.hpp
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/roots.py" "${CMAKE_CURRENT_BINARY_DIR}/roots.hpp"
    DEPENDS roots.py VERBATIM)
add_custom_command(OUTPUT game.hpp
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/configure.py"
        "${CMAKE_SOURCE_DIR}/updates.json" "${CMAKE_CURRENT_BINARY_DIR}/game.hpp"
        "$<IF:$<BOOL:${BUNBUNMARU_EMBEDDED}>,true,false>"
    DEPENDS configure.py labels.png "${CMAKE_SOURCE_DIR}/updates.json" VERBATIM)
add_library(bunbunmaru STATIC updater.cpp network.cpp transaction.cpp roots.hpp game.hpp)
target_include_directories(bunbunmaru PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_include_directories(bunbunmaru PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(bunbunmaru PUBLIC cxx_std_20)
target_link_libraries(bunbunmaru PRIVATE mbedtls citro2d citro3d z ctru)
target_include_directories(bunbunmaru PRIVATE "$ENV{DEVKITPRO}/portlibs/3ds/include")
