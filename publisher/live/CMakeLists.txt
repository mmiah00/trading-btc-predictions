cmake_minimum_required(VERSION 3.22)
project(where_btc_publisher CXX)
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
# Static, so the server needs no extra packages (as for the recorder and the engine).
find_library(SIMDJSON_LIB NAMES libsimdjson_static.a libsimdjson.a REQUIRED)
find_library(ZSTD_LIB NAMES libzstd.a REQUIRED)

add_compile_options(-Wall -Wextra)
if(SANITIZE)
  add_compile_options(-fsanitize=address,undefined)
  add_link_options(-fsanitize=address,undefined)
endif()

# The parts that need no network: following the recorder's files, the market, the forecast and the messages.
add_library(publisher_core STATIC src/tail.cpp src/market.cpp src/forecast.cpp src/messages.cpp)
target_include_directories(publisher_core PUBLIC src ${CMAKE_CURRENT_SOURCE_DIR}/../../pricing_core/include)
target_link_libraries(publisher_core PUBLIC ${SIMDJSON_LIB} ${ZSTD_LIB})

add_executable(where_btc_publisher src/main.cpp src/relay.cpp)
target_link_libraries(where_btc_publisher PRIVATE publisher_core Boost::headers OpenSSL::SSL OpenSSL::Crypto Threads::Threads)

add_executable(publisher_tests tests/test_publisher.cpp)
target_link_libraries(publisher_tests PRIVATE publisher_core)

enable_testing()
add_test(NAME publisher_tests COMMAND publisher_tests)
