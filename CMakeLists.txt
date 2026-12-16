# 고니봇 1차 펌웨어 (Waveshare ESP32-S3-Touch-AMOLED-2.16)
cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# Waveshare 예제와 동일하게 -Wno-format (LVGL/드라이버 헤더 경고 억제)
add_compile_options(-Wno-format)

project(gonibot)
