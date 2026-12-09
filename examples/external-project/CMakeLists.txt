cmake_minimum_required(VERSION 3.11)
project(my_service C)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Locate an installed csilk installation.
# Options:
#   1. System install: find_package(csilk REQUIRED)
#   2. Custom prefix:  find_package(csilk REQUIRED PATHS /opt/csilk)
#   3. Build tree:     -Dcsilk_DIR=/path/to/build
find_package(csilk REQUIRED)

add_executable(my_service main.c)

# Link only the layers you need. Available targets include:
#   csilk::base, csilk::runtime, csilk::http, csilk::app
#   csilk::db, csilk::mq, csilk::observability, csilk::middleware, csilk::openapi
target_link_libraries(my_service PRIVATE csilk::http csilk::tls)
