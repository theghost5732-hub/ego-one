# CMakeLists.txt — a template for the ESP-IDF build of the shipping firmware.
#
# This directory is NOT built by CI (there is no ESP-IDF toolchain there and the
# Arduino core cannot apply these settings). Copy tools/production/ into a build
# tree, drop the sketch into main/, and build with `idf.py build`. See
# docs/production-hardening.md.
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(ego_one)
