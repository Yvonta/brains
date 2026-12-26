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
find_library(CURL_LIBRARY NAMES curl REQUIRED)
find_path(CJSON_INCLUDE_DIR NAMES cjson/cJSON.h REQUIRED)
# Step 3: the clone's memory lives in its own MariaDB
# (libmariadb client) and is encrypted with OpenSSL's EVP
# AES-256-GCM (libcrypto).
find_library(MARIADB_LIBRARY NAMES mariadb mariadbclient REQUIRED)
find_path(MARIADB_INCLUDE_DIR NAMES mysql.h
  PATHS /usr/include/mariadb /usr/local/include/mariadb /usr/include/mysql /usr/include)
find_library(SSL_LIB NAMES ssl REQUIRED)
find_library(CRYPTO_LIB NAMES crypto REQUIRED)
find_library(NGHTTP2_LIB NAMES nghttp2)

add_executable(brains
  src/main.c
  src/brain.c
  src/axonclient.c
  src/buspackage.c
  src/config.c
  src/cortex.c
  src/yvontaapi.c
  src/memory.c
  src/metering.c
  src/emotion.c
  src/body.c
  src/goals.c
  src/self.c
  src/biography.c
  src/think.c
  src/worldmodel.c
  src/floor.c
  src/schedule.c
  src/commons.c
  src/linkedlist.c
  src/log.c
)

target_include_directories(brains PRIVATE src ${CJSON_INCLUDE_DIR} ${MARIADB_INCLUDE_DIR})
target_compile_options(brains PRIVATE -Wall -Wextra)
target_link_libraries(brains PRIVATE
  Threads::Threads
  ${WEBSOCKETS_LIBRARY}
  ${CJSON_LIBRARY}
  ${CURL_LIBRARY}
  ${MARIADB_LIBRARY}
  ${SSL_LIB} ${CRYPTO_LIB}
  m
  z
)
# nghttp2 only when found: a NOTFOUND variable on the link
# line is a hard CMake error on machines without the
# nghttp2 dev library (adaptation of Dirk's fix, 2026-12-26).
if(NGHTTP2_LIB)
  target_link_libraries(brains PRIVATE ${NGHTTP2_LIB})
endif()

if(BRAINS_ASAN)
  target_compile_options(brains PRIVATE -fsanitize=address,undefined -g)
  target_link_options(brains PRIVATE -fsanitize=address,undefined)
endif()

install(TARGETS brains RUNTIME DESTINATION bin)
