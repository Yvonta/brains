cmake_minimum_required(VERSION 3.16)
project(brains C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(BRAINS_ASAN "Build with AddressSanitizer/UBSan" OFF)

find_package(Threads REQUIRED)

find_library(WEBSOCKETS_LIBRARY NAMES websockets REQUIRED)
find_library(CJSON_LIBRARY NAMES cjson REQUIRED)
find_path(CJSON_INCLUDE_DIR NAMES cjson/cJSON.h REQUIRED)

add_executable(brains
  src/main.c
  src/brain.c
  src/axonclient.c
  src/buspackage.c
  src/config.c
  src/commons.c
  src/linkedlist.c
  src/log.c
)

target_include_directories(brains PRIVATE src ${CJSON_INCLUDE_DIR})
target_compile_options(brains PRIVATE -Wall -Wextra)
target_link_libraries(brains PRIVATE
  Threads::Threads
  ${WEBSOCKETS_LIBRARY}
  ${CJSON_LIBRARY}
  m
)

if(BRAINS_ASAN)
  target_compile_options(brains PRIVATE -fsanitize=address,undefined -g)
  target_link_options(brains PRIVATE -fsanitize=address,undefined)
endif()

install(TARGETS brains RUNTIME DESTINATION bin)
