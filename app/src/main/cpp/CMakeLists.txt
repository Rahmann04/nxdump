cmake_minimum_required(VERSION 3.22.1)
project(nxdump_cpk LANGUAGES CXX)

add_library(nxdump_cpk SHARED
    cpk_jni.cpp
    cpk/cpk.cpp
    cpk/utf.cpp
    cpk/crilayla.cpp
)

target_compile_features(nxdump_cpk PRIVATE cxx_std_17)
target_compile_options(nxdump_cpk PRIVATE
    -fexceptions
    -frtti
    -Wall
    -Wextra
)

# Keep the native CPK implementation small in release APKs.
# JNI entry points remain exported through JNIEXPORT visibility attributes.
if(CMAKE_BUILD_TYPE STREQUAL "Release" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(nxdump_cpk PRIVATE
        -Oz
        -ffunction-sections
        -fdata-sections
        -fvisibility=hidden
    )
    target_link_options(nxdump_cpk PRIVATE
        -Wl,--gc-sections
        -Wl,--strip-all
    )
endif()

target_link_libraries(nxdump_cpk PRIVATE log)
