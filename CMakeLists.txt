cmake_minimum_required(VERSION 3.20)
project(onetwoswitch_recomp LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# TODO: aktifkan setelah runtime mulai dibuat
# find_package(SDL2 REQUIRED)

# Kode hasil lifting (opsional, hanya ada jika sudah di-generate)
file(GLOB GENERATED_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/generated/*.cpp)

# TODO: tambahkan target runtime dan executable
# add_executable(onetwoswitch runtime/main.cpp ${GENERATED_SOURCES})
# target_link_libraries(onetwoswitch PRIVATE SDL2::SDL2)
