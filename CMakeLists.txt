cmake_minimum_required(VERSION 3.16)
project(orderbook_simulator LANGUAGES CXX)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Explicit source list. A CONFIGURE_DEPENDS glob costs a filesystem scan on
# every build and silently changes what gets compiled when a stray .cpp appears.
add_library(orderbook_core
  # domain: the model. Depends on nothing else in this project.
  src/domain/order.cpp
  src/domain/orderbook.cpp
  # feed: input decoding
  src/feed/parser.cpp
  # app: policy -- risk, routing, session
  src/app/engine.cpp
  src/app/checkpoint.cpp
  src/app/risk_engine.cpp
  # io: formats and transports
  src/io/async_writer.cpp
  src/io/csv_book_sink.cpp
  # runtime: process concerns
  src/runtime/cli_args.cpp
  src/runtime/run_meta.cpp
  src/runtime/sharded_runner.cpp
  src/runtime/thread_utils.cpp
)

target_compile_features(orderbook_core PUBLIC cxx_std_20)
target_include_directories(orderbook_core PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/orderbook_simulator>"
)

# Refresh the source revision on incremental builds, including worktree switches.
set(revision_header "${CMAKE_CURRENT_BINARY_DIR}/build_revision.h")
add_custom_target(orderbook_revision
  COMMAND "${CMAKE_COMMAND}" "-DOUTPUT=${revision_header}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/revision.cmake"
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  BYPRODUCTS "${revision_header}"
  VERBATIM)
add_dependencies(orderbook_core orderbook_revision)
target_include_directories(orderbook_core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

find_package(Threads REQUIRED)
# PUBLIC: every consumer of this static library needs the thread runtime too.
target_link_libraries(orderbook_core PUBLIC Threads::Threads)

find_library(NUMA_LIB numa)
find_path(NUMA_INCLUDE numa.h)
if(NUMA_LIB AND NUMA_INCLUDE)
  target_include_directories(orderbook_core PRIVATE ${NUMA_INCLUDE})
  target_compile_definitions(orderbook_core PRIVATE HAVE_NUMA)
  target_link_libraries(orderbook_core PRIVATE
    "$<BUILD_INTERFACE:${NUMA_LIB}>" "$<INSTALL_INTERFACE:numa>")
  message(STATUS "orderbook: NUMA support enabled")
else()
  message(STATUS "orderbook: NUMA support disabled (libnuma not found)")
endif()

# ---------------------------------------------------------------- options

option(ORDERBOOK_BUILD_TESTS "Build orderbook tests" ON)
option(ORDERBOOK_BUILD_BENCH "Build orderbook benchmark" ON)
option(ORDERBOOK_BUILD_TOOLS "Build orderbook tools" ON)
option(ORDERBOOK_WERROR "Treat warnings as errors" OFF)
option(ORDERBOOK_STRICT_CONVERSIONS "Enable -Wconversion/-Wsign-conversion" OFF)

# Native tuning is opt-in and applies to every target.
option(ORDERBOOK_NATIVE_ARCH "Optimise for the build machine's CPU (-march=native)" OFF)

# Applied uniformly to every target so all translation units agree.
add_library(orderbook_flags INTERFACE)
if(MSVC)
  target_compile_options(orderbook_flags INTERFACE /W4 $<$<BOOL:${ORDERBOOK_WERROR}>:/WX>)
else()
  target_compile_options(orderbook_flags INTERFACE
    -Wall -Wextra -Wpedantic -Wshadow -Wcast-align -Wunused
    -Wnon-virtual-dtor -Woverloaded-virtual -Wnull-dereference
    # Signed slot indices use -1 as a sentinel. Conversion warnings are optional.
    $<$<BOOL:${ORDERBOOK_STRICT_CONVERSIONS}>:-Wconversion -Wsign-conversion -Wdouble-promotion>
    $<$<BOOL:${ORDERBOOK_WERROR}>:-Werror>
    $<$<CONFIG:Debug>:-fsanitize=address,undefined -fno-omit-frame-pointer -g>
    $<$<CONFIG:Release>:-O3>
    $<$<BOOL:${ORDERBOOK_NATIVE_ARCH}>:-march=native>
  )
  target_link_options(orderbook_flags INTERFACE
    $<$<CONFIG:Debug>:-fsanitize=address,undefined>
  )
endif()

target_link_libraries(orderbook_core PRIVATE "$<BUILD_INTERFACE:orderbook_flags>")

add_executable(orderbook_simulator src/main.cpp)
target_link_libraries(orderbook_simulator PRIVATE orderbook_core orderbook_flags)

if(ORDERBOOK_BUILD_TESTS)
  enable_testing()
  add_executable(orderbook_tests tests/test_main.cpp)
  target_link_libraries(orderbook_tests PRIVATE orderbook_core orderbook_flags)
  add_test(NAME orderbook_tests COMMAND orderbook_tests)

  add_executable(auction_tests tests/test_auction.cpp)
  target_link_libraries(auction_tests PRIVATE orderbook_core orderbook_flags)
  add_test(NAME auction_reference COMMAND auction_tests)
endif()

if(ORDERBOOK_BUILD_BENCH)
  add_executable(orderbook_bench bench/bench_main.cpp)
  target_link_libraries(orderbook_bench PRIVATE orderbook_core orderbook_flags)

  add_executable(orderbook_latency_bench bench/latency.cpp)
  target_link_libraries(orderbook_latency_bench PRIVATE orderbook_core orderbook_flags)

  add_executable(orderbook_scaling_bench bench/scaling.cpp)
  target_link_libraries(orderbook_scaling_bench PRIVATE orderbook_core orderbook_flags)
endif()

if(ORDERBOOK_BUILD_TOOLS)
  add_subdirectory(research/market_making)
  add_executable(orderbook_recover tools/recover.cpp)
  target_link_libraries(orderbook_recover PRIVATE orderbook_core orderbook_flags)

  add_executable(lobster_depth tools/lobster_depth.cpp)
  target_link_libraries(lobster_depth PRIVATE orderbook_core orderbook_flags)

  add_executable(auction_study tools/auction_study.cpp)
  target_link_libraries(auction_study PRIVATE orderbook_core orderbook_flags)
  if(ORDERBOOK_BUILD_TESTS)
    add_test(NAME auction_study COMMAND auction_study)
    set_tests_properties(auction_study PROPERTIES PASS_REGULAR_EXPRESSION "4096,3888,3492,360,36,")
  endif()

  add_executable(orderbook_gen tools/gen_synth_fast.cpp)
  target_link_libraries(orderbook_gen PRIVATE orderbook_flags)

  add_executable(itch_replay tools/itch_replay.cpp)
  target_link_libraries(itch_replay PRIVATE orderbook_core orderbook_flags)
endif()

if(ORDERBOOK_BUILD_TESTS)
  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND)
    add_test(NAME run_metadata
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_metadata.py
              $<TARGET_FILE:orderbook_simulator> "${revision_header}")
    add_test(NAME lobster_regression
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_lobster.py
              $<TARGET_FILE:orderbook_simulator>)
    add_test(NAME matching_reference
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_matching.py
              $<TARGET_FILE:orderbook_simulator>)
    if(ORDERBOOK_BUILD_TOOLS)
      add_test(NAME recovery
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_recover.py
                $<TARGET_FILE:orderbook_recover>)
      add_test(NAME strategy_study
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_strategies.py
                $<TARGET_FILE:strategy_study>)
      add_test(NAME priority_study
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_priority_study.py
                $<TARGET_FILE:market_making_study>)
      add_test(NAME historical_depth
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_depth.py
                $<TARGET_FILE:lobster_depth>)
      add_test(NAME market_study
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_market_study.py)
      add_test(NAME quote_flow
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_quote_flow.py
                $<TARGET_FILE:orderbook_simulator>)
      add_test(NAME bx_rates
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_bx_rates.py)
      add_test(NAME historical_flow
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_flow.py)
      add_test(NAME replay_parity
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_replay.py
                $<TARGET_FILE:orderbook_simulator> $<TARGET_FILE:orderbook_gen>)
      add_test(NAME python_scripts
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_scripts.py
                $<TARGET_FILE:orderbook_simulator>
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
      add_test(NAME itch_replay
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_itch_replay.py
                $<TARGET_FILE:itch_replay>)
    endif()
  endif()
endif()

# Consumers inherit C++20 and thread support, without local warning or tuning flags.
set(package_dir "${CMAKE_INSTALL_LIBDIR}/cmake/orderbook_simulator")
install(TARGETS orderbook_core EXPORT OrderbookTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(TARGETS orderbook_simulator RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
if(ORDERBOOK_BUILD_TOOLS)
  install(TARGETS orderbook_recover lobster_depth auction_study orderbook_gen itch_replay
          RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/orderbook_simulator)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/orderbook_simulator)
install(EXPORT OrderbookTargets NAMESPACE orderbook:: DESTINATION ${package_dir})
configure_package_config_file(cmake/orderbook_simulatorConfig.cmake.in
  "${CMAKE_CURRENT_BINARY_DIR}/orderbook_simulatorConfig.cmake"
  INSTALL_DESTINATION ${package_dir})
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/orderbook_simulatorConfig.cmake"
        DESTINATION ${package_dir})
