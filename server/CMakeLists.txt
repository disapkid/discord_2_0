find_program(GO_EXECUTABLE go REQUIRED)

set(KRUG_SERVER_BINARY "${CMAKE_BINARY_DIR}/krug${CMAKE_EXECUTABLE_SUFFIX}" CACHE INTERNAL "Path to the Go server binary")
file(GLOB_RECURSE KRUG_GO_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/*.go"
    "${CMAKE_CURRENT_SOURCE_DIR}/go.mod"
    "${CMAKE_CURRENT_SOURCE_DIR}/go.sum")

add_custom_command(
    OUTPUT "${KRUG_SERVER_BINARY}"
    COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=0 "${GO_EXECUTABLE}" build -buildvcs=false -trimpath "-ldflags=-s -w" -o "${KRUG_SERVER_BINARY}" ./cmd/krug
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    DEPENDS ${KRUG_GO_SOURCES}
    COMMENT "Building Go server binary krug"
    VERBATIM)
add_custom_target(krug ALL DEPENDS "${KRUG_SERVER_BINARY}")

if(BUILD_TESTING)
  add_test(NAME server_unit
           COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=0 "${GO_EXECUTABLE}" test -count=1 . ./internal/domain
           WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
  set_tests_properties(server_unit PROPERTIES LABELS unit TIMEOUT 60)

  add_test(NAME server_integration
           COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=0 "${GO_EXECUTABLE}" test -count=1 ./internal/application ./internal/infrastructure/... ./cmd/krug
           WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
  set_tests_properties(server_integration PROPERTIES LABELS integration TIMEOUT 120)

  if(UNIX)
    set(vendor "${CMAKE_CURRENT_SOURCE_DIR}/../vendor")
    set(tests "${CMAKE_CURRENT_SOURCE_DIR}/../tests")
    add_executable(scripts_test "${tests}/start_test.cpp")
    target_compile_definitions(scripts_test PRIVATE KRUG_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    target_link_libraries(scripts_test PRIVATE GTest::gtest_main)
    if(EXISTS "${tests}/sign_update_test.cpp")
      find_package(OpenSSL 1.1.1 REQUIRED COMPONENTS Crypto)
      target_sources(scripts_test PRIVATE "${tests}/sign_update_test.cpp")
      target_compile_definitions(scripts_test PRIVATE KRUG_PYTHON="${Python3_EXECUTABLE}")
      target_link_libraries(scripts_test PRIVATE OpenSSL::Crypto)
      target_include_directories(scripts_test SYSTEM PRIVATE "${vendor}")
    endif()
    gtest_discover_tests(scripts_test PROPERTIES LABELS integration TIMEOUT 45)
  endif()
endif()
