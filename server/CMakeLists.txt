find_package(Threads REQUIRED)
find_package(SQLite3 REQUIRED)
find_package(OpenSSL 1.1.1 REQUIRED COMPONENTS Crypto)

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

add_library(krug_identity STATIC src/infrastructure/identity.cpp)
target_link_libraries(krug_identity PRIVATE krug_domain OpenSSL::Crypto)

add_executable(krug
    src/main.cpp
    src/infrastructure/network.cpp
    src/infrastructure/runtime.cpp)
target_link_libraries(krug PRIVATE krug_application store krug_identity)
foreach(target krug krug_domain krug_application krug_identity store)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
endforeach()

if(BUILD_TESTING)
  add_executable(store_test "${tests}/store_test.cpp")
  target_link_libraries(store_test PRIVATE store)
  add_test(NAME store COMMAND store_test)
  add_executable(domain_test "${tests}/domain_test.cpp" "${tests}/outbox_test.cpp")
  target_link_libraries(domain_test PRIVATE krug_domain GTest::gtest_main)
  gtest_discover_tests(domain_test PROPERTIES LABELS unit)
  add_executable(hub_test "${tests}/hub_test.cpp")
  target_link_libraries(hub_test PRIVATE krug_application store krug_identity GTest::gtest_main)
  gtest_discover_tests(hub_test PROPERTIES LABELS integration)
  set_tests_properties(store PROPERTIES LABELS integration)
  if(Python3_Interpreter_FOUND)
    add_test(NAME launcher COMMAND "${Python3_EXECUTABLE}" "${tests}/start_test.py")
    add_test(NAME integration COMMAND "${Python3_EXECUTABLE}" "${tests}/integration.py" $<TARGET_FILE:krug>)
    set_tests_properties(launcher integration PROPERTIES LABELS integration TIMEOUT 120)
  endif()
endif()
