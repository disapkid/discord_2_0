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

add_executable(krug
    src/main.cpp
    src/infrastructure/identity.cpp
    src/infrastructure/network.cpp
    src/infrastructure/runtime.cpp)
target_link_libraries(krug PRIVATE krug_application store OpenSSL::Crypto)
foreach(target krug krug_domain krug_application store)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
endforeach()

if(BUILD_TESTING)
  add_executable(store_test "${tests}/store_test.cpp")
  target_link_libraries(store_test PRIVATE store)
  add_test(NAME store COMMAND store_test)
  foreach(test domain outbox)
    add_executable(${test}_test "${tests}/${test}_test.cpp")
    target_link_libraries(${test}_test PRIVATE krug_domain)
    add_test(NAME ${test} COMMAND ${test}_test)
  endforeach()
  if(Python3_Interpreter_FOUND)
    add_test(NAME launcher COMMAND "${Python3_EXECUTABLE}" "${tests}/start_test.py")
    add_test(NAME integration COMMAND "${Python3_EXECUTABLE}" "${tests}/integration.py" $<TARGET_FILE:krug>)
  endif()
endif()
