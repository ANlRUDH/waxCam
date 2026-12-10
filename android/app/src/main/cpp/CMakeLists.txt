cmake_minimum_required(VERSION 3.22.1)
project(waxcam_native LANGUAGES CXX)

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../../.." ABSOLUTE)

add_library(waxcam SHARED
    waxcam_jni.cpp
    "${REPO_ROOT}/core/camera_client.cpp"
)

target_include_directories(waxcam PRIVATE
    "${REPO_ROOT}/core"
)

target_compile_options(waxcam PRIVATE
    -std=c++20
    -O2
    -Wall
    -Wextra
)

# Google Play 16 KB ELF page alignment requirement (Android 15+)
target_link_options(waxcam PRIVATE "-Wl,-z,max-page-size=16384")

find_library(log-lib log)
target_link_libraries(waxcam PRIVATE ${log-lib})
