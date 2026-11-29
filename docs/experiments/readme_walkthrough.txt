== README 2. Build, fresh clone at bd22d0e

== build_3rdparty_window.bat  exit=0  seconds=615
  [1/4] x264 (x264-stable-b35605ac)
  [2/4] FFmpeg (ffmpeg-8.0.1)
  [3/4] OpenCV (opencv-4.14.0)
  [4/4] Copying to /c/cs_walk/repo/3rdparty/_install/windows-x64
  [OK] third-party libraries are in /c/cs_walk/repo/3rdparty/_install/windows-x64
  [OK] Third-party libraries built.

== build_project_window.bat  exit=0  seconds=69
  [1/4] Locating Visual Studio...
  [2/4] Keeping build directory. Use "rebuild" after editing a header if results look stale.
  [3/4] Configuring and building...
  [4/4] Running tests...
  100% tests passed, 0 tests failed out of 1
  [OK] Build and tests passed.

== build_docker_window.bat  exit=0  seconds=17
  [1/2] collection-system-base:0.1.0
  [2/2] collection-system-server:0.1.0
  [OK] Images built. Start them with: docker compose --env-file docker/versions.env up -d

== outputs
  collector.exe  15,799,808 bytes
  status_server.exe  5,759,488 bytes
  collector_tests.exe  17,373,184 bytes
collection-system-server:0.1.0  125MB
collection-system-base:0.1.0  709MB
collection-system-server:latest  119MB
collection-system-base:latest  692MB

== fresh clone at bd22d0e

== 3.1 bash tools/run_integration_test.sh
  [PASS] no queue dropped anything: frames=0 packets=0
  [PASS] ffprobe decodes 150 pictures from ch0_20261130_012434.h264, the index says 150

RESULT: PASS. log: output/integration_test/collector.log, data: output/integration_test/integration_20261130_012434
exit=0

== 3.2 plain: docker compose up, collector 45 s, GET /status, down
 Container repo-server-1 Starting 
 Container repo-server-1 Started 
{"collector_id":"collector01","timestamp":"2026-11-30 01:25:16.487","received_at":"2026-11-29 16:25:16.497","state":"running","target_fps":30,"channel_status":[
collector exit=0
LIFE] status reporter stopped sent_total=4 failed_total=0 retry_total=0
LIFE] mqtt client stopped connect_total=1 lost_total=0 published_total=2 received_total=0
 Network repo_default Removed 

== 3.5 bash tools/make_test_certs.sh
[1/3] CA
[2/3] status server (DNS:localhost,DNS:server,IP:127.0.0.1)
[3/3] broker (DNS:localhost,DNS:broker,IP:127.0.0.1)
[OK] certificates are in certs, valid for 365 days
exit=0

== 3.5 docker compose -f compose.yaml -f compose.tls.yaml up -d
 Container repo-server-1 Starting 
 Container repo-server-1 Started 
-- curl --cacert certs/ca.crt --ssl-no-revoke https://127.0.0.1:8080/status
{"collector_id":"collector01","timestamp":"2026-11-30 01:26:10.358","received_at":"2026-11-29 16:26:10.363","state":"running","target_fps":30,"channel_status":[
-- the same without --cacert (must be refused)
[000] curl_exit=60
-- POST /control stop over https
{"result":"published"} [200]
collector exit=0
[I][01:25:50.337][1508] [app    ][LIFE] collection started channels=4
[I][01:25:50.388][18824] [mqtt   ][NET ] connected broker=ssl://127.0.0.1:8883 client_id=collector01
[I][01:26:14.602][1508] [app    ][CMD ] command stop running=true
[I][01:26:14.749][1508] [app    ][LIFE] collection stopped ok=true reason=none
[I][01:26:40.405][1508] [status ][LIFE] status reporter stopped sent_total=4 failed_total=0 retry_total=0
[I][01:26:40.506][1508] [mqtt   ][LIFE] mqtt client stopped connect_total=1 lost_total=0 published_total=2 received_total=1
 Network repo_default Removed 
