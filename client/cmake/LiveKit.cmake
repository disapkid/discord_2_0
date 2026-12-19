# Use the C++ SDK and its matching Rust FFI from the same release.
set(KRUG_LIVEKIT_ROOT "" CACHE PATH "Extracted LiveKit C++ SDK for offline builds")
set(livekit_version 1.13.2)

function(fetch_livekit platform hash result)
  include(FetchContent)
  set(archive "livekit-sdk-${platform}-${livekit_version}")
  if(WIN32)
    string(APPEND archive ".zip")
  else()
    string(APPEND archive ".tar.gz")
  endif()
  set(name "livekit-${platform}")
  FetchContent_Declare(${name}
    URL "https://github.com/livekit/client-sdk-cpp/releases/download/v${livekit_version}/${archive}"
    URL_HASH "SHA256=${hash}" TLS_VERIFY ON DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
  FetchContent_MakeAvailable(${name})
  set(${result} "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()

if(KRUG_LIVEKIT_ROOT)
  set(livekit_sdk "${KRUG_LIVEKIT_ROOT}")
elseif(APPLE)
  fetch_livekit(macos-arm64 1091eec1fa06d8146a4506c33a97adfbc962df0cbfe15a1287210434358dc44b livekit_sdk)
elseif(WIN32 AND MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT CMAKE_SYSTEM_PROCESSOR MATCHES "[Aa][Rr][Mm]")
  fetch_livekit(windows-x64 97da515974c910ab8ae499c00a7e0fb622cfe0af62bd8b105a275a38e1cc9da5 livekit_sdk)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64)$")
    fetch_livekit(ubuntu-22.04-x64 373aebcbcaa24e8a36baeed9403b3293eed9755eaeb29de5be31dd20cd36eef5 livekit_sdk)
  elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    fetch_livekit(ubuntu-22.04-arm64 3b787d42a6946edfd895d7cebb1bad1a4878ec5ce040f660cb8041042714e306 livekit_sdk)
  endif()
endif()
if(NOT livekit_sdk)
  message(FATAL_ERROR "Укажите KRUG_LIVEKIT_ROOT для этой платформы. Готовая сборка Windows требует MSVC x64.")
endif()
set(LiveKit_DIR "${livekit_sdk}/lib/cmake/LiveKit")
find_package(LiveKit ${livekit_version} EXACT CONFIG REQUIRED NO_DEFAULT_PATH)

if(WIN32)
  # All client tests share the executable directory with Krug.exe.
  foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES ITEMS ".")
    file(COPY "${livekit_sdk}/bin/livekit.dll" "${livekit_sdk}/bin/livekit_ffi.dll"
      DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/${config}")
    file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/../licenses/LiveKit.txt"
      DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/${config}/licenses")
  endforeach()
endif()
