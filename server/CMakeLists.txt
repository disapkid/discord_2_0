find_package(Threads REQUIRED)
find_package(SQLite3 REQUIRED)
find_package(OpenSSL 1.1.1 REQUIRED COMPONENTS Crypto)

# Use the same patched HTTP and WebSocket parsers in the server and tests.
set(drogon_prefix "${CMAKE_CURRENT_SOURCE_DIR}/../build-drogon/install")
if(NOT EXISTS "${drogon_prefix}/lib/cmake/Drogon/DrogonConfig.cmake")
  message(FATAL_ERROR "Prepare the server dependencies with cmake -P server/install-drogon.cmake")
endif()
list(PREPEND CMAKE_PREFIX_PATH "${drogon_prefix}")
find_package(jsoncpp 1.9.6 EXACT CONFIG REQUIRED PATHS "${drogon_prefix}" NO_DEFAULT_PATH)
# Drogon names its dependency jsoncpp_lib unless *all* dependencies are
# static. We use static JsonCpp and the system OpenSSL, UUID and zlib.
add_library(jsoncpp_lib ALIAS jsoncpp_static)
find_package(Drogon 1.9.14 EXACT CONFIG REQUIRED PATHS "${drogon_prefix}" NO_DEFAULT_PATH)

# Keep the existing paths used by Docker, the launch scripts and local tests.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
set(vendor "${CMAKE_CURRENT_SOURCE_DIR}/../vendor")
set(tests "${CMAKE_CURRENT_SOURCE_DIR}/../tests")

add_library(krug_domain STATIC
    src/domain/call.cpp
    src/domain/queues.cpp
    src/domain/rules.cpp)
target_include_directories(krug_domain PUBLIC include)

add_library(krug_application STATIC
    src/application/accounts.cpp
    src/application/calls.cpp
    src/application/commands.cpp
    src/application/hub.cpp
    src/application/protocol.cpp
    src/application/rtc.cpp
    src/application/relay.cpp)
target_include_directories(krug_application SYSTEM PUBLIC "${vendor}")
target_link_libraries(krug_application PUBLIC krug_domain Threads::Threads)

add_library(store STATIC src/infrastructure/sqlite_store.cpp)
target_include_directories(store SYSTEM PUBLIC "${vendor}")
target_link_libraries(store PUBLIC krug_domain)
if(TARGET SQLite3::SQLite3)
  target_link_libraries(store PUBLIC SQLite3::SQLite3)
else()
  target_link_libraries(store PUBLIC SQLite::SQLite3)
endif()

add_library(krug_identity STATIC
    src/infrastructure/identity.cpp
    src/infrastructure/livekit.cpp)
target_include_directories(krug_identity SYSTEM PRIVATE "${vendor}")
target_link_libraries(krug_identity PRIVATE krug_domain OpenSSL::Crypto Threads::Threads)

add_executable(krug
    src/main.cpp
    src/infrastructure/api.cpp
    src/infrastructure/network.cpp
    src/infrastructure/runtime.cpp)
target_link_libraries(krug PRIVATE krug_application store krug_identity Drogon::Drogon)
foreach(target krug krug_domain krug_application krug_identity store)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
endforeach()

if(BUILD_TESTING)
  add_executable(store_test "${tests}/store_test.cpp")
  target_link_libraries(store_test PRIVATE store GTest::gtest_main)
  gtest_discover_tests(store_test PROPERTIES LABELS integration)
  add_executable(domain_test "${tests}/domain_test.cpp" "${tests}/outbox_test.cpp")
  target_link_libraries(domain_test PRIVATE krug_domain GTest::gtest_main)
  gtest_discover_tests(domain_test PROPERTIES LABELS unit)
  add_executable(hub_test "${tests}/hub_test.cpp")
  target_link_libraries(hub_test PRIVATE krug_application store krug_identity GTest::gtest_main)
  gtest_discover_tests(hub_test PROPERTIES LABELS integration)
  add_executable(scripts_test "${tests}/start_test.cpp")
  target_compile_definitions(scripts_test PRIVATE KRUG_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
  target_link_libraries(scripts_test PRIVATE GTest::gtest_main)
  if(EXISTS "${tests}/sign_update_test.cpp")
    target_sources(scripts_test PRIVATE "${tests}/sign_update_test.cpp")
    target_compile_definitions(scripts_test PRIVATE KRUG_PYTHON="${Python3_EXECUTABLE}")
    target_link_libraries(scripts_test PRIVATE krug_identity OpenSSL::Crypto)
    target_include_directories(scripts_test PRIVATE include)
    target_include_directories(scripts_test SYSTEM PRIVATE "${vendor}")
  endif()
  gtest_discover_tests(scripts_test PROPERTIES LABELS integration TIMEOUT 45)
  add_executable(drogon_test "${tests}/drogon_test.cpp")
  target_include_directories(drogon_test SYSTEM PRIVATE "${vendor}" "${drogon_prefix}/../src/drogon-1.9.14/lib/src")
  target_link_libraries(drogon_test PRIVATE Drogon::Drogon GTest::gtest_main)
  gtest_discover_tests(drogon_test PROPERTIES LABELS unit)
  add_executable(integration_test "${tests}/integration_test.cpp")
  target_link_libraries(integration_test PRIVATE krug_application krug_identity OpenSSL::Crypto GTest::gtest_main)
  target_compile_definitions(integration_test PRIVATE KRUG_TEST_SERVER="$<TARGET_FILE:krug>")
  add_dependencies(integration_test krug)
  gtest_discover_tests(integration_test PROPERTIES LABELS integration TIMEOUT 90)
endif()
