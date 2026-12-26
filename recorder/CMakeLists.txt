cmake_minimum_required(VERSION 3.22)
project(kalshi_recorder CXX)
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
# Static, so the server needs no extra packages.
find_library(SIMDJSON_LIB NAMES libsimdjson_static.a libsimdjson.a REQUIRED)
find_library(ZSTD_LIB NAMES libzstd.a REQUIRED)

add_compile_options(-Wall -Wextra)
if(SANITIZE)
  add_compile_options(-fsanitize=address,undefined)
  add_link_options(-fsanitize=address,undefined)
endif()

add_executable(recorder src/main.cpp src/writer.cpp src/signer.cpp src/net.cpp src/kalshi.cpp src/exchanges.cpp)
target_link_libraries(recorder PRIVATE Boost::headers OpenSSL::SSL OpenSSL::Crypto Threads::Threads ${SIMDJSON_LIB} ${ZSTD_LIB})

add_executable(verify src/verify.cpp)
target_link_libraries(verify PRIVATE ${SIMDJSON_LIB} ${ZSTD_LIB})
