cmake_minimum_required(VERSION 3.16)
project(collection_system VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "build configuration" FORCE)
endif()

# ---- warnings: errors in our code, silent in third-party code ----------------
if(MSVC)
  set(PROJECT_WARNINGS /W4 /WX /utf-8)
else()
  set(PROJECT_WARNINGS -Wall -Wextra -Wpedantic -Werror)
endif()

# ---- sanitizers (GCC and Clang) ----------------------------------------------
set(PROJECT_SANITIZER "" CACHE STRING "empty, address or thread")

set(PROJECT_SANITIZER_FLAGS)
if(PROJECT_SANITIZER STREQUAL "address")
  set(PROJECT_SANITIZER_FLAGS -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
elseif(PROJECT_SANITIZER STREQUAL "thread")
  set(PROJECT_SANITIZER_FLAGS -fsanitize=thread -fno-omit-frame-pointer)
elseif(NOT PROJECT_SANITIZER STREQUAL "")
  message(FATAL_ERROR "unknown PROJECT_SANITIZER=${PROJECT_SANITIZER}")
endif()

# ---- third-party, pinned and committed under 3rdparty/ -----------------------
set(LIBUV_DIR ${CMAKE_SOURCE_DIR}/3rdparty/libuv/libuv-v1.51.0)
set(CATCH2_DIR ${CMAKE_SOURCE_DIR}/3rdparty/Catch2/Catch2-3.11.0)
set(SPDLOG_INCLUDE_DIR ${CMAKE_SOURCE_DIR}/3rdparty/spdlog/include)
set(NLOHMANN_INCLUDE_DIR ${CMAKE_SOURCE_DIR}/3rdparty/nlohmann/include)
set(HTTPLIB_INCLUDE_DIR ${CMAKE_SOURCE_DIR}/3rdparty/cpp-httplib)

# OFF builds the status server alone, which needs none of the video libraries (docker/server.Dockerfile)
option(BUILD_COLLECTOR "build the collector and the tests" ON)

find_package(Threads REQUIRED)

foreach(required
    ${HTTPLIB_INCLUDE_DIR}/httplib.h
    ${SPDLOG_INCLUDE_DIR}/spdlog/spdlog.h
    ${NLOHMANN_INCLUDE_DIR}/nlohmann/json.hpp)
  if(NOT EXISTS ${required})
    message(FATAL_ERROR "third-party file is missing: ${required}")
  endif()
endforeach()

# ---- shared by the collector and the status server -----------------------------
add_library(collector_common STATIC
  # util
  src/util/log/Logger.cpp
  src/util/time/TimeText.cpp
  # protocol
  src/protocol/ControlCommand.cpp
  src/protocol/StatusJson.cpp
)
target_include_directories(collector_common PUBLIC src)
target_include_directories(collector_common SYSTEM PUBLIC
  ${SPDLOG_INCLUDE_DIR}
  ${NLOHMANN_INCLUDE_DIR}
  ${HTTPLIB_INCLUDE_DIR}
)
target_link_libraries(collector_common PUBLIC
  Threads::Threads
  # sockets, for the HTTP library
  $<$<PLATFORM_ID:Windows>:ws2_32>
)
target_compile_definitions(collector_common PUBLIC
  $<$<PLATFORM_ID:Windows>:NOMINMAX>
  $<$<PLATFORM_ID:Windows>:WIN32_LEAN_AND_MEAN>
)
target_compile_options(collector_common PRIVATE ${PROJECT_WARNINGS} ${PROJECT_SANITIZER_FLAGS})

# ---- status server (assignment 3.6) ---------------------------------------------
add_library(status_server_core STATIC
  src/server/StatusServer.cpp
)
target_link_libraries(status_server_core PUBLIC collector_common)
target_compile_options(status_server_core PRIVATE ${PROJECT_WARNINGS} ${PROJECT_SANITIZER_FLAGS})

add_executable(status_server src/server/main.cpp)
target_link_libraries(status_server PRIVATE status_server_core)
target_compile_options(status_server PRIVATE ${PROJECT_WARNINGS} ${PROJECT_SANITIZER_FLAGS})
target_link_options(status_server PRIVATE ${PROJECT_SANITIZER_FLAGS})

if(NOT BUILD_COLLECTOR)
  return()
endif()

foreach(required ${LIBUV_DIR}/CMakeLists.txt ${CATCH2_DIR}/CMakeLists.txt)
  if(NOT EXISTS ${required})
    message(FATAL_ERROR "third-party file is missing: ${required}")
  endif()
endforeach()

# libuv is built from source with the project, so it follows the toolchain and architecture
set(LIBUV_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(LIBUV_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LIBUV_BUILD_BENCH OFF CACHE BOOL "" FORCE)
add_subdirectory(${LIBUV_DIR} ${CMAKE_BINARY_DIR}/3rdparty/libuv EXCLUDE_FROM_ALL)

# x264 and FFmpeg have no CMake build. build_3rdparty_window.bat (Windows) or
# 3rdparty/build_3rdparty.sh (Linux) builds them from the committed archives into _install/
if(WIN32)
  set(THIRD_PARTY_INSTALL_DIR ${CMAKE_SOURCE_DIR}/3rdparty/_install/windows-x64)
  set(X264_LIBRARY ${THIRD_PARTY_INSTALL_DIR}/lib/libx264.lib)
  set(FFMPEG_SYSTEM_LIBRARIES ws2_32 secur32 bcrypt)
else()
  set(THIRD_PARTY_INSTALL_DIR ${CMAKE_SOURCE_DIR}/3rdparty/_install/linux-x64)
  set(X264_LIBRARY ${THIRD_PARTY_INSTALL_DIR}/lib/libx264.a)
  set(FFMPEG_SYSTEM_LIBRARIES m pthread dl)
endif()
# order matters for static linking: a library comes before the ones it uses
set(FFMPEG_LIBRARIES
  ${THIRD_PARTY_INSTALL_DIR}/lib/libavformat.a
  ${THIRD_PARTY_INSTALL_DIR}/lib/libavcodec.a
  ${THIRD_PARTY_INSTALL_DIR}/lib/libswscale.a
  ${THIRD_PARTY_INSTALL_DIR}/lib/libavutil.a
)
foreach(required ${X264_LIBRARY} ${FFMPEG_LIBRARIES} ${THIRD_PARTY_INSTALL_DIR}/include/x264.h)
  if(NOT EXISTS ${required})
    message(FATAL_ERROR "third-party build output is missing: ${required}\n"
                        "run build_3rdparty_window.bat (Windows) or 3rdparty/build_3rdparty.sh (Linux) first")
  endif()
endforeach()

# ---- product library ----------------------------------------------------------
add_library(collector_core STATIC
  # util
  src/util/time/TickWaiter.cpp
  # config
  src/config/AppConfig.cpp
  # component
  src/component/StatusBuilder.cpp
  # network
  src/network/HttpStatusSender.cpp
  src/network/ServerUrl.cpp
  src/network/StatusReporter.cpp
  # core
  src/core/UvLoop.cpp
  # pipeline
  src/pipeline/CapturePipeline.cpp
  src/pipeline/FrameClock.cpp
  src/pipeline/FrameSetAssembler.cpp
  src/pipeline/SyncVerifier.cpp
  # source
  src/source/SimulatedSensorSource.cpp
  src/source/CsvSensorSource.cpp
  src/source/FfmpegReader.cpp
  src/source/FileVideoSource.cpp
  # encoder
  src/encoder/X264Encoder.cpp
  # storage
  src/storage/IndexFile.cpp
  src/storage/SegmentWriter.cpp
)
target_include_directories(collector_core SYSTEM PUBLIC
  ${LIBUV_DIR}/include
  ${THIRD_PARTY_INSTALL_DIR}/include
)
# LINK_ONLY: take the library and its system libraries, but keep its headers SYSTEM (above)
target_link_libraries(collector_core PUBLIC
  collector_common
  $<LINK_ONLY:uv_a>
  ${FFMPEG_LIBRARIES}
  ${X264_LIBRARY}
  ${FFMPEG_SYSTEM_LIBRARIES}
  # timeBeginPeriod, for the 1 ms timer the capture threads wait on
  $<$<PLATFORM_ID:Windows>:winmm>
)
target_compile_options(collector_core PRIVATE ${PROJECT_WARNINGS} ${PROJECT_SANITIZER_FLAGS})

# ---- product executable (assembly root) ---------------------------------------
add_executable(collector src/app/main.cpp)
target_link_libraries(collector PRIVATE collector_core)
target_compile_options(collector PRIVATE ${PROJECT_WARNINGS} ${PROJECT_SANITIZER_FLAGS})
target_link_options(collector PRIVATE ${PROJECT_SANITIZER_FLAGS})

# ---- unit tests (never part of the shipped output) ----------------------------
add_subdirectory(${CATCH2_DIR} ${CMAKE_BINARY_DIR}/3rdparty/Catch2 EXCLUDE_FROM_ALL)

add_executable(collector_tests
  tests/AppConfigTest.cpp
  tests/BoundedQueueTest.cpp
  tests/CapturePipelineTest.cpp
  tests/ControlCommandTest.cpp
  tests/CsvSensorSourceTest.cpp
  tests/FileVideoSourceTest.cpp
  tests/FrameClockTest.cpp
  tests/FrameSetAssemblerTest.cpp
  tests/HttpStatusTest.cpp
  tests/IndexFileTest.cpp
  tests/SegmentWriterTest.cpp
  tests/ServerUrlTest.cpp
  tests/SimulatedSensorSourceTest.cpp
  tests/StageQueueTest.cpp
  tests/StatusBuilderTest.cpp
  tests/StatusJsonTest.cpp
  tests/StatusReporterTest.cpp
  tests/SyncVerifierTest.cpp
  tests/UvLoopTest.cpp
  tests/X264EncoderTest.cpp
)
target_link_libraries(collector_tests PRIVATE collector_core status_server_core Catch2::Catch2WithMain)
target_compile_definitions(collector_tests PRIVATE TEST_DATA_DIR="${CMAKE_SOURCE_DIR}/tests/data")
target_compile_options(collector_tests PRIVATE ${PROJECT_WARNINGS} ${PROJECT_SANITIZER_FLAGS})
target_link_options(collector_tests PRIVATE ${PROJECT_SANITIZER_FLAGS})

enable_testing()
add_test(NAME collector_tests COMMAND collector_tests)
set_tests_properties(collector_tests PROPERTIES TIMEOUT 300)
