cmake_minimum_required(VERSION 3.21)
project(LightQSV VERSION 1.1.1 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets Sql Svg Concurrent)
# Qt 6.7 MinGW moc and rcc need relative arguments on some Windows code pages.
file(RELATIVE_PATH FROM_BUILD "${CMAKE_BINARY_DIR}" "${CMAKE_SOURCE_DIR}")
add_custom_command(OUTPUT moc_job.cpp COMMAND Qt6::moc -o moc_job.cpp "${FROM_BUILD}/src/job.h" DEPENDS src/job.h VERBATIM)
add_custom_command(OUTPUT qrc_assets.cpp COMMAND Qt6::rcc -o qrc_assets.cpp "${FROM_BUILD}/assets/assets.qrc"
 DEPENDS assets/assets.qrc assets/logo.svg assets/landscape.svg assets/down.svg assets/check.svg VERBATIM)
add_executable(LightQSV WIN32
 src/main.cpp src/app.h src/app.cpp src/queue.cpp src/settings.cpp src/visual.cpp src/model.cpp
 src/job.cpp src/job.h src/flv_timing.h src/timestamp_repair.h src/staging.cpp src/staging.h engine/qsv.cpp qrc_assets.cpp moc_job.cpp assets/app.rc)
target_include_directories(LightQSV PRIVATE src engine assets .)
target_link_libraries(LightQSV PRIVATE Qt6::Widgets Qt6::Sql Qt6::Svg Qt6::Concurrent ole32 uuid z)
target_precompile_headers(LightQSV PRIVATE <QtWidgets> <QtSql>)
target_compile_definitions(LightQSV PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MINGW)
 target_link_options(LightQSV PRIVATE -s)
endif()
if(MSVC)
 target_compile_options(LightQSV PRIVATE /utf-8)
endif()

# Build these only for release verification. The test executables and their
# generated media must never be included in the portable distribution.
add_executable(AudioLayoutCheck EXCLUDE_FROM_ALL tests/audio_layout.cpp)
target_link_libraries(AudioLayoutCheck PRIVATE Qt6::Core z)
add_executable(FlvReleaseCheck EXCLUDE_FROM_ALL tests/flv_release.cpp)
target_link_libraries(FlvReleaseCheck PRIVATE Qt6::Core)
add_executable(TimestampCheck EXCLUDE_FROM_ALL tests/timestamp_test.cpp)
target_include_directories(TimestampCheck PRIVATE src)
target_link_libraries(TimestampCheck PRIVATE Qt6::Core)
foreach(check IN ITEMS AudioLayoutCheck FlvReleaseCheck TimestampCheck)
 target_compile_definitions(${check} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
 if(MSVC)
  target_compile_options(${check} PRIVATE /utf-8)
 endif()
endforeach()
