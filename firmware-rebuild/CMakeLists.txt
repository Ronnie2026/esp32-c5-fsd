cmake_minimum_required(VERSION 3.16)
set(IDF_TARGET esp32p4 CACHE STRING "ESP-IDF target")
set(PROJECT_VER "0.50.0")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(p4_status_rebuild)

idf_component_get_property(freertos_library freertos COMPONENT_LIB)
target_compile_options(${freertos_library} PRIVATE
    "$<$<COMPILE_LANGUAGE:C>:SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/main/task_name_trace.h\">")
