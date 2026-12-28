cmake_minimum_required(VERSION 3.22)
project(kalshi_engine CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
option(SANITIZE "Build with address and undefined-behavior sanitizers" OFF)

find_package(Boost 1.83 REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)
# Static, so the server needs no extra packages (as for the recorder).
find_library(SIMDJSON_LIB NAMES libsimdjson_static.a libsimdjson.a REQUIRED)

add_compile_options(-Wall -Wextra)
if(SANITIZE)
  add_compile_options(-fsanitize=address,undefined)
  add_link_options(-fsanitize=address,undefined)
endif()

# The parts that need no network: money, timing rules, risk limits, order states and the journal, message formats.
add_library(engine_core STATIC src/money.cpp src/schedule.cpp src/orders.cpp src/risk.cpp src/kalshi_json.cpp src/ledger.cpp)
target_include_directories(engine_core PUBLIC src)
target_link_libraries(engine_core PUBLIC ${SIMDJSON_LIB})

# Signed requests to Kalshi. Only the demo exchange's address is defined.
add_library(engine_net STATIC src/signer.cpp src/rest.cpp)
target_include_directories(engine_net PUBLIC src)
target_link_libraries(engine_net PUBLIC Boost::headers OpenSSL::SSL OpenSSL::Crypto Threads::Threads)

add_executable(kalshi_demo src/kalshi_demo.cpp)
target_link_libraries(kalshi_demo PRIVATE engine_core engine_net)
get_filename_component(ENGINE_DATA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../data/engine" ABSOLUTE)   # git-ignored
target_compile_definitions(kalshi_demo PRIVATE ENGINE_DATA_DIR="${ENGINE_DATA_DIR}")

add_executable(engine_tests tests/test_engine.cpp)
target_link_libraries(engine_tests PRIVATE engine_core engine_net)

enable_testing()
add_test(NAME engine_tests COMMAND engine_tests ${CMAKE_CURRENT_SOURCE_DIR}/../research/calendar/releases.csv)
