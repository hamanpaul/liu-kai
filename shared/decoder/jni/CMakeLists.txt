cmake_minimum_required(VERSION 3.22)
project(liukai_decoder LANGUAGES CXX)
add_library(liukai_decoder SHARED decoder.cpp)
target_compile_features(liukai_decoder PRIVATE cxx_std_17)
target_compile_options(liukai_decoder PRIVATE -Wall -Wextra -Werror)
if(ANDROID)
    # The JNI adapter uses checked allocations and Index::parse. It reports
    # errors through Java, without linking a C++ exception runtime per ABI.
    target_compile_options(liukai_decoder PRIVATE -fno-exceptions)
    set(exports "${CMAKE_CURRENT_SOURCE_DIR}/exports.map")
    target_link_options(liukai_decoder PRIVATE "-Wl,--version-script=${exports}" "-Wl,--gc-sections")
    set_property(TARGET liukai_decoder APPEND PROPERTY LINK_DEPENDS "${exports}")
endif()
