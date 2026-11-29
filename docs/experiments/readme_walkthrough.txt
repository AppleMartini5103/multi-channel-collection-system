== README 2. Build, fresh clone at daa907a

== build_3rdparty_window.bat  exit=0  seconds=279
  [1/4] x264 (x264-stable-b35605ac)
  [2/4] FFmpeg (ffmpeg-8.0.1)
  [3/4] OpenCV (opencv-4.14.0)
  [4/4] Copying to /c/cs_walk/repo/3rdparty/_install/windows-x64
  [OK] third-party libraries are in /c/cs_walk/repo/3rdparty/_install/windows-x64
  [OK] Third-party libraries built.

== build_project_window.bat  exit=0  seconds=82
  [1/4] Locating Visual Studio...
  [2/4] Keeping build directory. Use "rebuild" after editing a header if results look stale.
  [3/4] Configuring and building...
  -- Performing Test CMAKE_HAVE_LIBC_PTHREAD - Failed
  -- Performing Test UV_LINT_NO_UNUSED_PARAMETER - Failed
  -- Performing Test UV_LINT_STRICT_PROTOTYPES - Failed
  -- Performing Test UV_LINT_EXTRA - Failed
  -- Performing Test UV_F_STRICT_ALIASING - Failed
  [4/4] Running tests...
  100% tests passed, 0 tests failed out of 1
  [OK] Build and tests passed.

== build_docker_window.bat  exit=1  seconds=20
  [1/2] collection-system-base:0.1.0
  [2/2] collection-system-server:0.1.0
  #15 1.088 FAILED: CMakeFiles/collector_common.dir/src/network/ServerUrl.cpp.o 
  #15 12.27 ninja: build stopped: subcommand failed.
  12.27 ninja: build stopped: subcommand failed.
  ERROR: failed to build: failed to solve: process "/bin/sh -c cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_COLLECTOR=OFF     && cmake --build build --target status_server" did not complete successfully: exit code: 1
  [ERROR] Server image build failed.
------
 > [build  9/10] RUN cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_COLLECTOR=OFF     && cmake --build build --target status_server:
1.150 [8/36] Building C object 3rdparty/paho/src/CMakeFiles/common_obj_static.dir/MQTTPacketOut.c.o
1.235 [9/36] Building C object 3rdparty/paho/src/CMakeFiles/common_obj_static.dir/Tree.c.o
1.247 [10/36] Building C object 3rdparty/paho/src/CMakeFiles/common_obj_static.dir/MQTTPacket.c.o
3.751 [11/36] Building CXX object CMakeFiles/status_server.dir/src/server/main.cpp.o
3.776 [12/36] Building CXX object CMakeFiles/collector_common.dir/src/protocol/ControlCommand.cpp.o
3.845 [13/36] Building CXX object CMakeFiles/collector_common.dir/src/network/MqttClient.cpp.o
4.316 [14/36] Building CXX object CMakeFiles/collector_common.dir/src/protocol/StatusJson.cpp.o
6.704 [15/36] Building CXX object CMakeFiles/collector_common.dir/src/util/log/Logger.cpp.o
12.27 [16/36] Building CXX object CMakeFiles/status_server_core.dir/src/server/StatusServer.cpp.o
12.27 ninja: build stopped: subcommand failed.
------

 [33m1 warning found (use docker --debug to expand):
[0m - InvalidDefaultArgInFrom: Default value for ARG collection-system-base:${VERSION} results in empty or invalid base image name (line 8)
server.Dockerfile:19
--------------------
  18 |     # the server needs none of the video libraries: BUILD_COLLECTOR=OFF leaves them out
  19 | >>> RUN cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_COLLECTOR=OFF \
  20 | >>>     && cmake --build build --target status_server
  21 |     
--------------------
ERROR: failed to build: failed to solve: process "/bin/sh -c cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_COLLECTOR=OFF     && cmake --build build --target status_server" did not complete successfully: exit code: 1
[ERROR] Server image build failed.

== outputs
  collector.exe  10,793,472 bytes
  status_server.exe  784,384 bytes
  collector_tests.exe  12,297,216 bytes
collection-system-server:0.1.0  119MB
collection-system-server:latest  119MB
collection-system-base:0.1.0  692MB
collection-system-base:latest  692MB

== 3.1 bash tools/run_integration_test.sh
running build/collector.exe for 15 s (4 channels, segment 5 s) ...
checks
  [PASS] collector exit code is 0 (was 0)
  [PASS] frame sets were verified: 447 (at least 405 expected)
  [PASS] every set is synchronized: locked=447 verified=447 rejected=0
  [PASS] worst offset between channels is 352 us (limit 2000 us)
  [PASS] session folder exists: output/integration_test/integration_20261130_003224
  [PASS] channel 0 has 3 video files (at least 3 expected)
  [PASS] channel 1 has 3 video files (at least 3 expected)
  [PASS] channel 2 has 3 video files (at least 3 expected)
  [PASS] channel 3 has 3 video files (at least 3 expected)
  [PASS] index.csv lists every video file: rows=12 files=12
  [PASS] every video file starts with a keyframe: 12 of 12
  [PASS] sensor readings are split into 3 files (at least 3 expected)
  [PASS] sensor rows: 151 (at least 135 expected at 100 ms)
  [PASS] sensor row numbers run on through the files: last=151 rows=151
  [PASS] every sensor file has the header row: 3 of 3
  [PASS] no queue dropped anything: frames=0 packets=0
  [PASS] ffprobe decodes 150 pictures from ch0_20261130_003224.h264, the index says 150

RESULT: PASS. log: output/integration_test/collector.log, data: output/integration_test/integration_20261130_003224
exit=0

== 3.2 bash tools/make_test_video.sh 4 60 30 output/testvideo
[1/4] output/testvideo/ch0_1920x1080_30fps_60s.mp4
[2/4] output/testvideo/ch1_1920x1080_30fps_60s.mp4
[3/4] output/testvideo/ch2_1920x1080_30fps_60s.mp4
[4/4] output/testvideo/ch3_1920x1080_30fps_60s.mp4
[OK] 4 files in output/testvideo
exit=0

== 3.2 docker compose --env-file docker/versions.env up -d
 Container repo-broker-1 Starting 
 Container repo-broker-1 Started 
 Container repo-server-1 Starting 
 Container repo-server-1 Started 
exit=0

== 3.2 build\collector.exe --config config\collector.example.json --duration 200   (in the background)

== 3.4 curl http://127.0.0.1:8080/status   (45 s into the run)
{"collector_id":"collector01","timestamp":"2026-11-30 00:33:43.866","received_at":"2026-11-29 15:33:43.869","state":"running","target_fps":30,"channel_status":[{"id":0,"fps":30.0,"queue_length":0},{"id":1,"fps":30.0,"queue_length":0},{"id":2,"fps":30.0,"queue_length":0},{"id":3,"fps":30.0,"queue_length":0}],"sync_status":{"max_offset_ms":0.09,"locked":true},"sensor_status":{"temperature":64.88,"hu

== 3.4 control commands
{"result":"published"} [200]
"state":"stopped"
{"result":"published"} [200]
{"result":"published"} [200]
"state":"running"
"channel_status":[{"id":0,"fps":18.5,"queue_length":0},{"id":1,"fps":18.5,"queue_length":0},{"id":2,"fps":18.5,"queue_length":0}]
collector exit=0

== collector log, key lines
[I][00:33:03.863][324] [app    ][LIFE] collection started channels=4
[I][00:33:03.867][24004] [mqtt   ][NET ] connected broker=tcp://127.0.0.1:1883 client_id=collector01
[I][00:33:49.069][324] [app    ][CMD ] command stop running=true
[I][00:33:49.240][324] [app    ][LIFE] collection stopped ok=true reason=none
[I][00:34:11.243][324] [app    ][CMD ] command set_channels count=3 before=4
[I][00:34:11.354][324] [app    ][CMD ] command start
[I][00:34:11.354][324] [app    ][LIFE] collection started channels=3
[I][00:36:23.983][324] [app    ][LIFE] collection stopped ok=true reason=none
AT] sync verified=3970 locked=3970 rejected=0 last_offset_us=220 worst_offset_us=798 last_locked=true
AT] trigger delayed_ticks=12 unwaited_ticks=0

== stored
collector01_20261130_003304
collector01_20261130_003411

== 3.2 docker compose --env-file docker/versions.env down
 Network repo_default Removing 
 Network repo_default Removed 
exit=0
