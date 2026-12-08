cmake_minimum_required(VERSION 3.16)
project(csilk_db_drivers VERSION 2.0.0 LANGUAGES C)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(CSILK_BUILD_SHARED "Build shared csilk_db_drivers library" OFF)
option(CSILK_BUILD_TESTS "Build csilk_db_drivers unit tests" ON)

find_package(csilk 2.0.0 REQUIRED)
if(NOT TARGET csilk::db)
  message(FATAL_ERROR "csilk_db_drivers requires csilk built with -DCSILK_ENABLE_DB=ON (or -DCSILK_BUILD_STABLE=ON)")
endif()

set(CSILK_DB_DRV_SOURCES src/db_drivers_init.c)
set(CSILK_DB_DRV_DEFS "")
set(CSILK_DB_DRV_INC "")
set(CSILK_DB_DRV_LIBS "")

# ── MySQL (libmysqlclient / mariadb) ─────────────────────────────────────
find_library(MYSQL_LIB NAMES mysqlclient libmysqlclient)
find_path(MYSQL_INCLUDE_DIR mysql.h PATHS /usr/include/mysql /usr/local/include/mysql)
if(MYSQL_LIB AND MYSQL_INCLUDE_DIR)
  message(STATUS "csilk_db_drivers: enabling MySQL driver (${MYSQL_LIB})")
  list(APPEND CSILK_DB_DRV_SOURCES src/mysql.c src/mysql_async.c)
  list(APPEND CSILK_DB_DRV_DEFS HAS_MYSQL=1)
  list(APPEND CSILK_DB_DRV_INC "${MYSQL_INCLUDE_DIR}")
  list(APPEND CSILK_DB_DRV_LIBS "${MYSQL_LIB}")
else()
  message(STATUS "csilk_db_drivers: libmysqlclient not found — MySQL driver disabled")
endif()

# ── Redis (hiredis) ──────────────────────────────────────────────────────
find_library(HIREDIS_LIB NAMES hiredis)
find_path(HIREDIS_INCLUDE_DIR hiredis/hiredis.h PATHS /usr/include /usr/local/include)
if(HIREDIS_LIB AND HIREDIS_INCLUDE_DIR)
  message(STATUS "csilk_db_drivers: enabling Redis driver (${HIREDIS_LIB})")
  list(APPEND CSILK_DB_DRV_SOURCES src/redis.c src/redis_storage.c)
  list(APPEND CSILK_DB_DRV_DEFS HAS_REDIS=1)
  list(APPEND CSILK_DB_DRV_INC "${HIREDIS_INCLUDE_DIR}")
  list(APPEND CSILK_DB_DRV_LIBS "${HIREDIS_LIB}")
else()
  message(STATUS "csilk_db_drivers: hiredis not found — Redis driver disabled")
endif()

# ── MongoDB (libmongoc-1.0 + libbson-1.0) ────────────────────────────────
find_library(MONGOC_LIB NAMES mongoc-1.0)
find_library(BSON_LIB NAMES bson-1.0)
find_path(MONGOC_INCLUDE_DIR mongoc/mongoc.h PATHS /usr/include/libmongoc-1.0 /usr/local/include/libmongoc-1.0)
find_path(BSON_INCLUDE_DIR bson/bson.h PATHS /usr/include/libbson-1.0 /usr/local/include/libbson-1.0)
if(MONGOC_LIB AND BSON_LIB AND MONGOC_INCLUDE_DIR AND BSON_INCLUDE_DIR)
  message(STATUS "csilk_db_drivers: enabling MongoDB driver (${MONGOC_LIB})")
  list(APPEND CSILK_DB_DRV_SOURCES src/mongodb.c)
  list(APPEND CSILK_DB_DRV_DEFS HAS_MONGODB=1)
  list(APPEND CSILK_DB_DRV_INC "${MONGOC_INCLUDE_DIR}" "${BSON_INCLUDE_DIR}")
  list(APPEND CSILK_DB_DRV_LIBS "${MONGOC_LIB}" "${BSON_LIB}")
else()
  message(STATUS "csilk_db_drivers: libmongoc not found — MongoDB driver disabled")
endif()

add_library(csilk_db_drivers STATIC ${CSILK_DB_DRV_SOURCES})
add_library(csilk_db_drivers::db_drivers ALIAS csilk_db_drivers)
set_target_properties(csilk_db_drivers PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    EXPORT_NAME db_drivers
)
target_compile_features(csilk_db_drivers PUBLIC c_std_23)
target_compile_options(csilk_db_drivers PRIVATE -Wall -Wextra)
target_compile_definitions(csilk_db_drivers PUBLIC ${CSILK_DB_DRV_DEFS})
target_include_directories(csilk_db_drivers PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_include_directories(csilk_db_drivers PRIVATE ${CSILK_DB_DRV_INC})
target_link_libraries(csilk_db_drivers PUBLIC csilk::db ${CSILK_DB_DRV_LIBS})

set(_install_targets csilk_db_drivers)
if(CSILK_BUILD_SHARED)
  add_library(csilk_db_drivers_shared SHARED ${CSILK_DB_DRV_SOURCES})
  add_library(csilk_db_drivers::db_drivers_shared ALIAS csilk_db_drivers_shared)
  set_target_properties(csilk_db_drivers_shared PROPERTIES
      OUTPUT_NAME csilk_db_drivers
      VERSION ${PROJECT_VERSION}
      SOVERSION 1
      EXPORT_NAME db_drivers_shared
  )
  target_compile_features(csilk_db_drivers_shared PUBLIC c_std_23)
  target_compile_options(csilk_db_drivers_shared PRIVATE -Wall -Wextra)
  target_compile_definitions(csilk_db_drivers_shared PUBLIC ${CSILK_DB_DRV_DEFS})
  target_include_directories(csilk_db_drivers_shared PUBLIC
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
      $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
  )
  target_include_directories(csilk_db_drivers_shared PRIVATE ${CSILK_DB_DRV_INC})
  target_link_libraries(csilk_db_drivers_shared PUBLIC csilk::db ${CSILK_DB_DRV_LIBS})
  list(APPEND _install_targets csilk_db_drivers_shared)
endif()

install(TARGETS ${_install_targets}
    EXPORT csilk_db_drivers-targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT csilk_db_drivers-targets
    NAMESPACE csilk_db_drivers::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_db_drivers
)

configure_package_config_file(
    cmake/csilk_db_drivers-config.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_db_drivers-config.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_db_drivers
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_db_drivers-config-version.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_db_drivers-config.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_db_drivers-config-version.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_db_drivers
)

if(CSILK_BUILD_TESTS)
  enable_testing()
  foreach(_t test_db_mysql test_db_redis test_mongodb)
    add_executable(${_t} tests/${_t}.c)
    target_compile_features(${_t} PRIVATE c_std_23)
    target_compile_options(${_t} PRIVATE -Wall -Wextra -UNDEBUG)
    target_include_directories(${_t} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(${_t} PRIVATE csilk_db_drivers::db_drivers)
    add_test(NAME ${_t} COMMAND ${_t} WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  endforeach()
endif()
