cmake_minimum_required(VERSION 3.22.1)
project(osuvkb LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(osuvkb SHARED
    transport.cpp
    jni_bridge.cpp
)

target_compile_options(osuvkb PRIVATE -O3 -Wall -Wextra)

find_library(log-lib log)
target_link_libraries(osuvkb ${log-lib})

add_executable(osuvkb_hid_helper
    hid_helper.cpp
)
set_target_properties(osuvkb_hid_helper PROPERTIES
    PREFIX ""
    OUTPUT_NAME "libosuvkb_hid_helper"
    SUFFIX ".so"
)
target_compile_options(osuvkb_hid_helper PRIVATE -O3 -Wall -Wextra -fPIE)
target_link_options(osuvkb_hid_helper PRIVATE -pie)
