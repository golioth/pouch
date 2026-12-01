# Copyright (c) 2026 Golioth, Inc.
# SPDX-License-Identifier: Apache-2.0

file(GLOB TEST_SRCS "*.c")

idf_component_register(SRCS
                        ${TEST_SRCS}
                       PRIV_REQUIRES
                        esp_http_client
                        mbedtls
                        pouch
                        unity
                       LDFRAGMENTS
                        ${CMAKE_CURRENT_LIST_DIR}/test_iterable_section.lf
                       WHOLE_ARCHIVE)

target_include_directories(${COMPONENT_LIB} PRIVATE
                           ${CMAKE_CURRENT_LIST_DIR}/../../../../port/esp_idf/transport/http)
