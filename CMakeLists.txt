# 3.18: file(ARCHIVE_EXTRACT), for the MQTT client that is committed as an archive
cmake_minimum_required(VERSION 3.18)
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
set(CATCH2_DIR ${CMAKE_SOURCE_DIR}/3rdparty/Catch2/Catch2-3.11.0)
set(SPDLOG_INCLUDE_DIR ${CMAKE_SOURCE_DIR}/3rdparty/spdlog/include)
set(NLOHMANN_INCLUDE_DIR ${CMAKE_SOURCE_DIR}/3rdparty/nlohmann/include)
set(HTTPLIB_INCLUDE_DIR ${CMAKE_SOURCE_DIR}/3rdparty/cpp-httplib)
set(PAHO_NAME paho.mqtt.c-1.3.16)
set(PAHO_ARCHIVE ${CMAKE_SOURCE_DIR}/3rdparty/paho.mqtt.c/${PAHO_NAME}.tar.gz)

# OFF builds the status server alone, which needs none of the video libraries (docker/server.Dockerfile)
option(BUILD_COLLECTOR "build the collector and the tests" ON)

find_package(Threads REQUIRED)

# libraries built by build_3rdparty_window.bat (Windows) or 3rdparty/build_3rdparty.sh (Linux)
if(WIN32)
  set(THIRD_PARTY_INSTALL_DIR ${CMAKE_SOURCE_DIR}/3rdparty/_install/windows-x64)
else()
  set(THIRD_PARTY_INSTALL_DIR ${CMAKE_SOURCE_DIR}/3rdparty/_install/linux-x64)
endif()

# TLS for the HTTP and the MQTT connections. on Windows OpenSSL is built from the committed
# archive into the install directory; on Linux the one of the system is used (libssl-dev)
if(WIN32)
  if(NOT EXISTS ${THIRD_PARTY_INSTALL_DIR}/lib/libssl.lib)
    message(FATAL_ERROR "third-party build output is missing: ${THIRD_PARTY_INSTALL_DIR}/lib/libssl.lib\n"
                        "run build_3rdparty_window.bat first")
  endif()
  set(OPENSSL_ROOT_DIR ${THIRD_PARTY_INSTALL_DIR})
  set(OPENSSL_USE_STATIC_LIBS TRUE)
endif()
find_package(OpenSSL REQUIRED)

foreach(required
    ${PAHO_ARCHIVE}
    ${HTTPLIB_INCLUDE_DIR}/httplib.h
    ${SPDLOG_INCLUDE_DIR}/spdlog/spdlog.h
    ${NLOHMANN_INCLUDE_DIR}/nlohmann/json.hpp)
  if(NOT EXISTS ${required})
    message(FATAL_ERROR "third-party file is missing: ${required}")
  endif()
endforeach()

# the MQTT client has a CMake build: it is unpacked into the build directory and built with the
# project. only the library sources are taken; the archive also holds tests with symbolic links
set(PAHO_UNPACK_DIR ${CMAKE_BINARY_DIR}/3rdparty/paho-src)
set(PAHO_SOURCE_DIR ${PAHO_UNPACK_DIR}/${PAHO_NAME})
if(NOT EXISTS ${PAHO_SOURCE_DIR}/src/MQTTAsync.h)
  file(ARCHIVE_EXTRACT INPUT ${PAHO_ARCHIVE} DESTINATION ${PAHO_UNPACK_DIR}
    PATTERNS
      ${PAHO_NAME}/CMakeLists.txt
      ${PAHO_NAME}/version.*
      ${PAHO_NAME}/cmake/*
      ${PAHO_NAME}/src/*
  )
endif()
set(PAHO_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(PAHO_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(PAHO_WITH_SSL ON CACHE BOOL "" FORCE)
set(PAHO_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(PAHO_ENABLE_CPACK OFF CACHE BOOL "" FORCE)
set(PAHO_HIGH_PERFORMANCE ON CACHE BOOL "" FORCE)
add_subdirectory(${PAHO_SOURCE_DIR} ${CMAKE_BINARY_DIR}/3rdparty/paho EXCLUDE_FROM_ALL)

# ---- shared by the collector and the status server -----------------------------
add_library(collector_common STATIC
  # util
  src/util/log/Logger.cpp
  src/util/time/TimeText.cpp
  src/util/BufferPool.cpp
  src/util/ServerUrl.cpp
  # network
  src/network/MqttClient.cpp
  # protocol
  src/protocol/ControlCommand.cpp
  src/protocol/StatusJson.cpp
)
target_include_directories(collector_common PUBLIC src)
target_include_directories(collector_common SYSTEM PUBLIC
  ${SPDLOG_INCLUDE_DIR}
  ${NLOHMANN_INCLUDE_DIR}
  ${HTTPLIB_INCLUDE_DIR}
  ${PAHO_SOURCE_DIR}/src
)
target_link_libraries(collector_common PUBLIC
  Threads::Threads
  # LINK_ONLY: take the library and its system libraries, but keep its headers SYSTEM (above)
  # the variant with TLS: it speaks plain MQTT as well
  $<LINK_ONLY:paho-mqtt3as-static>
  OpenSSL::SSL
  OpenSSL::Crypto
  # certificate store, for OpenSSL and the HTTP library
  $<$<PLATFORM_ID:Windows>:crypt32>
  # sockets, for the HTTP library
  $<$<PLATFORM_ID:Windows>:ws2_32>
)
target_compile_definitions(collector_common PUBLIC
  # every translation unit that includes the HTTP library must agree on this
  CPPHTTPLIB_OPENSSL_SUPPORT
  $<$<PLATFORM_ID:Windows>:NOMINMAX>
  $<$<PLATFORM_ID:Windows>:WIN32_LEAN_AND_MEAN>
)
target_compile_options(collector_common PRIVATE ${PROJECT_WARNINGS} ${PROJECT_SANITIZER_FLAGS})

# ---- status server (assignment 3.6) ---------------------------------------------
# the database of the status history: two files of the SQLite amalgamation, unpacked into the build
# directory and built with the project. no extension loading (no libdl), no double-quoted strings
set(SQLITE_NAME sqlite-amalgamation-3540100)
set(SQLITE_ARCHIVE ${CMAKE_SOURCE_DIR}/3rdparty/sqlite/${SQLITE_NAME}.zip)
if(NOT EXISTS ${SQLITE_ARCHIVE})
  message(FATAL_ERROR "third-party file is missing: ${SQLITE_ARCHIVE}")
endif()
set(SQLITE_UNPACK_DIR ${CMAKE_BINARY_DIR}/3rdparty/sqlite-src)
set(SQLITE_SOURCE_DIR ${SQLITE_UNPACK_DIR}/${SQLITE_NAME})
if(NOT EXISTS ${SQLITE_SOURCE_DIR}/sqlite3.c)
  file(ARCHIVE_EXTRACT INPUT ${SQLITE_ARCHIVE} DESTINATION ${SQLITE_UNPACK_DIR}
    PATTERNS
      ${SQLITE_NAME}/sqlite3.c
      ${SQLITE_NAME}/sqlite3.h
  )
endif()
add_library(sqlite3_static STATIC ${SQLITE_SOURCE_DIR}/sqlite3.c)
target_include_directories(sqlite3_static SYSTEM PUBLIC ${SQLITE_SOURCE_DIR})
target_compile_definitions(sqlite3_static PRIVATE
  SQLITE_THREADSAFE=1
  SQLITE_OMIT_LOAD_EXTENSION
  SQLITE_DQS=0
)
if(MSVC)
  target_compile_options(sqlite3_static PRIVATE /w)
else()
  target_compile_options(sqlite3_static PRIVATE -w)
endif()

add_library(status_server_core STATIC
  src/server/SqliteStatusHistory.cpp
  src/server/StatusServer.cpp
)
target_link_libraries(status_server_core PUBLIC collector_common)
target_link_libraries(status_server_core PRIVATE sqlite3_static)
target_compile_options(status_server_core PRIVATE ${PROJECT_WARNINGS} ${PROJECT_SANITIZER_FLAGS})

add_executable(status_server src/server/main.cpp)
target_link_libraries(status_server PRIVATE status_server_core)
target_compile_options(status_server PRIVATE ${PROJECT_WARNINGS} ${PROJECT_SANITIZER_FLAGS})
target_link_options(status_server PRIVATE ${PROJECT_SANITIZER_FLAGS})

if(NOT BUILD_COLLECTOR)
  return()
endif()

# libcurl, the second HTTP client of the collector (status.http_client). it has a CMake build and
# is unpacked and built like the MQTT client: HTTP and HTTPS only, TLS from the OpenSSL above,
# nothing else of the system
set(CURL_NAME curl-8.23.0)
set(CURL_ARCHIVE ${CMAKE_SOURCE_DIR}/3rdparty/curl/${CURL_NAME}.tar.xz)
if(NOT EXISTS ${CURL_ARCHIVE})
  message(FATAL_ERROR "third-party file is missing: ${CURL_ARCHIVE}")
endif()
set(CURL_UNPACK_DIR ${CMAKE_BINARY_DIR}/3rdparty/curl-src)
set(CURL_SOURCE_DIR ${CURL_UNPACK_DIR}/${CURL_NAME})
if(NOT EXISTS ${CURL_SOURCE_DIR}/include/curl/curl.h)
  file(ARCHIVE_EXTRACT INPUT ${CURL_ARCHIVE} DESTINATION ${CURL_UNPACK_DIR}
    PATTERNS
      ${CURL_NAME}/CMakeLists.txt
      ${CURL_NAME}/CMake/*
      ${CURL_NAME}/include/*
      ${CURL_NAME}/lib/*
      ${CURL_NAME}/scripts/*
      ${CURL_NAME}/libcurl.pc.in
      ${CURL_NAME}/curl-config.in
      ${CURL_NAME}/COPYING
  )
endif()
set(BUILD_CURL_EXE OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_LIBCURL_DOCS OFF CACHE BOOL "" FORCE)
set(BUILD_MISC_DOCS OFF CACHE BOOL "" FORCE)
set(ENABLE_CURL_MANUAL OFF CACHE BOOL "" FORCE)
set(CURL_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
# HTTP and HTTPS only
foreach(protocol DICT FILE FTP GOPHER IMAP IPFS LDAP LDAPS MQTT POP3 RTSP SMB SMTP TELNET TFTP WEBSOCKETS)
  set(CURL_DISABLE_${protocol} ON CACHE BOOL "" FORCE)
endforeach()
# with Perl the build of curl also wants its manual pages, which are not unpacked
set(CMAKE_DISABLE_FIND_PACKAGE_Perl TRUE)
set(CURL_USE_OPENSSL ON CACHE BOOL "" FORCE)
set(CURL_USE_SCHANNEL OFF CACHE BOOL "" FORCE)
set(CURL_USE_LIBPSL OFF CACHE BOOL "" FORCE)
set(CURL_USE_LIBSSH2 OFF CACHE BOOL "" FORCE)
set(USE_LIBIDN2 OFF CACHE BOOL "" FORCE)
set(USE_WIN32_IDN OFF CACHE BOOL "" FORCE)
set(USE_NGHTTP2 OFF CACHE BOOL "" FORCE)
set(CURL_ZLIB OFF CACHE STRING "" FORCE)
set(CURL_BROTLI OFF CACHE STRING "" FORCE)
set(CURL_ZSTD OFF CACHE STRING "" FORCE)
# the CA comes from the settings (tls.ca_file), never from a bundle found on the build machine
set(CURL_CA_BUNDLE none CACHE STRING "" FORCE)
set(CURL_CA_PATH none CACHE STRING "" FORCE)
add_subdirectory(${CURL_SOURCE_DIR} ${CMAKE_BINARY_DIR}/3rdparty/curl EXCLUDE_FROM_ALL)
unset(CMAKE_DISABLE_FIND_PACKAGE_Perl)

# ccap, the second camera library of the collector (capture.channels[].backend). unpacked and
# built like the two above: the camera only, without its file playback, writer, tools and tests
set(CCAP_NAME CameraCapture-1.7.4)
set(CCAP_ARCHIVE ${CMAKE_SOURCE_DIR}/3rdparty/ccap/ccap-1.7.4.tar.gz)
if(NOT EXISTS ${CCAP_ARCHIVE})
  message(FATAL_ERROR "third-party file is missing: ${CCAP_ARCHIVE}")
endif()
set(CCAP_UNPACK_DIR ${CMAKE_BINARY_DIR}/3rdparty/ccap-src)
set(CCAP_SOURCE_DIR ${CCAP_UNPACK_DIR}/${CCAP_NAME})
if(NOT EXISTS ${CCAP_SOURCE_DIR}/include/ccap.h)
  file(ARCHIVE_EXTRACT INPUT ${CCAP_ARCHIVE} DESTINATION ${CCAP_UNPACK_DIR}
    PATTERNS
      ${CCAP_NAME}/CMakeLists.txt
      ${CCAP_NAME}/include/*
      ${CCAP_NAME}/src/*
      ${CCAP_NAME}/LICENSE
  )
endif()
set(CCAP_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(CCAP_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CCAP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(CCAP_BUILD_CLI OFF CACHE BOOL "" FORCE)
set(CCAP_BUILD_CLI_STANDALONE OFF CACHE BOOL "" FORCE)
set(CCAP_INSTALL OFF CACHE BOOL "" FORCE)
set(CCAP_ENABLE_FILE_PLAYBACK OFF CACHE BOOL "" FORCE)
set(CCAP_ENABLE_VIDEO_WRITER OFF CACHE BOOL "" FORCE)
add_subdirectory(${CCAP_SOURCE_DIR} ${CMAKE_BINARY_DIR}/3rdparty/ccap EXCLUDE_FROM_ALL)

foreach(required ${CATCH2_DIR}/CMakeLists.txt)
  if(NOT EXISTS ${required})
    message(FATAL_ERROR "third-party file is missing: ${required}")
  endif()
endforeach()

# x264 and FFmpeg have no CMake build. build_3rdparty_window.bat (Windows) or
# 3rdparty/build_3rdparty.sh (Linux) builds them from the committed archives into _install/
if(WIN32)
  set(X264_LIBRARY ${THIRD_PARTY_INSTALL_DIR}/lib/libx264.lib)
  set(FFMPEG_SYSTEM_LIBRARIES ws2_32 secur32 bcrypt)
  # order matters for static linking: a library comes before the ones it uses
  set(OPENCV_LIBRARIES
    ${THIRD_PARTY_INSTALL_DIR}/lib/opencv_videoio4140.lib
    ${THIRD_PARTY_INSTALL_DIR}/lib/opencv_imgcodecs4140.lib
    ${THIRD_PARTY_INSTALL_DIR}/lib/opencv_imgproc4140.lib
    ${THIRD_PARTY_INSTALL_DIR}/lib/opencv_core4140.lib
    ${THIRD_PARTY_INSTALL_DIR}/lib/zlib.lib
  )
  # Media Foundation and DirectShow, the camera backends of OpenCV on Windows
  set(OPENCV_SYSTEM_LIBRARIES mf mfplat mfreadwrite mfuuid d3d11 strmiids ole32 oleaut32 uuid)
else()
  set(X264_LIBRARY ${THIRD_PARTY_INSTALL_DIR}/lib/libx264.a)
  set(FFMPEG_SYSTEM_LIBRARIES m pthread dl)
  set(OPENCV_LIBRARIES
    ${THIRD_PARTY_INSTALL_DIR}/lib/libopencv_videoio.a
    ${THIRD_PARTY_INSTALL_DIR}/lib/libopencv_imgcodecs.a
    ${THIRD_PARTY_INSTALL_DIR}/lib/libopencv_imgproc.a
    ${THIRD_PARTY_INSTALL_DIR}/lib/libopencv_core.a
    # Motion-JPEG from a V4L2 camera
    ${THIRD_PARTY_INSTALL_DIR}/lib/liblibjpeg-turbo.a
    ${THIRD_PARTY_INSTALL_DIR}/lib/libzlib.a
  )
  set(OPENCV_SYSTEM_LIBRARIES pthread dl)
endif()
# order matters for static linking: a library comes before the ones it uses
set(FFMPEG_LIBRARIES
  ${THIRD_PARTY_INSTALL_DIR}/lib/libavformat.a
  ${THIRD_PARTY_INSTALL_DIR}/lib/libavcodec.a
  ${THIRD_PARTY_INSTALL_DIR}/lib/libswscale.a
  ${THIRD_PARTY_INSTALL_DIR}/lib/libavutil.a
)
foreach(required ${X264_LIBRARY} ${FFMPEG_LIBRARIES} ${OPENCV_LIBRARIES}
    ${THIRD_PARTY_INSTALL_DIR}/include/x264.h ${THIRD_PARTY_INSTALL_DIR}/include/opencv2/videoio.hpp)
  if(NOT EXISTS ${required})
    message(FATAL_ERROR "third-party build output is missing: ${required}\n"
                        "run build_3rdparty_window.bat (Windows) or 3rdparty/build_3rdparty.sh (Linux) first")
  endif()
endforeach()

# ---- product library ----------------------------------------------------------
add_library(collector_core STATIC
  # util
  src/util/time/TickWaiter.cpp
  # app
  src/app/CollectorController.cpp
  src/app/ControlDispatcher.cpp
  src/app/ControlFlow.cpp
  # config
  src/config/AppConfig.cpp
  # component
  src/component/StatusBuilder.cpp
  # network
  src/network/CurlStatusSender.cpp
  src/network/HttpStatusSender.cpp
  src/network/MqttStatusSender.cpp
  src/network/StatusReporter.cpp
  # pipeline
  src/pipeline/CapturePipeline.cpp
  src/pipeline/CaptureStage.cpp
  src/pipeline/DrainReporter.cpp
  src/pipeline/ChannelPlan.cpp
  src/pipeline/EncodeStage.cpp
  src/pipeline/EncoderGroup.cpp
  src/pipeline/StageContext.cpp
  src/pipeline/StoreStage.cpp
  src/pipeline/FrameClock.cpp
  src/pipeline/FrameSetAssembler.cpp
  src/pipeline/SyncVerifier.cpp
  src/pipeline/TickTrigger.cpp
  # sensor
  src/sensor/SensorCollector.cpp
  # source
  src/source/SimulatedSensorSource.cpp
  src/source/CcapCameraDevice.cpp
  src/source/CsvSensorSource.cpp
  src/source/FfmpegReader.cpp
  src/source/FileVideoSource.cpp
  src/source/NetworkStreamVideoSource.cpp
  src/source/OpenCvCameraDevice.cpp
  src/source/JitterBufferVideoSource.cpp
  src/source/ReadAheadVideoSource.cpp
  src/source/WebcamVideoSource.cpp
  # encoder
  src/encoder/FfmpegEncoder.cpp
  src/encoder/X264Encoder.cpp
  # storage
  src/storage/IndexFile.cpp
  src/storage/UnlockedFile.cpp
  src/storage/NativeSegmentFile.cpp
  src/storage/SegmentWriter.cpp
  src/storage/SensorFileWriter.cpp
  src/storage/DiskGuard.cpp
)
target_include_directories(collector_core SYSTEM PUBLIC
  ${CURL_SOURCE_DIR}/include
  ${CCAP_SOURCE_DIR}/include
  ${THIRD_PARTY_INSTALL_DIR}/include
)
# LINK_ONLY: take the library and its system libraries, but keep its headers SYSTEM (above)
target_link_libraries(collector_core PUBLIC
  collector_common
  $<LINK_ONLY:libcurl_static>
  $<LINK_ONLY:ccap>
  ${FFMPEG_LIBRARIES}
  ${X264_LIBRARY}
  ${OPENCV_LIBRARIES}
  ${FFMPEG_SYSTEM_LIBRARIES}
  ${OPENCV_SYSTEM_LIBRARIES}
  # timeBeginPeriod, for the 1 ms timer the capture threads wait on
  $<$<PLATFORM_ID:Windows>:winmm>
)
# libcurl is linked statically: its headers must not declare the functions as imported
target_compile_definitions(collector_core PUBLIC CURL_STATICLIB)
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
  tests/BufferPoolTest.cpp
  tests/CapturePipelineTest.cpp
  tests/CapturePipelineStartTest.cpp
  tests/CollectorControllerTest.cpp
  tests/ControlCommandTest.cpp
  tests/ControlFlowTest.cpp
  tests/CurlStatusSenderTest.cpp
  tests/CsvSensorSourceTest.cpp
  tests/ChannelPlanTest.cpp
  tests/EncodeStageTest.cpp
  tests/EncoderGroupTest.cpp
  tests/FileVideoSourceTest.cpp
  tests/FrameBufferExperimentTest.cpp
  tests/FrameClockTest.cpp
  tests/FrameSetAssemblerTest.cpp
  tests/HttpStatusTest.cpp
  tests/IndexFileTest.cpp
  tests/UnlockedFileTest.cpp
  tests/LockFreeStageQueueTest.cpp
  tests/LoggerTest.cpp
  tests/MqttClientTest.cpp
  tests/NetworkStreamVideoSourceTest.cpp
  tests/JitterBufferVideoSourceTest.cpp
  tests/ReadAheadVideoSourceTest.cpp
  tests/NativeSegmentFileTest.cpp
  tests/SegmentWriterTest.cpp
  tests/SensorCollectorTest.cpp
  tests/SensorFileWriterTest.cpp
  tests/DiskGuardTest.cpp
  tests/ServerUrlTest.cpp
  tests/SimulatedSensorSourceTest.cpp
  tests/StageQueueFactoryTest.cpp
  tests/StageQueueTest.cpp
  tests/StatusBuilderTest.cpp
  tests/StoreStageTest.cpp
  tests/StatusHistoryTest.cpp
  tests/StatusJsonTest.cpp
  tests/StatusReporterTest.cpp
  tests/StatusServerLoadTest.cpp
  tests/SyncVerifierTest.cpp
  tests/TlsStatusTest.cpp
  tests/TickTriggerTest.cpp
  tests/TickWaiterTest.cpp
  tests/WebcamVideoSourceTest.cpp
  tests/X264EncoderTest.cpp
  tests/FfmpegEncoderTest.cpp
)
target_link_libraries(collector_tests PRIVATE collector_core status_server_core Catch2::Catch2WithMain)
target_compile_definitions(collector_tests PRIVATE TEST_DATA_DIR="${CMAKE_SOURCE_DIR}/tests/data")
target_compile_options(collector_tests PRIVATE ${PROJECT_WARNINGS} ${PROJECT_SANITIZER_FLAGS})
target_link_options(collector_tests PRIVATE ${PROJECT_SANITIZER_FLAGS})

enable_testing()
add_test(NAME collector_tests COMMAND collector_tests)
set_tests_properties(collector_tests PROPERTIES TIMEOUT 300)
