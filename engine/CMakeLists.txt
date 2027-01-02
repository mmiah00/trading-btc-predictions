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
add_library(engine_core STATIC src/money.cpp src/schedule.cpp src/orders.cpp src/risk.cpp src/stops.cpp src/reconcile.cpp src/kalshi_json.cpp src/ledger.cpp
            src/account_state.cpp src/probe.cpp)
target_include_directories(engine_core PUBLIC src)
target_link_libraries(engine_core PUBLIC ${SIMDJSON_LIB})

# Signed requests to Kalshi: the demo exchange, the real exchange's read-only market data address, and its trading
# address, which only kalshi_live and `kalshi_engine --quote --real-money` use, after checking their key (rest.hpp).
add_library(engine_net STATIC src/signer.cpp src/rest.cpp src/sync.cpp src/ws.cpp src/account.cpp)
target_include_directories(engine_net PUBLIC src)
target_link_libraries(engine_net PUBLIC engine_core Boost::headers OpenSSL::SSL OpenSSL::Crypto Threads::Threads)

# The model's inputs, compiled from the dashboard publisher's own files so both price with the same code (plan
# Decision 84): following the recorder's files, the relayed index and prints, and R's forecast carried forward each
# second. The engine links this code; it never reads anything from the publisher.
find_library(ZSTD_LIB NAMES libzstd.a REQUIRED)
set(PUBLISHER_SRC ${CMAKE_CURRENT_SOURCE_DIR}/../publisher/live/src)
add_library(model_inputs STATIC ${PUBLISHER_SRC}/tail.cpp ${PUBLISHER_SRC}/market.cpp ${PUBLISHER_SRC}/forecast.cpp)
target_include_directories(model_inputs PUBLIC ${PUBLISHER_SRC} ${CMAKE_CURRENT_SOURCE_DIR}/../pricing_core/include)
target_link_libraries(model_inputs PUBLIC ${SIMDJSON_LIB} ${ZSTD_LIB})

# Fair value for every strike, Kalshi's books (from the recorder's files or the engine's own feed), and the model tape.
add_library(engine_pricing STATIC src/kalshi_book.cpp src/pricer.cpp src/tape.cpp src/params_log.cpp src/feeds.cpp
            src/maker.cpp src/shadow.cpp src/market_feed_state.cpp src/quoter.cpp)
target_include_directories(engine_pricing PUBLIC src)
target_link_libraries(engine_pricing PUBLIC engine_core model_inputs)

# The engine's own WebSocket feed of Kalshi's books and the relayed index.
add_library(engine_live STATIC src/market_feed.cpp src/quote_loop.cpp)
target_include_directories(engine_live PUBLIC src)
target_link_libraries(engine_live PUBLIC engine_net engine_pricing)

add_executable(kalshi_engine src/engine_main.cpp)
target_link_libraries(kalshi_engine PRIVATE engine_pricing engine_live)

add_executable(kalshi_shadow src/shadow_main.cpp)
target_link_libraries(kalshi_shadow PRIVATE engine_pricing)

add_executable(kalshi_demo src/kalshi_demo.cpp)
target_link_libraries(kalshi_demo PRIVATE engine_core engine_net engine_pricing engine_live)
get_filename_component(ENGINE_DATA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../data/engine" ABSOLUTE)   # git-ignored
target_compile_definitions(kalshi_demo PRIVATE ENGINE_DATA_DIR="${ENGINE_DATA_DIR}")

# The few commands that may touch the real exchange: the cancel-latency probe (plan Decision 85), the kill switch, the
# balance and the key's permissions. --venue demo rehearses them with play money.
add_executable(kalshi_live src/kalshi_live.cpp)
target_link_libraries(kalshi_live PRIVATE engine_core engine_net)
target_compile_definitions(kalshi_live PRIVATE ENGINE_DATA_DIR="${ENGINE_DATA_DIR}")

add_executable(engine_tests tests/test_engine.cpp)
target_link_libraries(engine_tests PRIVATE engine_core engine_net)

add_executable(account_tests tests/test_account.cpp)
target_link_libraries(account_tests PRIVATE engine_core)

add_executable(pricing_tests tests/test_pricing.cpp)
target_link_libraries(pricing_tests PRIVATE engine_pricing)

add_executable(shadow_tests tests/test_shadow.cpp)
target_link_libraries(shadow_tests PRIVATE engine_pricing)

add_executable(market_feed_tests tests/test_market_feed.cpp)
target_link_libraries(market_feed_tests PRIVATE engine_pricing)

add_executable(quoter_tests tests/test_quoter.cpp)
target_link_libraries(quoter_tests PRIVATE engine_pricing)

enable_testing()
add_test(NAME engine_tests COMMAND engine_tests ${CMAKE_CURRENT_SOURCE_DIR}/../research/calendar/releases.csv)
add_test(NAME account_tests COMMAND account_tests)
add_test(NAME pricing_tests COMMAND pricing_tests)
add_test(NAME shadow_tests COMMAND shadow_tests)
add_test(NAME market_feed_tests COMMAND market_feed_tests)
add_test(NAME quoter_tests COMMAND quoter_tests)
