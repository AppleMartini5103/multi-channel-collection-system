# Build, run and measurements

How to build and run the collection system, what it stores, and what was measured on it. The structure
and the reasons behind it are in the system design document, [README.md](../README.md); the full
record of every design decision is in [design.md](design.md), and every measurement in
[experiments/README.md](experiments/README.md).

Commands are run from the repository root.

## 0. Results in short

Measured at the assignment's condition (4 channels, 1920x1080, 30 fps, preset `veryfast`, 300 s):

| | |
|---|---|
| Frame sets | **8,993 verified, 8,993 within 2 ms, 0 rejected** |
| Worst offset between channels | **0.627 ms** against a limit of 2 ms |
| CPU | **2.44 cores** on average, about 30% of the 8-core machine |
| Memory | **1,873 MB** peak working set |
| Queue drops | 0 frames, 0 packets |

One hour at the same condition: 107,995 frame sets, 107,993 within 2 ms, worst offset 0.434 ms,
2 sets rejected because one channel's read outlasted the wait limit (section 5.3).

A one-hour soak of the whole system (collector, status server and broker; the input made from a
camera recording): 107,995 frame sets, 107,990 within 2 ms, worst offset 0.443 ms, no queue drop, no
write failure, 360 status messages sent and none failed, memory level after the first quarter of an
hour (section 9). Built and tested on Windows 11 and on Ubuntu 24.04.

The first design let every channel wake on its own timer and lost 4 frame sets in 215 s with a worst
offset of 5.198 ms. Section 5 describes how the cause was found and what replaced it.

---

## 1. Overview

Three programs take part.

```text
 collector  ------ HTTP POST /status ------>  status_server  <---- GET /status, POST /control ---- operator
     ^  |                                           |
     |  +---- MQTT video/status ---->  broker  <----+---- MQTT video/control
     +------- MQTT video/control <---  (Mosquitto)
```

| Program | Role | Runs as |
|---|---|---|
| `collector` | the collection system itself | a native executable |
| `status_server` | stores the status, answers queries, relays commands | a Docker container, or native |
| MQTT broker | Eclipse Mosquitto 2.0.22 | a Docker container |

| Requirement | How it is met |
|---|---|
| Video capture | `IVideoSource` with `FileVideoSource` (MP4, AVI), `WebcamVideoSource` (OpenCV), `NetworkStreamVideoSource` (RTSP, HLS) |
| Frame synchronization | one trigger thread releases every capture thread at the tick; only sets within 2 ms are encoded |
| Encoding | libx264, Annex B stream in `.h264` files |
| Interval storage | video and sensor data both start a new file per interval (180 s by default) |
| Sensors | `ISensorSource` with `CsvSensorSource` and `SimulatedSensorSource` (`std::mt19937`) |
| Pipeline | capture threads -> encode thread -> store thread over bounded queues; `std::future` carries the end and the exception of each thread |
| Status | one status per 20 s, sent by HTTP POST and published to `video/status` |
| Control | `video/control`: `start`, `stop`, `set_channels` |
| Status server | `POST /status`, `GET /status`, `POST /control`, an OpenAPI specification and Dockerfiles; with `--db` every status is kept in a SQLite file and `GET /status/history` hands them out |

---

## 2. Build

### Requirements (Windows 11 x64)

| | |
|---|---|
| Compiler | Visual Studio 2022 Build Tools with the C++ workload. CMake and Ninja ship with it |
| For x264 and FFmpeg | MSYS2 in `C:\msys64` with `pacman -S --needed make nasm diffutils pkgconf` |
| For OpenSSL | a Windows Perl: `winget install StrawberryPerl.StrawberryPerl` |
| For the server and the broker | Docker Desktop. Not needed to run the collector alone |
| For 1080p test video | the `ffmpeg` command. Not needed for the small samples in the repository |

Every third-party library is pinned and committed under `3rdparty/`. Nothing is downloaded during a
build.

### Three commands

```bat
build_3rdparty_window.bat         REM x264, FFmpeg, OpenCV, OpenSSL. once, about ten minutes
build_project_window.bat          REM configure, build, run the unit tests
build_docker_window.bat           REM base image, then the status server image. "collector" adds its image
```

Outputs:

```text
build\collector.exe               the collector
build\status_server.exe           the status server, native
build\collector_tests.exe         test runner
collection-system-server:0.1.0    the status server image
```

The scripts find Visual Studio with `vswhere` and enter the x64 developer environment themselves, so
they run from an ordinary prompt (cmd or PowerShell; not from inside Git Bash, whose environment
confuses the MSYS2 shell the script starts). x264 and FFmpeg are built in `C:\cs3p` and then copied into
`3rdparty/_install/`, because their make files do not survive a path with spaces.

`build_project_window.bat` configures and builds under code page 65001 and puts the console back
afterwards. The compiler writes its "including file" notes in the code page of the console, and Ninja
knows which headers a source depends on only from those notes; a build under another code page than
the configure records no header and then misses header edits. A `build\` folder the script did not
configure is made again once. Running `cmake --build build` by hand is safe only from a console under
the same code page (`chcp 65001`).

### Linux (Ubuntu 24.04 x64)

```bash
sudo apt-get install -y build-essential cmake ninja-build nasm pkg-config libssl-dev
3rdparty/build_3rdparty.sh     # x264, FFmpeg, OpenCV into 3rdparty/_install/linux-x64
./build_project_linux.sh        # configure, build, run the tests
./build_docker_linux.sh         # the images of the status server. "collector" adds its image
```

Built with GCC 13.3 and `-Wall -Wextra -Wpedantic -Werror`; the unit tests and
`tools/run_integration_test.sh` pass there. Two things differ from Windows:

- The capture threads ask for real-time scheduling. Without the right to it the collector logs
  `thread priority not raised` and runs on, but under load the threads are woken late and sets are
  lost. One line gives the right, effective at the next login:
  `echo '<user> - rtprio 20' | sudo tee /etc/security/limits.d/99-collector-rtprio.conf`
- A V4L2 camera is read as Motion-JPEG, the format in which a USB camera offers its full size and
  rate. A user in the `video` group may open it. This holds for `backend: opencv`, the default.
  With `backend: ccap` the camera is opened in the format it was left in, so set it first:
  `v4l2-ctl -d /dev/video0 --set-fmt-video=width=1920,height=1080,pixelformat=MJPG`
  (`docs/experiments` section 25.9).

Section 10 says what the Linux machine at hand could and could not carry.

---

## 3. Run

### 3.1 The shortest run: the integration test

It runs the real collector for 15 seconds on the sample video and the sample sensor file in the
repository and checks what was stored and what was logged. Git Bash or a Linux shell:

```bash
bash tools/run_integration_test.sh
```

```text
  [PASS] collector exit code is 0 (was 0)
  [PASS] frame sets were verified: 447 (at least 405 expected)
  [PASS] every set is synchronized: locked=447 verified=447 rejected=0
  [PASS] worst offset between channels is 139 us (limit 2000 us)
  [PASS] channel 0 has 3 video files (at least 3 expected)
  ...
  [PASS] sensor row numbers run on through the files: last=150 rows=150
  [PASS] no queue dropped anything: frames=0 packets=0
  [PASS] ffprobe decodes 150 pictures from ch0_20261130_000207.h264, the index says 150
RESULT: PASS
```

All 17 checks are in [experiments/integration_test.txt](experiments/integration_test.txt).

### 3.2 The assignment's condition: 4 channels, 1920x1080, 30 fps

```bash
bash tools/make_test_video.sh 4 60 30 output/testvideo      # one 60 s file per channel, replayed in a loop
```

```bat
docker compose --env-file docker/versions.env up -d
build\collector.exe --config config\collector.example.json --duration 200
docker compose --env-file docker/versions.env down
```

The collector also has an image, behind a compose profile so that the default commands above stay
as they are. The image builds x264, FFmpeg and OpenCV inside the container (about 100 s of the
build on the machine it was made on) and reads video files, network streams and the sensor inputs;
a webcam is not passed into the container. `config/collector.docker.example.json` is the example
configuration with the paths and addresses of the containers: the input files under `/video`
(mounted from `output/testvideo`), the output under `/data` (the volume `collector-data`), the
server at `http://server:8080` and the broker at `tcp://broker:1883`. `compose.yaml` gives the
container `cap_add: SYS_NICE` and `ulimits: rtprio: 20`, the right to raise its thread priorities
(user decision 2026-12-31).

```bat
build_docker_window.bat collector
docker compose --env-file docker/versions.env --profile collector up -d
docker compose --env-file docker/versions.env --profile collector logs collector
docker compose --env-file docker/versions.env --profile collector down
```

Verified on 2026-12-31 with Docker Desktop on Windows, before `compose.yaml` gave that right: four 1920x1080 files at 30 fps for 60 s gave
1,795 sets, none rejected, worst offset 0.222 ms; `stop` and `start` through `POST /control`
worked, and the container ended with exit code 0.

On the Linux PC the same run gave 1,795 sets with one rejected (offset 2.359 ms); the thread
priorities were not raised. With `cap_add: SYS_NICE` and `ulimits: rtprio: 20` in `compose.yaml`
none of 1,794 sets was rejected and the priorities were raised (`docs/experiments` section 35.3).

Without `--duration` the collector runs until Ctrl+C. To collect without a server and a broker, set
`status.server_url` and `mqtt.broker_url` to empty strings.

### 3.3 What is stored

```text
output/
└── collector01_20261129_215346/            one folder per start: {collector_id}_{YYYYMMDD_HHMMSS}
    ├── ch0_20261129_215346.h264            channel 0, first interval
    ├── ch0_20261129_215646.h264            channel 0, second interval, three minutes later
    ├── ch1_20261129_215346.h264
    ├── ...
    ├── sensor_20261129_215346.csv          sensor readings, the same intervals
    ├── sensor_20261129_215646.csv
    └── index.csv                           one row per closed video file
```

```text
no,time,temperature,humidity,acceleration
1,2026-11-29 21:53:46.828,84.88,23.61,-4.05
2,2026-11-29 21:53:46.927,8.49,66.97,17.07
```

`no` runs on through the files of a session. Both programs also write their log next to where they are started, `logs/collector.log` and
`logs/status_server.log`, rotated at 5 MiB and kept to three files.

With `sync.rejected_set` set to `store` the folder also holds `unlocked.csv`: one row for every set that
failed the sync verdict and was stored all the same, with its tick, the verdict, the offset and the
channels that were stored. Without it such sets are dropped and the file is not made.

`index.csv` records, per file, the interval, the
channel, the first and last capture tick, the packet count, the size, and whether the file starts
with a keyframe. Every file does, so each can be played on its own. Interval boundaries are counted
in capture ticks, not in the time the store thread happens to run, so the video and the sensor files
change at the same boundary.

### 3.4 Status and control

```bash
curl http://127.0.0.1:8080/status
```

```json
{"collector_id":"collector01","timestamp":"2026-11-29 21:57:06.729","received_at":"2026-11-29 12:57:06.731",
 "state":"running","target_fps":30,
 "channel_status":[{"id":0,"fps":30.0,"queue_length":0,"storing":true,"write_failures":0},
                   {"id":1,"fps":30.0,"queue_length":0,"storing":true,"write_failures":0},
                   {"id":2,"fps":30.0,"queue_length":0,"storing":true,"write_failures":0},
                   {"id":3,"fps":30.0,"queue_length":0,"storing":true,"write_failures":0}],
 "sync_status":{"max_offset_ms":0.41,"locked":true},
 "sensor_status":{"temperature":24.51,"humidity":60.2,"acceleration":0.03},
 "stored_files":["collector01_20261129_215346/ch0_20261129_215346.h264","..."],
 "rejected_sets":0,"dropped_frames":0,"dropped_packets":0}
```

`fps`, `max_offset_ms` and `locked` describe the time since the previous status; the three counters
at the end are totals since the start.

The server of `compose.yaml` also keeps every status it received, in a SQLite file on the volume
`server-data`, and hands the newest ones out, newest first:

```bash
curl "http://127.0.0.1:8080/status/history?limit=3"
```

```json
{"count":3,"statuses":[{"collector_id":"collector01","timestamp":"...","received_at":"...", "...":"..."}]}
```

`limit` goes from 1 to 1000 and is 20 without it. The file keeps the newest 100,000 statuses, 23 days
at one status every 20 s, and stays at 59 MB from then on. A native server keeps the history only
when it is started with `--db <file>`; without it `GET /status/history` answers 503.

`from` and `to` select by the time the server received a status, in the notation of `received_at`
and with both ends included. `DELETE` removes the statuses received before a time, or all of them
without `before`. The server has no accounts, so whoever reaches it can delete the history:

```bash
curl "http://127.0.0.1:8080/status/history?from=2026-12-31%2000:00:00.000&to=2026-12-31%2001:00:00.000"
curl -X DELETE "http://127.0.0.1:8080/status/history?before=2026-12-31%2000:00:00.000"
curl -X DELETE "http://127.0.0.1:8080/status/history"
```

```json
{"deleted":180}
```

```bash
curl -X POST -d '{"command":"stop"}' http://127.0.0.1:8080/control
curl -X POST -d '{"command":"set_channels","count":3}' http://127.0.0.1:8080/control
curl -X POST -d '{"command":"start"}' http://127.0.0.1:8080/control
```

| Command | What the collector does |
|---|---|
| `stop` | stops capturing, saves what is queued, and waits. The process stays; `state` becomes `stopped` |
| `start` | collects again, into a new session folder |
| `set_channels` | uses the first N configured channels. N is 3 or 4. While collecting, only the fourth channel comes or goes: the other three keep their ticks, their files and the session folder |

The server answers 200 once the broker acknowledged the command, 400 for a body it cannot read, and
503 when the broker cannot be reached. `received_at` is the server's local time; the time zone of the
container is set in `compose.yaml` (`TZ: Asia/Seoul`).

### 3.5 With TLS

Both connections can be encrypted: HTTPS to the status server and MQTT over TLS to the broker.
The plain form stays available; TLS is used where an address says `https://` or `ssl://`.

```bash
bash tools/make_test_certs.sh        # a test CA and certificates for the server and the broker, in certs/
```

```bat
docker compose --env-file docker/versions.env -f compose.yaml -f compose.tls.yaml up -d
```

In the collector's configuration:

```json
"status": { "server_url": "https://127.0.0.1:8080" },
"mqtt":   { "broker_url": "ssl://127.0.0.1:8883" },
"tls":    { "ca_file": "certs/ca.crt" }
```

```bash
curl --cacert certs/ca.crt --ssl-no-revoke https://127.0.0.1:8080/status
curl --cacert certs/ca.crt --ssl-no-revoke -X POST -d '{"command":"stop"}' https://127.0.0.1:8080/control
```

The collector and the server verify the peer's certificate against the CA file and its name
against the host of the address; a peer that fails either is not talked to. Only the server side
shows a certificate, there are no client certificates and no accounts. `--ssl-no-revoke` is for
the curl that ships with Windows, which otherwise asks a test CA for a revocation list it does not
have; it does not switch the certificate check off. Without `--cacert` the request is refused.

The certificates name `localhost`, `127.0.0.1` and the compose service names. They are made by the
script and are not in the repository.

---

## 4. Simulation inputs

Each channel names its input in `capture.channels[]`.

| `type` | `path` | Implementation | Verified by |
|---|---|---|---|
| `file` | a file path | `FileVideoSource`, FFmpeg | unit tests and every measurement in this document |
| `webcam` | a device index, 0 to 63 | `WebcamVideoSource`, OpenCV `VideoCapture`, or ccap with `"backend": "ccap"` on the channel | unit tests against a fake device and the colour conversion; one real USB camera as one of four channels (section 10). A picture that is byte for byte the previous one is delivered and counted in the log (`repeated picture`, `repeated_total`) |
| `network` | `rtsp://...` or `http://...` | `NetworkStreamVideoSource`, FFmpeg | HLS over HTTP, including a lost and restored server; RTSP against four public traffic camera streams at once (section 9). `https` is refused |

| `sensor.type` | Implementation | |
|---|---|---|
| `simulated` | `SimulatedSensorSource` | `std::mt19937`; the same `seed` gives the same sequence. Ranges are `sensor.temperature` etc. |
| `csv` | `CsvSensorSource` | `no,time,temperature,humidity,acceleration`. `time` is read but the replay follows `period_ms`. Sample: `tests/data/sensor/sample_sensor_10s.csv` |

The inputs sit behind `IVideoSource` and `ISensorSource`. A real GMSL capture device is one more
implementation class and one more branch where the sources are assembled (`CollectorController`);
nothing downstream knows which kind of source it reads.

---

## 5. Synchronization

### 5.1 How it works

1. Every channel shares one clock of ticks (`FrameClock`, one per 1/fps). The time of a tick is
   computed from its index, never accumulated.
2. One trigger thread (`TickTrigger`) wakes the capture threads 2 ms before a tick and releases them
   all at the tick with a single store. Each stamps its frame with `std::chrono::steady_clock` the
   moment it is released. This is the shape of a real rig, where one frame sync signal triggers
   every camera.
3. A channel that is not ready at the tick is waited for, up to 8 ms. Everyone is then late
   together, so the set stays synchronized.
4. The encode thread groups the frames of a tick and `SyncVerifier` checks them: every channel
   present, and latest timestamp minus earliest at most 2 ms.
5. Only a set that passes is encoded. A set that fails is not stored; it is counted and the change
   of state is logged. **What is on disk is always within 2 ms.**

### 5.2 How to check it

| | |
|---|---|
| Integration test | `bash tools/run_integration_test.sh` asserts that every set passed and prints the worst offset |
| Log | one line every 20 s and one at the end; one line whenever the state changes |
| Status API | `sync_status.max_offset_ms`, `sync_status.locked` and `rejected_sets` in `GET /status` |
| Unit tests | `SyncVerifier` (the 2 ms boundary, a missing or doubled channel), `TickTrigger`, `FrameSetAssembler`, `CapturePipeline` |

```text
[I][23:47:42.103][21976] [app    ][STAT] sync verified=8993 locked=8993 rejected=0 last_offset_us=0 worst_offset_us=627 last_locked=true
[I][23:47:42.103][21976] [app    ][STAT] trigger delayed_ticks=43 unwaited_ticks=3
[W][21:54:12.009][8772] [sync   ][STAT] sync lost tick=752 frames=4 offset_us=2352
[I][21:54:12.037][8772] [sync   ][STAT] sync locked tick=753 offset_us=0
```

| Value | Meaning |
|---|---|
| `verified`, `locked`, `rejected` | sets checked, sets passed, sets failed |
| `worst_offset_us` | worst offset between channels since the start |
| `delayed_ticks` | ticks released late because a channel was waited for |
| `unwaited_ticks` | ticks released without a channel: the wait limit ran out |
| `skipped_ticks` (per channel) | ticks that channel produced no frame for |
| `picture_age_us`, `worst_picture_age_us` (per channel) | how long the picture waited between its arrival at the input and its tick: the last picture, and the largest since the start. The stamp of a frame is the time it was picked up at the tick, not the time it was made, so this is what the sync verdict does not see. A file shows its read-ahead here, a camera about one frame period plus its jitter buffer. Log only |

### 5.3 What was measured, and what it took to get there

Windows 11, Ryzen 7 7800X3D (8 cores), `Release`, the condition at the top of this document.

| Design | Run | Sets | Rejected | Worst offset |
|---|---|---|---|---|
| each channel waits on its own timer | 215 s | 6,444 | 4 | 5.198 ms |
| one trigger releases all; it waits for nobody | 2 x 120 s | 7,181 | 8, all incomplete | 0.445 ms |
| the trigger waits for a late channel; waiters yield | 5 x 120 s | | 0 to 1 per run | 0.78 to 4.69 ms |
| the same, waiters spin instead of yielding | 2 x 300 s | 17,989 | 0 at 8 ms, 3 at 2 ms | 0.627 ms |

Each step answered a measurement, not a guess:

- **Own timers.** Per-channel counters showed that in one run all four channels woke 7.6 ms late
  *and no set failed*, while in another a single channel woke 2.1 ms late and its set did. Being
  late together is harmless; being late apart is not. Four timers are late by four different amounts.
- **One trigger.** The offset fell to 0.45 ms, but a thread that woke after the release now missed
  its tick entirely, which showed up as incomplete sets.
- **A trigger that waits.** The incomplete sets went away. An offset above 2 ms still appeared about
  once in two minutes, at every wait limit tried, so the limit was not the cause.
- **No yielding.** A thread that yields while it waits hands its core to whatever is ready on it,
  and an encoder thread can keep it for milliseconds. Spinning on the core through the last 2 ms
  removed it: nothing above 0.63 ms in 600 s.

The wait limit of 8 ms was chosen from the last row: at 2 ms a slow read left a channel out three
times in 300 s, at 8 ms never.

One limit remains and is stated rather than hidden. In the 8 ms run the whole system stalled for
about 115 ms once, and three ticks out of 9,000 produced no frame at all. No wait limit covers a
stall that long. Those ticks are not failed sets, they are gaps, and `unwaited_ticks` counts them.

A run of one hour shows how often the limit is reached:

| Duration | Frame sets | Within 2 ms | Rejected | Worst offset | CPU | Peak memory | Queue drops |
|---|---|---|---|---|---|---|---|
| 3,600 s | 107,995 | 107,993 | 2 | 0.434 ms | 2.39 cores | 1,879 MB | 0 |

No complete set was above 0.434 ms. Twice one channel's read took longer than the 8 ms the trigger
waits (the longest read was 43 ms), the trigger released the other three, and the set of three
frames was rejected as incomplete. The next tick was whole again both times. One of the two
followed the replay of the input file; the cause of the other could not be told from that log.
Memory did not grow over the hour. The run log is
[experiments/run_long_wait8_3600s.txt](experiments/run_long_wait8_3600s.txt).

To tell, a missed tick now leaves a record of where the time since the last frame went:

```text
[W] [capture][STAT] tick missed channel=3 tick=74069 skipped=1 previous_late_us=0 before_read_us=0 read_us=1066 ready_after_tick_us=-32265
```

It showed two different causes.

- **A long read.** Decoding the next picture sat between two ticks, and at times it took longer than
  the 33 ms between them (43 ms and 51 ms were seen). File channels are now read ahead on a thread
  of their own into a bounded queue (`capture.read_ahead_frames`, 4 pictures), and the capture
  thread only takes a picture that is already there. The longest read of a file channel went from
  about 30 ms to 0.02 ms.
- **A late wake-up.** In a run of 54 minutes, four of the five missed ticks had a read of 1 ms and a
  thread that had been waiting for 32 ms: it was asleep, was signalled 2 ms before the tick, and was
  not running 10 ms later. This is the scheduler, not the collector's work, and reading ahead does
  not touch it. Why the scheduler was late is not established. In the soak of section 9 the four
  such misses fell into five minutes near the start and none into the 47 minutes after; two of
  them came while other commands were being run on the same machine and two a few minutes later.
  Starting processes again and again, and receiving eight network streams in the background, did
  not bring a single one about in five minutes each. What did change it was the priority: two
  collectors run side by side for 30 minutes, one with its capture threads at
  `THREAD_PRIORITY_HIGHEST` and one at `THREAD_PRIORITY_TIME_CRITICAL`, had 12 late wake-ups and
  one event of 3. The collector now uses the higher one. It is fewer, not none (section 9).
  A scheduler trace of one such miss (`tools/trace_late_wakeup.ps1`, three RTSP streams decoded
  in the capture threads) showed the signal arriving on time and the thread standing ready for
  8.8 ms: all eight cores were busy, and on its own core another capture thread of the same
  priority was decoding a stream. Capture threads cannot push each other aside. With the jitter
  buffer the decoding happens in the thread of the buffer, at normal priority, and in the hour
  with the buffer no stream channel was woken late (15 without it). One miss was traced, not all
  of them; `docs/experiments` section 15 says what the trace could not show.

On Linux the same record explained a much larger loss, and there the cause could be removed: see
section 10.

---

## 6. CPU and memory

Taken in the 300 s run of section 5.3.

| | |
|---|---|
| Condition | 4 channels, 1920x1080, 30 fps, libx264 preset `veryfast`, sensors at 100 ms |
| CPU | 2.44 cores on average: process CPU time divided by wall time |
| Memory | 1,873 MB peak working set, sampled every 0.5 s |
| Frame queue | at most 4 frames waiting, which is one set |
| Dropped by a queue | 0 frames, 0 packets |

The run log is [experiments/run_spin_wait8_300s.txt](experiments/run_spin_wait8_300s.txt).

The preset decides most of it. The same condition, 120 s per preset:

| Preset | Rejected sets | Worst offset | CPU | Peak memory | Queue drops | Bitrate per channel |
|---|---|---|---|---|---|---|
| `ultrafast` | 0 | 0.518 ms | 1.43 cores | 955 MB | 0 | 13.6 Mbit/s |
| `superfast` | 0 | 0.210 ms | 1.97 cores | 1,687 MB | 0 | 8.9 Mbit/s |
| `veryfast` (default) | 0 | 0.160 ms | 2.36 cores | 1,873 MB | 0 | 4.6 Mbit/s |
| `faster` | 0 | 0.106 ms | 3.28 cores | 2,140 MB | 0 | 5.0 Mbit/s |
| `medium` | 0 | 0.194 ms | 4.04 cores | 2,782 MB | 0 | 5.1 Mbit/s |

Synchronization does not depend on the encoder's load: no preset lost a set. `veryfast` gives the
smallest files at a middling cost, which is why it is the default. With `medium` the packet queue
reached 56 of its 64 places, so a slower preset needs a larger `queue.packets`. The input is a
synthetic test pattern; bitrates on camera footage will differ.

---

## 7. Configuration

One JSON file; the example is [config/collector.example.json](../config/collector.example.json). Every
key, its default and its allowed range are in section 9 of [design.md](design.md). A value
outside its range is refused with the reason, and the collector does not start. A key that is not
known (a misspelt one, for example) is refused the same way and named in the error.

| Section | Keys |
|---|---|
| `capture` | `fps` (20 to 30), `channels[]` (3 or 4; a webcam channel may name its library with `backend`: `opencv` or `ccap`), `decoder_threads`, `release_wait_ms`, `tick_wait` (`spin`, the default: the capture threads hold their core for the last 2 ms before a tick, or `sleep`: they sleep until the tick is released), `read_ahead_frames` (4; 0 turns it off), `jitter_buffer_frames` (3; 0 turns it off) |
| `encoder` | `backend` (`x264`: libx264 called directly, or `ffmpeg`: the same libx264 through libavcodec), `preset`, `zerolatency`, `threads` |
| `storage` | `output_dir`, `segment_seconds` (180), `cut_mode`, `disk_usage_stop_percent` (90; once the disk that holds `output_dir` is used to this percentage or more, no new file is opened: collecting goes on, storing stays off until `stop` and `start`. 0 turns it off) |
| `queue` | `frame_sets`, `packets`, `backend` (`mutex`, the default and the queue the assignment asks for, or `lock_free`) |
| `sync` | `rejected_set` (`drop`, the default: a set that fails the 2 ms verdict is not encoded, as the assignment asks; or `store`: the pictures it has are stored all the same and the set is listed in `unlocked.csv`) |
| `status` | `server_url`, `http_client` (`curl`, the default, or `httplib`), `period_s` (20 to 30), timeouts, `retry_delay_s` |
| `mqtt` | `broker_url`, `client_id`, `status_topic`, `control_topic` |
| `tls` | `ca_file`: the CA the server and the broker are verified against. Required with `https://` or `ssl://` |
| `sensor` | `type`, `path`, `loop`, `period_ms`, `seed`, value ranges |
| `shutdown` | `drain_limit_ms`: how long a stop may go on saving what is queued |

---

## 8. When something fails

| Situation | Behaviour | Verified by |
|---|---|---|
| The status server is down | collection goes on. The failure is logged and counted; one retry after 10 s, then the normal period again | a run without the server |
| The broker is down | collection goes on. Reconnects after 2, 4, 8, 16 s (at most 30 s) and subscribes again | a 215 s run with the broker stopped for 35 s |
| A network stream is lost | reconnects after 2 s. Sets without that channel fail meanwhile | the HLS tests |
| The encoder falls behind | a full queue drops its oldest item; the count is in the status | unit tests |
| A server or broker with a certificate from another CA, or issued for another host | not talked to; counted as a failed send | TLS tests |
| A stop request | saves what is queued, then ends. After 30 s it gives up the rest and counts it | unit tests with a slow encoder |
| The server is flooded | 4 threads, 10 waiting connections; one more is closed at once | load tests and the experiment below |
| A status or command that cannot be read | refused with 400 and the reason | unit tests |

### How the server's limits were chosen

The HTTP library gives each connection a thread until the connection closes, so a thread is held
by a client that keeps its connection open (keep-alive) and by a command waiting for the broker's
acknowledgement. The collector gives up on a status after 3 s. The experiment sent one status
through every combination of 0 to 4 idle clients and 0 to 2 waiting commands:

| Keep-alive time | 2 threads | 3 | 4 | 6 | 8 |
|---|---|---|---|---|---|
| 5 s, the library's default | 5 / 12 | 11 / 12 | 9 / 12 | 12 / 12 | 12 / 12 |
| 2 s | 10 / 12 | 12 / 12 | 12 / 12 | 12 / 12 | 12 / 12 |

With fewer holders than threads the status is served in 15 ms. With more, it waits for a thread to
come free: 5 s is longer than the collector waits, 2 s is not. A second experiment sent eight
statuses at once and found that 10 waiting places take them all and 64 add nothing, while a long
line behind a single busy thread only turns an immediate refusal into a three-second timeout.

| Value | Chosen | Why |
|---|---|---|
| Keep-alive time | 2 s | it must be shorter than the 3 s the collector waits |
| Worker threads | 4 | two idle clients, one waiting command, and the status; beyond that the status waits under 2 s and still arrives |
| Waiting connections | 10 | the arrival rate gives 3 to 4; twice that burst was taken whole, and 64 gained nothing |

The tables are in [experiments/README.md](experiments/README.md), and
`build\collector_tests.exe "[experiment]"` reproduces them in about ten minutes.

---

## 9. Tests

```bat
build\collector_tests.exe
```

456 test cases, 54,673 assertions (Windows x64, `Release`, 2026-12-31). On Ubuntu 24.04 with GCC 13.3 the same 456 cases gave 54,982 assertions (Linux PC, 2026-12-31). Four need a real broker and are skipped
unless it is named: `MQTT_TEST_BROKER=tcp://127.0.0.1:1883` for two, and
`MQTT_TEST_TLS_BROKER=ssl://127.0.0.1:8883` with `MQTT_TEST_CA_FILE=certs/ca.crt` for the two over TLS.

| Kind | Covers |
|---|---|
| Unit | queues, the tick clock, the sync verdict, set assembly, configuration, status JSON, control commands, address checks, sensor inputs, file writers |
| Integration, in process | the pipeline from capture to files, stop and restart, the HTTP sender against the real server over a socket, the server under load, an HLS stream with a lost server |
| Integration, executable | `tools/run_integration_test.sh` |
| Experiment | `"[experiment]"`, hidden by default: the measurements behind the server's limits |

Every value that comes from outside is checked before it is used: lengths and counts in a status,
the size of a received MQTT message, the picture size a camera or a file reports, each
configuration key against its range.

### Smoke and soak

| Test | What ran | Result |
|---|---|---|
| Smoke, Windows | `tools/run_integration_test.sh`; then the containers, the collector for 60 s, `GET /status`, `stop` and `start` through `POST /control` | 17 of 17 checks; status 200; the collector stopped and started again on the commands. [smoke_windows.txt](experiments/smoke_windows.txt) |
| Smoke, Linux | `build_project_linux.sh`, `build_docker_linux.sh`, `tools/run_integration_test.sh` | built, images built, 17 of 17 checks, worst offset 0.019 ms |
| Soak, Windows, 1 hour | collector, status server and broker; 4 channels 1920x1080 30 fps made from a camera recording; the process sampled every minute | see below |
| A webcam and three RTSP streams | a USB camera (1920x1080, 30 fps) as channel 0 and three public traffic camera streams as channels 1 to 3, 140 s | 4,209 sets, 4,203 within 2 ms, 6 rejected, worst offset 0.164 ms; see below. [run_webcam_rtsp_after.txt](experiments/run_webcam_rtsp_after.txt) |
| Soak, live inputs, 1 hour | collector, status server and broker; a USB camera and three public RTSP streams, all 1920x1080 30 fps | see below |
| RTSP | four public traffic camera streams (640x480 and 720x480) as the four channels, 120 s | 3,525 sets, all within 2 ms, worst offset 0.099 ms. [run_rtsp_4ch_120s.txt](experiments/run_rtsp_4ch_120s.txt) |

The soak, 3,600 s:

| | |
|---|---|
| Frame sets | 107,995 verified, 107,990 within 2 ms, 5 rejected (one channel missing, late wake-up; section 5.3) |
| Worst offset | 0.443 ms |
| Queue drops, write failures | 0, 0 |
| Stored | 80 video files and 20 sensor files, 16 GB |
| Status | 180 by HTTP and 180 by MQTT sent, 0 failed, 0 retried; 60 of 60 `GET /status` answered 200; the broker connection was never lost |
| Memory (working set) | 1,971 MB after 1 minute, 2,060 MB after 14, 2,075 MB after 29, 2,076 MB after 59 |
| Handles, threads | 389 throughout; 119 threads |
| CPU | 3.34 cores on average |

The samples are in [soak_windows_samples.csv](experiments/soak_windows_samples.csv), the log
in [run_soak_windows_3600s.txt](experiments/run_soak_windows_3600s.txt). The input is heavier
than the test pattern of section 6 (a real scene, 8.6 Mbit/s per channel against 4.6), which is why
the CPU is higher here. On Linux the assignment's condition ran for an hour with each HTTP client
(section 24 of the experiment record): no rejected set, nothing dropped, 4.7 cores on a 4-core laptop.
A second Linux machine (i7-8700, 6 cores) repeated it on 2026-12-26 with the same result at 5.8 cores
(section 25).

The soak with live inputs, 3,600 s:

| | |
|---|---|
| Frame sets | 107,921 verified, 106,346 within 2 ms, 1,575 rejected (1.46 %) |
| Worst offset of a complete set | 0.954 ms |
| Queue drops, write failures | 0, 0 |
| Status | 180 by HTTP and 180 by MQTT sent, 0 failed; 60 of 60 `GET /status` answered 200 |
| Memory (working set) | 1,854 MB after 1 minute, 1,977 MB after 30, 1,917 MB after 59 |
| CPU | 2.23 cores on average |

| Why a set was rejected | Events | Sets |
|---|---|---|
| A public stream stood still for 0.95 to 5 s; four times it was lost and connected again | 9 | 1,505 |
| One frame of the camera or a stream came late (40 to 219 ms after the one before) | 39 | 51 |
| A late wake-up (section 5.3) | 15 | 19 |

Every rejected set lacks a frame; no complete set was above 2 ms. The collector recorded each
loss of a stream, connected again after 2 s and ran on. The samples are in
[soak_webcam_rtsp_samples.csv](experiments/soak_webcam_rtsp_samples.csv), the log in
[run_soak_webcam_rtsp_3600s.txt](experiments/run_soak_webcam_rtsp_3600s.txt).

### Starting with live inputs

The first run of a webcam with three streams lost 58 of 2,478 sets, all of them in the first 45
seconds. The records of the missed ticks and two more runs showed two causes, both in how a run
started, and both are gone.

| Cause | What happened | What was changed |
|---|---|---|
| The ticks started before the first picture was there | every channel counted as ready once it was open, and the clock started 200 ms later. The first read of the camera took 600 ms, so the first 13 sets had no camera frame | a channel is ready only when it holds its first picture |
| Streams were left unread while the camera opened | the camera took 35 s to open. The three streams were open and unread all that time, started 35 s behind the present, and stalled for up to 870 ms six seconds into the run | while a run waits for its last channel, a live source (camera, stream) is read on and the older picture is dropped. In the next run each stream dropped about 1,000 pictures that way. A file is not read on: nothing of it may be skipped |

After the change the same inputs lost 6 of 4,209 sets, spread over the run and none at the start.
Each of the six is one frame of a camera or a stream that arrived 44 to 74 ms after the one before,
later than the 33 ms of a tick plus the 8 ms the trigger waits. That is the pace of the device. A live input cannot be read ahead the way a file is, but it can
be held back.

### A late frame of a live input

A camera or a stream channel now holds three pictures back before it hands the first one out
(`capture.jitter_buffer_frames`), so a picture that arrives late finds its tick already served.
The price is that the video of that channel is stored about 0.1 s late.

| One hour, a webcam and three 1080p RTSP streams | Without the buffer | Three pictures held |
|---|---|---|
| Sets, rejected | 107,921, 1,575 | 107,542, 1,752 |
| A stream stood still for more than 1 s | 9 times, 1,505 sets | 4 times, 1,693 sets |
| The webcam delivered one frame late | 31 times | 2 times |
| The webcam delivered nothing for 0.3 to 0.6 s | never | 2 stretches, 41 sets |
| A stream delivered late | 8 times, 15 sets | 9 times, 14 sets |
| A late wake-up | 15 times | 2 times |

The buffer does what it was built for with the webcam, does nothing measurable for the streams,
and cannot cover a source that stands still for longer than it holds. The totals of the two runs
cannot be compared: most of the loss is public streams standing still, which differs from hour
to hour, and the runs were not side by side. The first version dropped the oldest picture when
full; streams deliver in bursts, and that version lost 248 of 3,520 sets in two minutes. It now
leaves the source unread instead. During the last 20 minutes of the second run a scheduler trace
was being recorded on the machine; both late wake-ups fell into those minutes.
[soak_webcam_rtsp_jitter_samples.csv](experiments/soak_webcam_rtsp_jitter_samples.csv),
[run_soak_webcam_rtsp_jitter_3600s.txt](experiments/run_soak_webcam_rtsp_jitter_3600s.txt).

---

## 10. Not verified

| | |
|---|---|
| Several webcams at once | on Windows one USB camera at a time was at hand. As channel 0 next to three files it opened at 1920x1080 and delivered 25 fps although 30 was asked. At `capture.fps` 25: 60 s, 1,448 sets, 1 rejected, worst offset 0.265 ms. At 30 the camera has no frame for one tick in six and those sets are rejected (145 of 833 in 30 s). Logs: `docs/experiments/run_webcam_*.txt` |
| Webcams on Linux | a laptop camera and the USB camera were opened together as two of four channels and both were stored (1280x720 and 1920x1080, Motion-JPEG). The laptop camera reported 30 fps and delivered about 10; the cause was not looked into. No measurement beyond one 60 s run |
| The assignment's condition on Linux | the machine at hand is a laptop with 4 cores (i7-1165G7). Without real-time priority, 120 s lost 668 of 3,597 sets and the worst offset was 12.7 ms; the record of the missed ticks showed threads that were waiting and not woken. With the priority: no missed tick, no rejected set, worst offset 0.004 ms, but the encoder could not keep up and the frame queue dropped 1,160 frames, so 3,305 sets were stored. The synchronization holds there; four 1080p channels at 30 fps are more than that CPU encodes. That was 2026-12-01. On 2026-12-13 the same machine ran the condition for an hour with each HTTP client: 107,994 sets, none rejected, nothing dropped, worst offset 0.033 ms, 4.7 cores (`docs/experiments` section 24). Which change in between removed the drops was not separated. A desktop with 6 cores (i7-8700) ran the same two hours on 2026-12-26: 107,994 and 107,995 sets, none rejected, nothing dropped, worst offset 0.020 ms, 5.8 cores (section 25) |
| TLS beyond the test setup | server certificates from a self-signed test CA are verified; there are no client certificates and no accounts |
| 4K input beyond what the two machines encode | four file channels, one to four of them 3840x2160 at 30 fps and the rest 1920x1080, 60 s each (`tools/step_channels.sh`, `docs/experiments` section 26). With the example settings one 4K channel already loses sets (7 of 1,791 on the Ryzen 7 7800X3D, 671 of 1,788 on the i7-8700). With `encoder.preset` `ultrafast` and `capture.decoder_threads` 2 the Ryzen runs three 4K channels with nothing rejected or dropped; the i7-8700 runs one with 4 threads. Four 4K channels passed on neither machine. Changing the queue between the stages to the lock-free one (`queue.backend`) changed nothing on the i7-8700: the same conditions passed and failed over all 32 runs (section 27). A 4K camera or a 4K network stream was not at hand |
| Runs longer than one hour | the longest sync measurement is 3,600 s |
| Sensor units | the assignment does not state them; °C, %RH and m/s² are assumed |

---

## 11. Repository layout

```text
3rdparty/        pinned third-party libraries, as sources or archives, and their build script
config/          example configuration
docker/          Dockerfiles, broker configuration, image versions
docs/            design document, OpenAPI specification, experiments
src/
  app/           collector entry point, ControlDispatcher (actions, reducer, effects), CollectorController
  server/        status server entry point, StatusServer, StatusStore, control publisher
  pipeline/      CapturePipeline, CaptureStage, EncodeStage, EncoderGroup, StoreStage, StageContext, ChannelPlan, TickTrigger, FrameClock, FrameSetAssembler, SyncVerifier, StageQueue, LockFreeStageQueue
  source/        IVideoSource and ISensorSource with their implementations
  encoder/       IEncoder, X264Encoder, FfmpegEncoder
  storage/       SegmentWriter, ISegmentFile, NativeSegmentFile, IndexFile, UnlockedFile, SensorFileWriter
  sensor/        SensorCollector
  network/       StatusReporter, HTTP and MQTT status senders, MqttClient, address checks
  protocol/      status JSON and control JSON, shared by the collector and the server
  component/     StatusBuilder
  config/        AppConfig
  model/         value types and limits
  core/, util/   bounded queue, logger, time text, tick waiting, picture buffer pool
tests/           Catch2 tests and sample data: video, HLS, sensor CSV
tools/           integration test, test video generator, convention check, layer check, benchmark, repeated comparison, one-hour run, step run over picture sizes
```

---

## 12. Third-party libraries

| Library | Version | Used for | License |
|---|---|---|---|
| x264 | stable b35605ac | H.264 encoding | GPL-2.0-or-later |
| FFmpeg | 8.0.1 | demuxing and decoding files and streams; one encoder, libx264, for `encoder.backend`: `ffmpeg` | GPL-2.0-or-later as built here (`--enable-gpl --enable-libx264`) |
| OpenCV | 4.14.0 | webcam; `core`, `imgproc`, `videoio` only | Apache-2.0 |
| ccap | 1.7.4 | second camera library of the webcam (`backend`: `ccap`) | MIT |
| Eclipse Paho MQTT C | 1.3.16 | MQTT client | EPL-2.0 or EDL-1.0 |
| OpenSSL | 3.5.9 | TLS for HTTP and MQTT. Built from the archive on Windows, the system's on Linux | Apache-2.0 |
| cpp-httplib | 0.67.0 | HTTP client and server | MIT |
| libcurl | 8.23.0 | second HTTP client of the status (`status.http_client`: `curl`) | curl |
| SQLite | 3.54.1 | status history of the server (`--db`) | public domain |
| nlohmann/json | 3.12.0 | JSON | MIT |
| spdlog | 1.16.0 | logging | MIT |
| Catch2 | 3.11.0 | tests | BSL-1.0 |

x264 is linked statically, so the `collector` executable falls under the terms of the GPL. FFmpeg is built with its libx264 encoder and is GPL in this build as well.
