cmake_minimum_required(VERSION 3.20)
project(AeroBook VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(AEROBOOK_CORE_ONLY "Build core domain, algorithms, and unit tests without MySQL dependency" OFF)

if(APPLE AND EXISTS "/opt/homebrew")
  list(APPEND CMAKE_PREFIX_PATH "/opt/homebrew")
endif()

find_package(Threads REQUIRED)
find_package(GTest CONFIG REQUIRED)

find_path(SODIUM_INCLUDE_DIR
  NAMES sodium.h
  PATHS /opt/homebrew/include /usr/local/include /usr/include
)
find_library(SODIUM_LIBRARY
  NAMES sodium libsodium
  PATHS /opt/homebrew/lib /usr/local/lib /usr/lib /usr/lib/x86_64-linux-gnu /usr/lib/aarch64-linux-gnu
)
if(NOT SODIUM_INCLUDE_DIR OR NOT SODIUM_LIBRARY)
  message(FATAL_ERROR "libsodium headers/library not found")
endif()

set(AEROBOOK_WARNING_FLAGS
  -Wall
  -Wextra
  -Wpedantic
)

set(AEROBOOK_BUILD_TYPE_STR "${CMAKE_BUILD_TYPE}")
if(NOT AEROBOOK_BUILD_TYPE_STR)
  set(AEROBOOK_BUILD_TYPE_STR "Default")
endif()

add_library(aerobook_core STATIC
  src/domain/money.cpp
  src/domain/time.cpp
  src/domain/types.cpp
  src/domain/policies.cpp
  src/algorithms/route_planner.cpp
  src/services/json_codec.cpp
  src/services/clock_service.cpp
  src/services/auth_service.cpp
  src/services/search_service.cpp
  src/services/booking_service.cpp
  src/services/waitlist_service.cpp
  src/services/admin_service.cpp
)
target_include_directories(aerobook_core
  PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${SODIUM_INCLUDE_DIR}
)
target_link_libraries(aerobook_core
  PUBLIC
    ${SODIUM_LIBRARY}
    Threads::Threads
)
target_compile_options(aerobook_core PRIVATE ${AEROBOOK_WARNING_FLAGS})

if(NOT AEROBOOK_CORE_ONLY)
  find_path(MYSQLCLIENT_INCLUDE_DIR
    NAMES mysql.h
    PATHS
      ${MYSQL_DIR}/include
      $ENV{MYSQL_DIR}/include
      /usr/local/mysql/include
      /opt/homebrew/opt/mysql-client/include/mysql
      /opt/homebrew/include/mysql
      /usr/include/mysql
      /usr/local/include/mysql
  )
  find_library(MYSQLCLIENT_LIBRARY
    NAMES mysqlclient libmysqlclient
    PATHS
      ${MYSQL_DIR}/lib
      $ENV{MYSQL_DIR}/lib
      /usr/local/mysql/lib
      /opt/homebrew/opt/mysql-client/lib
      /opt/homebrew/lib
      /usr/lib/x86_64-linux-gnu
      /usr/lib/aarch64-linux-gnu
      /usr/lib
  )
  if(NOT MYSQLCLIENT_INCLUDE_DIR OR NOT MYSQLCLIENT_LIBRARY)
    message(FATAL_ERROR "MySQL client headers/library not found. Set -DAEROBOOK_CORE_ONLY=ON for core-only build.")
  endif()
  get_filename_component(MYSQLCLIENT_LIB_DIR "${MYSQLCLIENT_LIBRARY}" DIRECTORY)

  add_library(aerobook_db STATIC
    src/db/db_config.cpp
    src/db/mysql_client.cpp
    src/db/mysql_transaction_runner.cpp
    src/db/migration_runner.cpp
    src/db/seed_runner.cpp
    src/db/health_check.cpp
    src/db/race_harness.cpp
  )
  target_include_directories(aerobook_db
    PUBLIC
      ${CMAKE_CURRENT_SOURCE_DIR}/src
      ${MYSQLCLIENT_INCLUDE_DIR}
  )
  target_link_libraries(aerobook_db
    PUBLIC
      aerobook_core
      ${MYSQLCLIENT_LIBRARY}
  )
  target_compile_options(aerobook_db PRIVATE ${AEROBOOK_WARNING_FLAGS})

  add_executable(aerobook
    src/cli/cli_app.cpp
    src/cli/main.cpp
  )
  target_link_libraries(aerobook PRIVATE aerobook_db)
  target_compile_options(aerobook PRIVATE ${AEROBOOK_WARNING_FLAGS})
  set_target_properties(aerobook PROPERTIES
    BUILD_RPATH "${MYSQLCLIENT_LIB_DIR}"
    INSTALL_RPATH "${MYSQLCLIENT_LIB_DIR}"
  )

  add_executable(aerobook_bench
    benchmarks/benchmark_main.cpp
  )
  target_link_libraries(aerobook_bench PRIVATE aerobook_db)
  target_compile_definitions(aerobook_bench PRIVATE
    AEROBOOK_HAS_MYSQL=1
    AEROBOOK_BUILD_TYPE="${AEROBOOK_BUILD_TYPE_STR}"
  )
  target_compile_options(aerobook_bench PRIVATE ${AEROBOOK_WARNING_FLAGS})
  set_target_properties(aerobook_bench PROPERTIES
    BUILD_RPATH "${MYSQLCLIENT_LIB_DIR}"
    INSTALL_RPATH "${MYSQLCLIENT_LIB_DIR}"
  )
else()
  add_executable(aerobook_bench
    benchmarks/benchmark_main.cpp
  )
  target_link_libraries(aerobook_bench PRIVATE aerobook_core)
  target_compile_definitions(aerobook_bench PRIVATE
    AEROBOOK_BUILD_TYPE="${AEROBOOK_BUILD_TYPE_STR}"
  )
  target_compile_options(aerobook_bench PRIVATE ${AEROBOOK_WARNING_FLAGS})
endif()

enable_testing()

add_executable(aerobook_unit_tests
  tests/unit/smoke_test.cpp
  tests/unit/stage_b_unit_test.cpp
  tests/unit/route_planner_test.cpp
  tests/unit/stage_e_policy_test.cpp
)
target_link_libraries(aerobook_unit_tests PRIVATE aerobook_core GTest::gtest_main)
target_compile_options(aerobook_unit_tests PRIVATE ${AEROBOOK_WARNING_FLAGS})
add_test(NAME aerobook_unit_tests COMMAND aerobook_unit_tests)
set_tests_properties(aerobook_unit_tests PROPERTIES LABELS "unit")

if(NOT AEROBOOK_CORE_ONLY)
  add_executable(aerobook_integration_tests
    tests/integration/db_smoke_test.cpp
    tests/integration/stage_b_booking_test.cpp
    tests/integration/stage_c_routing_test.cpp
    tests/integration/stage_d_concurrency_test.cpp
    tests/integration/stage_e_features_test.cpp
  )
  target_link_libraries(aerobook_integration_tests PRIVATE aerobook_db GTest::gtest_main)
  target_compile_options(aerobook_integration_tests PRIVATE ${AEROBOOK_WARNING_FLAGS})
  set_target_properties(aerobook_integration_tests PROPERTIES
    BUILD_RPATH "${MYSQLCLIENT_LIB_DIR}"
    INSTALL_RPATH "${MYSQLCLIENT_LIB_DIR}"
  )
  add_test(NAME aerobook_integration_tests COMMAND aerobook_integration_tests)
  set_tests_properties(aerobook_integration_tests PROPERTIES LABELS "integration")
endif()
