cmake_minimum_required(VERSION 3.16)

project(lmdb LANGUAGES C)

find_package(Threads REQUIRED)

# LMDB 0.9.90, copied from https://github.com/LMDB/lmdb (libraries/liblmdb).
add_library(lmdb STATIC mdb.c midl.c)
target_include_directories(lmdb PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(lmdb PRIVATE _GNU_SOURCE)
target_link_libraries(lmdb PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
