# Run explicitly before configuring a server build. Regular configure is offline.
cmake_minimum_required(VERSION 3.19)
get_filename_component(root "${CMAKE_CURRENT_LIST_DIR}/../build-drogon" ABSOLUTE)
set(prefix "${root}/install")
file(MAKE_DIRECTORY "${root}/cache")
if(NOT DEFINED ENV{CMAKE_BUILD_PARALLEL_LEVEL})
  set(ENV{CMAKE_BUILD_PARALLEL_LEVEL} 2)
endif()

function(unpack name repository tag version sha256)
  set(archive "${root}/cache/${name}-${version}.tar.gz")
  file(DOWNLOAD "https://codeload.github.com/${repository}/tar.gz/${tag}" "${archive}"
       EXPECTED_HASH "SHA256=${sha256}" TLS_VERIFY ON)
  file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${root}/src")
  set(${name} "${root}/src/${name}-${version}" PARENT_SCOPE)
endfunction()

function(install_library name)
  set(build "${root}/build/${name}")
  if(DEFINED CMAKE_CXX_FLAGS_RELEASE)
    list(APPEND ARGN "-DCMAKE_CXX_FLAGS_RELEASE=${CMAKE_CXX_FLAGS_RELEASE}")
  endif()
  execute_process(COMMAND "${CMAKE_COMMAND}" -G Ninja -S "${${name}}" -B "${build}"
      -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD=17 -DCMAKE_INSTALL_LIBDIR=lib
      "-DCMAKE_INSTALL_PREFIX=${prefix}" "-DCMAKE_PREFIX_PATH=${prefix}"
      -DBUILD_SHARED_LIBS=OFF ${ARGN} COMMAND_ERROR_IS_FATAL ANY)
  execute_process(COMMAND "${CMAKE_COMMAND}" --build "${build}" --target install
                  COMMAND_ERROR_IS_FATAL ANY)
endfunction()

unpack(jsoncpp open-source-parsers/jsoncpp refs/tags/1.9.6 1.9.6
       f93b6dd7ce796b13d02c108bc9f79812245a82e577581c4c9aabe57075c90ea2)
unpack(drogon drogonframework/drogon refs/tags/v1.9.14 1.9.14
       3831bfae74eb6b47965a424e5c9d593d5efa31e9f7e6a5e02d4754039facff5e)
# The exact submodule revision referenced by Drogon v1.9.14.
set(revision 78e480f5e138acdc05f76c55a2716718cd846364)
unpack(trantor an-tao/trantor "${revision}" "${revision}"
       60487a296530a330d753fe3c5e492a885d043a5b8d7ffa4d9bdc96b2813a394b)

# Preserve HTTP limits and origin checks, and keep WebSocket control frames
# separate from fragmented application messages. Revisit on each upgrade.
execute_process(COMMAND patch -f -p1 -i "${CMAKE_CURRENT_LIST_DIR}/drogon-1.9.14.patch"
                WORKING_DIRECTORY "${drogon}" COMMAND_ERROR_IS_FATAL ANY)

install_library(jsoncpp -DJSONCPP_WITH_TESTS=OFF -DBUILD_OBJECT_LIBS=OFF)
# New libc++ marks future::get nodiscard. OpenSSL 4 deprecates APIs still used
# by Trantor. Preserve those warnings while building the pinned dependency.
install_library(trantor -DBUILD_C-ARES=OFF -DTRANTOR_USE_TLS=openssl
                "-DCMAKE_CXX_FLAGS=-Wno-error=unused-result -Wno-error=deprecated-declarations")
install_library(drogon -DUSE_SUBMODULE=OFF -DBUILD_TESTING=OFF -DBUILD_ORM=OFF
                "-DKRUG_DROGON_PCH=${KRUG_DROGON_PCH}"
                -DBUILD_CTL=OFF -DBUILD_BROTLI=OFF -DBUILD_EXAMPLES=OFF -DBUILD_YAML_CONFIG=OFF)
