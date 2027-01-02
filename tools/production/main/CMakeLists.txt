# The sketch directory is a component. Every .cpp/.c in it is compiled, and the
# .ino is compiled as C++ with the Arduino headers.
file(GLOB_RECURSE app_sources "*.cpp" "*.c")
idf_component_register(SRCS ${app_sources} ${CMAKE_CURRENT_LIST_DIR}/../sketch.ino.cpp
                       INCLUDE_DIRS "."
                       REQUIRES arduino-esp32 nvs_flash)
