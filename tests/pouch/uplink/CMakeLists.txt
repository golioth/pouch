# PDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(uplink_test)

target_sources_ifdef(CONFIG_POUCH_ENCRYPTION_MOCK app PRIVATE
  src/events.c
  src/uplink.c
)

target_sources_ifdef(CONFIG_POUCH_ENCRYPTION_SAEAD app PRIVATE
  src/saead.c
)

add_subdirectory(../common common)
