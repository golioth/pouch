# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(http_transport_test)

# src/main.c includes the HTTP transport source to reach its static
# functions, and src/stubs.c replaces the pouch core. The POUCH Kconfig
# tree is not enabled; the settings the transport expects are -D macros.
set(HTTP_TRANSPORT_DIR ${ZEPHYR_POUCH_MODULE_DIR}/port/zephyr/transport/http)

target_sources(app PRIVATE
  src/main.c
  src/stubs.c
)

target_include_directories(app PRIVATE
  include
  ${ZEPHYR_POUCH_MODULE_DIR}/include
  ${ZEPHYR_POUCH_MODULE_DIR}/port/include
  ${ZEPHYR_POUCH_MODULE_DIR}/port/zephyr/include
  ${HTTP_TRANSPORT_DIR}
)

target_compile_definitions(app PRIVATE
  CONFIG_POUCH_HTTP_GW_URI="localhost"
  CONFIG_POUCH_HTTP_GW_PORT="443"
  CONFIG_POUCH_HTTP_TIMEOUT_S=5
  CONFIG_POUCH_HTTP_RCV_BUF_SIZE=256
  CONFIG_POUCH_HTTP_SCRATCH_BUF_SIZE=64
  CONFIG_POUCH_HTTP_SERVER_CRT_MAX_SIZE=64
)
