# 고니봇 1차 펌웨어 (Waveshare ESP32-S3-Touch-AMOLED-2.16)
cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# 앱 메타데이터 버전(esp_app_desc)도 VERSION 파일을 따른다.
file(READ "${CMAKE_CURRENT_LIST_DIR}/VERSION" GONIBOT_VER_RAW)
string(STRIP "${GONIBOT_VER_RAW}" GONIBOT_VER)
set(PROJECT_VER "${GONIBOT_VER}")

# Waveshare 예제와 동일하게 -Wno-format (LVGL/드라이버 헤더 경고 억제)
add_compile_options(-Wno-format)

project(gonibot)
