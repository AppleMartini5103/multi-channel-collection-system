# Multi-Channel Collection System

System Design Document: a C++17 collection system for multi-channel video and sensor data, built
for a GMSL camera rig and run here in simulation mode, without the hardware.

> How to build it, run it and read its output is in [docs/usage.md](docs/usage.md).
> The full record of every decision, with its specification table, is in [docs/design.md](docs/design.md) (Korean).
> Every measurement a value in this document comes from is in [docs/experiments/README.md](docs/experiments/README.md) (Korean).

## Table of Contents

1. [Introduction](#1-introduction)
2. [System Context](#2-system-context)
3. [Architecture](#3-architecture)
4. [Key Design Decisions](#4-key-design-decisions)
5. [Safety and Security Design](#5-safety-and-security-design)
6. [Communication Protocols](#6-communication-protocols)
7. [Failure Detection and Recovery](#7-failure-detection-and-recovery)
8. [Logging](#8-logging)
9. [Configuration](#9-configuration)
10. [Build](#10-build)
11. [Test Strategy](#11-test-strategy)
12. [Source Layout](#12-source-layout)

- [Appendix A. Design Problems in a Legacy System](#appendix-a-design-problems-in-a-legacy-system)
- [Appendix B. Field Verification Items](#appendix-b-field-verification-items)
- [Appendix C. Unimplemented and Unverified Items](#appendix-c-unimplemented-and-unverified-items)

---

## 1. Introduction

### 1.1 Purpose

The system captures three or four video channels at the same instant, verifies that the timestamps
of one instant lie within 2 ms of each other, encodes the verified frames to H.264 and stores them
in a new file per interval. Sensor readings are recorded alongside. The status is reported to a
server over HTTP and MQTT, and control commands come back through that server.

There is no GMSL hardware here. Video comes from files, a webcam or a network stream, and sensor
values from a CSV file or a random generator. The inputs sit behind two interfaces, so a real capture
device is one more implementation class and nothing downstream changes.

What the finished system does at the assignment's condition (4 channels, 1920x1080, 30 fps, libx264
preset `veryfast`, one hour, status server and broker running):

| | Windows 11, Ryzen 7 7800X3D (8 cores) | Ubuntu 24.04, i7-8700 (6 cores, 12 threads) |
|---|---|---|
| Frame sets verified | 107,997 | 107,995 |
| Rejected (above 2 ms or incomplete) | 0 | 0 |
| Missed ticks | 0 | 0 |
| Worst offset between channels | 0.771 ms | 0.072 ms |
| Dropped by a queue | 0 | 0 |
| CPU, as CPU time per second of run | 2.31 | 7.02 |
| Peak memory | 1,707 MB | 2,353 MB |

It did not start there. Section 3.8 lists the stages it was built in and what each one measured.

### 1.2 Scope

| Directory | Contents |
|---|---|
| `src/` | the collection system. The subject of this document |
| `src/server/` | the status server: stores the status, answers queries, relays control commands |
| `tests/` | unit tests and in-process integration tests, with their sample data |
| `tools/` | integration test, test video generator, layer check, measurement scripts |
| `3rdparty/` | pinned third-party libraries, committed as sources or archives |
| `docs/` | usage guide, full design record, OpenAPI specification, experiments |

### 1.3 Terminology

| Term | Meaning |
|---|---|
| Channel | one video input. Three or four |
| Tick | the common instant at which every channel produces a frame. Tick n is `base time + n / fps` |
| Frame set | the frames all channels produced at one tick |
| Locked | the state of a frame set whose latest timestamp minus its earliest is at most 2 ms |
| Stage thread | a thread dedicated to one stage of the pipeline: capture, encode or store |
| Main thread | the only thread that decides to start or stop the pipeline. Requests reach it through one bounded queue |
| Session folder | the folder one start writes into: `{collector_id}_{YYYYMMDD_HHMMSS}` |

### 1.4 Development Environment

| Item | Value |
|---|---|
| Language | C++17 |
| Build | CMake 3.16 or later + Ninja, `Release` |
| Warning policy | MSVC `/W4 /WX /utf-8`; GCC and Clang `-Wall -Wextra -Wpedantic -Werror` |
| Verified on | Windows 11 x64, Visual Studio 2022 Build Tools (MSVC 14.44) |
| Verified on | Ubuntu 24.04 x64, GCC 13.3 |
| Size | 124 source files, about 12,700 lines, in `src/` |

### 1.5 Requirements and Where They Are Met

| Requirement | How it is met | Section |
|---|---|---|
| Video capture | `IVideoSource` with `FileVideoSource` (MP4, AVI), `WebcamVideoSource` (OpenCV or ccap), `NetworkStreamVideoSource` (RTSP, HLS) | 3.2, 3.3 |
| Frame synchronization | one trigger thread releases every capture thread at the tick; only sets within 2 ms are encoded | 4.1, 4.2 |
| Encoding | libx264, Annex B stream in `.h264` files | 3.3 |
| Interval storage | video and sensor data both start a new file per interval (180 s by default) | 6.4 |
| Sensors | `ISensorSource` with `CsvSensorSource` and `SimulatedSensorSource` (`std::mt19937`) | 3.3 |
| Pipeline | capture threads -> encode thread -> store thread over bounded queues; `std::future` carries the end and the exception of each thread | 3.4 |
| Status | one status per 20 s, sent by HTTP POST and published to `video/status` | 3.5, 6.1 |
| Control | `video/control`: `start`, `stop`, `set_channels` | 6.2 |
| Status server | `POST /status`, `GET /status`, `POST /control`, an OpenAPI specification and Dockerfiles; with `--db`, a history in SQLite | 6.3 |

---

## 2. System Context

### 2.1 Context Diagram

```text
   +--------------+   REST    +-----------------------+
   |  operator    |---------->|  status server        |
   |  (HTTP)      |<----------|  GET /status(/history)|
   +--------------+           |  POST /control        |
                              +---+---------------+---+
                 HTTP POST /status ^               | MQTT video/control
                                   |               v
                              +----+---------------+--+        +-----------+
                              |  collector            |<------>|  MQTT     |
                              |  (this document)      | status |  broker   |
                              +--+------+------+---+--+        +-----------+
                                 |      |      |   |
                              file   webcam  RTSP  sensor
                              MP4/AVI        HLS   CSV / random
```

Three programs take part.

| Program | Role | Runs as |
|---|---|---|
| `collector` | the collection system itself | a native executable |
| `status_server` | stores the status, answers queries, relays commands | a Docker container, or native |
| MQTT broker | Eclipse Mosquitto 2.0.22 | a Docker container |

### 2.2 External Interfaces

| Peer | Direction | Address | Protocol | Rate |
|---|---|---|---|---|
| Status server | we connect | `status.server_url` | HTTP POST `/status`, JSON | 20 s by default; 20 to 30 s allowed |
| MQTT broker | we connect | `mqtt.broker_url` | MQTT 3.1.1, QoS 1. Publishes `video/status`, subscribes to `video/control` | the status at the same period with the same content; commands as they come |
| Video file | we read | a file path | MP4, AVI | the common fps |
| Webcam | we read | a device index | OpenCV `VideoCapture`, or ccap when the channel says `backend: ccap` | the common fps |
| Network stream | we connect | a URL | RTSP, HLS over HTTP | the common fps |
| Sensor | we read | a file path, or none | CSV, or `std::mt19937` random values | `sensor.period_ms`, 100 ms by default |

---

## 3. Architecture

### 3.1 Design Principles

| Principle | Statement | What it means here |
|---|---|---|
| P1. One place decides | component code runs on one thread | starting and stopping the pipeline is decided by the main thread alone. Other threads only put a request into its queue. Pure logic (`src/component`) has no thread and no lock |
| P2. Blocking stays outside | a blocking call is made only on a thread dedicated to it | reading video, encoding, writing files, HTTP and MQTT each run on their own thread. A server that does not answer cannot stop the collection |
| P3. Check at the boundary | a length or an index from outside is not trusted | CSV rows, control messages, status JSON and configuration values are checked for length and range before they are used |
| P4. No silent failure | a failure is answered; a drop is recorded | a rejected frame set is logged and counted, and the count is in the status |
| P5. Finite resources | every queue has a ceiling | the queues between the stages drop their oldest item at the ceiling and hand it back to be counted |

### 3.2 Layers

Dependencies point downward only. A lower layer does not know a higher one.

```text
+-------------------------------------------------------------------------------------+
|  app               collector: main, ControlDispatcher, CollectorController          |
|  server            status_server: main, StatusServer, StatusStore                   |
|                    the two assembly roots. The only places that name concrete types |
+-------------------------------------------------------------------------------------+
|  component         StatusBuilder. Pure logic: no thread, no lock                    |
|  sensor            SensorCollector. Reads the sensor every period on its own thread |
+-------------------------------------------------------------------------------------+
|  pipeline          CaptureStage -> EncodeStage -> StoreStage, the queues between    |
|                    them, the common tick (FrameClock, TickTrigger), the sync        |
|                    verdict (FrameSetAssembler, SyncVerifier)                        |
|                    knows the layers below only through their interfaces             |
+-------------------------+-------------------------+---------------------------------+
|  source                 |  encoder                |  storage                        |
|  IVideoSource           |  IEncoder               |  ISegmentFile                   |
|  ISensorSource          |                         |  SegmentWriter, IndexFile,      |
|                         |                         |  SensorFileWriter, DiskGuard    |
|  file, webcam, network, |  X264Encoder,           |  NativeSegmentFile              |
|  read-ahead, jitter     |  FfmpegEncoder          |                                 |
|  buffer, CSV, simulated |                         |                                 |
+-------------------------+-------------------------+---------------------------------+
|  network           IStatusSender (HTTP by cpp-httplib, HTTP by libcurl, MQTT),      |
|                    StatusReporter, MqttClient                                       |
+-------------------------------------------------------------------------------------+
|  protocol          status JSON and control JSON: serialising and checking.          |
|                    Shared by the collector and the server                           |
+-------------------------------------------------------------------------------------+
|  config            AppConfig: the parser and the typed configuration                |
+-------------------------------------------------------------------------------------+
|  model             value types: frame, frame set, decoded picture, sensor sample,   |
|                    status, limits                                                   |
|  core, util        bounded queue, logger, time text, tick waiting, buffer pool      |
+=====================================================================================+
|  third party       FFmpeg, OpenCV, ccap | x264, libavcodec | OS file API            |
|                    cpp-httplib, libcurl, Paho MQTT C, OpenSSL | SQLite              |
|                    nlohmann/json | spdlog                                           |
+-------------------------------------------------------------------------------------+
```

Three rules hold the stack together, and each is checked rather than promised.

| Rule | How it is checked |
|---|---|
| A lower layer never includes a higher one. The two assembly roots never include each other | `tools/check_layers.sh` reads every `#include` under `src/` and fails on a reversed one. On 2026-12-27 it found four and they were fixed: the configuration included headers of `source`, `storage` and `network`, and `IEncoder` included `IVideoSource` |
| Concrete sources, encoders and status senders are created in the `app` layer only (`main.cpp`, and `CollectorController`, which picks them from the configuration). Two defaults are created inside their own layer: the stage queue (`makeStageQueue`) and the native segment file | the pipeline is built from interfaces, and the tests put a fake behind each of them |
| A third-party type does not cross an interface | no header under `src/` includes a third-party header, except the logger (spdlog). x264, FFmpeg, OpenCV, ccap, libcurl, cpp-httplib, Paho, SQLite and nlohmann/json are included from `.cpp` files only |

The direction is one-way for two reasons. A dependency graph without a cycle lets one layer be
built and tested alone, and the layers that change often (implementations) lean on those that
change seldom (value types, configuration), so a change does not spread downward.

What sits behind each interface:

| Interface | Implementations | Third party behind it |
|---|---|---|
| `IVideoSource` | `FileVideoSource`, `WebcamVideoSource`, `NetworkStreamVideoSource`; two wrappers around any of them, `ReadAheadVideoSource` and `JitterBufferVideoSource` | FFmpeg, OpenCV, ccap |
| `ISensorSource` | `CsvSensorSource`, `SimulatedSensorSource` | none |
| `IEncoder` | `X264Encoder`, `FfmpegEncoder` | x264; libavcodec with the same libx264 |
| `IStageQueue<T>` | `StageQueue` (mutex and condition variable), `LockFreeStageQueue` | none |
| `ISegmentFile` | `NativeSegmentFile` | the file API of the operating system |
| `IStatusSender` | `HttpStatusSender`, `CurlStatusSender`, `MqttStatusSender` | cpp-httplib, libcurl, Paho MQTT C |
| `IControlTarget` | `CollectorController` | none |
| `IStatusHistory`, `IControlPublisher` (server) | `SqliteStatusHistory`, `MqttControlPublisher` | SQLite, Paho MQTT C |

The implementations are compiled into the two executables. They are not split into shared
libraries, and the classes do not use the pimpl idiom: the interfaces already keep third-party
headers out of every other header, which is what those two techniques would be for here.

### 3.3 Component Model

| Component | Threads | Period | What it does |
|---|---|---|---|
| `ControlDispatcher` | main thread | on a command, on the end of the pipeline, on the end of the program | takes an action, gets the next state and the effects from the pure function `reduceControl`, and has `IControlTarget` carry out the effects in order |
| `CollectorController` | main thread | on a command | starts and stops the pipeline and the sensor collection. A change of the channel count puts one channel into or takes it out of the running pipeline (4.6) |
| `CapturePipeline` | N capture, 1 trigger, 1 encode, 1 store | 1 / fps | produces frames at the common tick, groups and verifies them, encodes them and writes a file per interval |
| `SensorCollector` | 1 | 100 ms | reads the sensor, keeps the latest value, writes a CSV file per interval |
| `StatusReporter` | 1 | 20 s | builds one status and sends it by HTTP and by MQTT. One retry 10 s after a failure |
| `MqttClient` | 1 supervisor and the threads of the library | on events | keeps the broker connection, checks a received command and hands it to the queue |
| `StatusServer` (separate program) | 4 workers | on a request | stores the status, answers queries, publishes commands to the broker |

`CapturePipeline` only starts the stage threads and collects their ends. The work of each stage is
in a class of its own.

| Class | Thread | Responsibility | Knows |
|---|---|---|---|
| `CapturePipeline` | the caller's | checks the configuration, starts and joins the stage threads, gathers what a stage threw into a result. Adds and removes the capture thread of the last channel while running | the three stage classes and `StageContext` |
| `CaptureStage` | one per channel | opens the source and, at every tick, stamps a picture and puts it into the frame queue. Measures how long the picture waited for its tick | `IVideoSource`, `StageContext` |
| `EncodeStage` | 1 | groups the frames by tick, verifies each set, encodes the sets that pass and puts the packets into the packet queue | `EncoderGroup`, `FrameSetAssembler`, `SyncVerifier`, `StageContext` |
| `EncoderGroup` | called from 1; one thread per channel | encodes the pictures of one set on the threads of their channels and returns when all are done | `IEncoder` |
| `StoreStage` | 1 | writes packets into the interval files and keeps the index. Asks for a keyframe for a channel whose write failed | `SegmentWriter`, `IndexFile`, `StageContext` |
| `StageContext` | none (called from several threads) | what the stages share: the two queues, the start gate and the common clock, the channel count per tick, the stop request, the status | `IStageQueue`, `TickTrigger`, `ChannelPlan`, `FrameClock` |
| `ChannelPlan` | none (called from several threads) | answers the channel count for a tick number | nothing |

Why the pipeline is split this way:

- A stage does not know another stage. It knows the queue it reads and the queue it writes (pipes
  and filters). The inside of one stage can change without touching the others.
- Every variable that several threads share is in `StageContext`. Which lock guards which
  variable is closed inside one class.
- One stage can be tested without threads: put items into its queue by hand, call `run()`, look at
  the queue or the files on the other side.

### 3.4 Threading Model

```text
 collector process

 main thread                          capture ch0 --+
 +------------------------------+     capture ch1 --+--> frame queue --> group + verify + encode --> packet queue --> store
 | CollectorController          |     capture ch2 --+     (StageQueue)        (one thread)           (StageQueue)   (one thread)
 | start / stop / set_channels  |     capture ch3 --+                    encoder threads, one per channel
 | polls every 100 ms           |          ^
 +---------------+--------------+          | released together at each tick
                 ^                    tick trigger (one thread)
                 | command queue (10)
        MQTT library thread           status reporter (one thread) --> HTTP POST /status, MQTT video/status
        (checks the command)          sensor collector (one thread) --> sensor CSV files
        MQTT supervisor (one thread, keeps the connection)

 status_server process:  4 worker threads, one listener, one MQTT supervisor
```

- The stage threads are the "capture thread -> encode thread -> store thread" the assignment asks
  for. The queue between two stages is `StageQueue`, built from `std::mutex` and
  `std::condition_variable`; a lock-free implementation can be chosen in the configuration (4.8).
- The end and the exception of a stage thread travel through `std::promise` and `std::future`.
  `CapturePipeline::wait()` joins every thread and returns the reason of the first failure.
- One trigger thread releases all capture threads together at every tick (4.2).
- A blocking call lives only in the thread whose work it is (P2): reading video in the capture
  threads, encoding and file writing in their stage threads, HTTP and MQTT publishing in the status
  thread, the sensor and its files in the sensor thread.
- One way leads into the main thread: the command queue. The thread of the MQTT library checks only
  the form of a command and puts it into the queue.
- The status server is a separate executable. One worker thread serves one connection; what the
  workers share is `StatusStore`, guarded by a mutex, and the history when the server was started
  with `--db`.

An event loop was the first plan, and its skeleton was built and then removed (2026-12-27). An
event loop gathers work that waits long and computes briefly, such as sockets and timers, on one
thread. The work here is the opposite: decoding, encoding and file writing hold a CPU or a disk for
a long time, and on a loop they would stall everything else. What remains of the idea is "one place
decides", and that is the main thread.

### 3.5 Message Flow

Frames:

```text
 common tick n
   -> every channel produces one frame and stamps it with steady_clock
   -> frame set n
   -> SyncVerifier: latest - earliest <= 2 ms ?
        locked   -> encode each channel with libx264 -> interval file per channel + index file
        rejected -> not encoded. counted in the status, the change of state is logged
```

Commands:

```text
 POST /control (status_server) -> check -> MQTT video/control (QoS 1)
   -> MqttClient of the collector -> check -> command queue -> main thread
   -> ControlDispatcher: action -> reduceControl -> effects
   -> CollectorController (IControlTarget): stop / start / set_channel_count
```

Status:

```text
 every 20 s: StatusReporter -> CollectorController::makeStatusInput() -> StatusBuilder -> status JSON
   -> HTTP POST /status (status_server stores it, GET /status hands it out)
   -> MQTT video/status
```

### 3.6 State Management

Shared state is guarded by a mutex of its owner, and a reader gets a copy:
`CapturePipeline::get_status()`, `SensorCollector::get_latest()`, `StatusStore::get_latest()`. No
lock is held across a blocking call or a call into another component.

The values of a status are gathered once per period, on the status thread only. `fps` and `locked`
are differences of two running totals. A worst value cannot be had from a difference, so the
pipeline keeps "the worst since it was last read" and resets it when it is taken. Such a value can
have one reader only, which is why one status is built per period and the same content goes to HTTP
and to MQTT.

### 3.7 Time Contract

| What | Period | Deadline | Observed worst | Condition |
|---|---|---|---|---|
| Capture tick | 1 / fps (33.3 ms at 30 fps) | 2 ms between the channels of a set | 0.771 ms | the assignment's condition, one hour, Windows 11, Ryzen 7 7800X3D |
| Capture tick | the same | the same | 0.072 ms | the same hour on Ubuntu 24.04, i7-8700 |
| Wait for a late channel | per tick | 8 ms (`capture.release_wait_ms`), then the tick is released without it | 2 of 107,995 sets were lost this way in the first one-hour run, 0 of 107,997 in the last | one hour each |
| One interval boundary: closing four files to disk | every 180 s | shorter than the packet queue takes to fill: 64 packets at 120 packets per second, 0.53 s | 233 ms (Windows), 157 ms (Linux) | 20 boundaries in one hour |
| Status report | 20 s | 3 s to connect, 3 s to answer | 2.0 s until the connection failed with no server | a run without the server |
| Stop | on request | 30 s (`shutdown.drain_limit_ms`) to save what is queued, then the rest is counted and given up | | unit tests with a slow encoder |

### 3.8 Built in Stages

The structure above was not designed in one step. Each stage kept what the one before had proved,
changed one thing, and was measured before the next began. The condition is the assignment's
unless a row says otherwise.

| Stage | What was added | What the measurement showed |
|---|---|---|
| 1. A working pipeline | capture -> encode -> store over mutex queues; every channel waits for the tick on its own timer; capture threads at raised priority | 215 s with server, broker and sensors running: 4 of 6,444 sets rejected, worst offset 5.198 ms. Per-channel counters showed why: four channels 7.6 ms late together passed, one channel 2.1 ms late alone failed |
| 2. One trigger | a single thread releases every capture thread at the tick | worst offset 0.445 ms, but a thread that woke after the release missed its tick: 8 incomplete sets in 2 x 120 s |
| 3. A trigger that waits, without yielding | the trigger waits up to 8 ms for a channel that is not ready; waiters hold their core for the last 2 ms instead of yielding it | 300 s: 8,993 sets, 0 rejected, worst offset 0.627 ms, 2.44 cores, 1,873 MB |
| 4. Reading ahead | file channels are decoded on a thread of their own into a bounded queue; a missed tick now logs where the time went | one hour had lost 2 sets to reads of up to 43 ms. The longest read of a file channel went from about 30 ms to 0.02 ms |
| 5. Live inputs | the ticks start only when every channel holds its first picture; a live source is read on while the others open; a camera or stream holds three pictures back (jitter buffer) | a webcam and three RTSP streams: 58 of 2,478 sets lost at the start became 6 of 4,209 spread over the run. Late webcam frames per hour: 31 without the buffer, 2 with it |
| 6. Stages as classes, layers checked | one class per stage, shared state in `StageContext`, `tools/check_layers.sh` | four reversed dependencies found and removed; a stage can be tested without threads |
| 7. A choice of queue | `IStageQueue` with the mutex queue and a lock-free one (Michael and Scott, bounded) | 32 conditions with 4K input on the i7-8700: the same ones passed and failed with either queue, at the same CPU. The default stays the mutex queue. A wait-free queue was not built |
| 8. Reused picture buffers | `BufferPool` hands a finished buffer back to the reader instead of allocating one per picture | filling one 1920x1080 picture: 0.78 to 0.86 ms with a new buffer, 0.29 to 0.31 ms with a reused one, and the 761 page faults per picture are gone (Windows) |
| 9. Encoding a set together | `EncoderGroup`: the pictures of one set are encoded on one thread per channel, and the stage goes on when all are done | with one thread per encoder (`encoder.threads` 1): 2,639 frames dropped in 60 s before, none after, at 780 MB. With the encoder's own threading (the default, 1,691 MB) nothing changed |
| 10. Storage that fails safely | a failed write stops only that channel until the next keyframe; a closed file is synced before it is indexed; storing stops at 90 % disk usage | full disk and usage limit run on Linux (memory disk) and Windows (1 GB NTFS virtual disk): storing stopped and came back, collection never stopped, no missed tick |
| 11. The channel count while running | `set_channels` adds or removes only the fourth channel, at a tick number every thread agrees on | the other three channels keep their ticks, their files and their session folder |

After stage 11 the one-hour run of section 1.1 was repeated on both machines; that table is its result.

---

## 4. Key Design Decisions

Eight decisions carry the design. Each names the section of [docs/design.md](docs/design.md) that
holds its specification and its measurements; section 4.9 lists all twenty-three.

### 4.1 Why the Timestamp Is Taken at the Tick, by One Clock

A timestamp from the input cannot be the reference. The time in an MP4 file starts at zero in every
file, and a webcam and an RTSP stream each run their own clock. So every frame is stamped with
`std::chrono::steady_clock` by the capture thread, at the moment it is released at the tick.

If the channels ran freely at 30 fps each, the distance between their nearest frames would settle
at some value between 0 and 16.7 ms, and stay there. So all channels share one clock of ticks
(`FrameClock`). The time of tick n is computed as `base + n / fps` and never accumulated, so an hour
of running adds no error.

The stamp is the time the picture was picked up, not the time it was made. The picture had arrived
earlier and was waiting. The sync verdict compares pick-up times; how long each picture waited is
measured separately and logged per channel (`picture_age_us`), because the verdict cannot see it.
(design.md 4.1, 4.2, 4.6)

### 4.2 Why One Trigger Releases Every Channel

With a timer per channel, four threads are late by four different amounts, and the difference is
the offset. Being late together is harmless. So one thread (`TickTrigger`) wakes the capture
threads 2 ms before the tick and releases them all with a single store. This is the shape of a
real rig, where one frame-sync signal triggers every camera.

A channel that is not ready at the tick is waited for, up to 8 ms. Everyone is then late together
and the set stays synchronized. Past 8 ms the tick is released without that channel and the set is
counted as incomplete.

For the last 2 ms the waiting threads hold their core instead of sleeping or yielding. A thread
that yields hands its core to whatever is ready on it, and an encoder thread can keep it for
milliseconds. The cost is one core for 2 ms per tick per thread, about 6 % of a core each at
30 fps. `capture.tick_wait: sleep` trades it back: 0.15 to 0.28 cores less, and threads that land
8 to 10 times later after the tick, still inside 2 ms in what was measured. (design.md 4.11, 4.20)

### 4.3 Why Only Verified Sets Are Encoded

The verdict is one rule: the latest timestamp of a set minus its earliest is at most 2 ms, and
every channel is present. A set that fails is not encoded; it is counted and the change of state is
logged. What is on disk is therefore always within 2 ms, and the k-th picture of every channel file
belongs to the same tick.

Dropping has a price. One channel's problem becomes every channel's loss: with N channels that each
miss a tick with probability p, a set is lost with probability 1 - (1 - p)^N, close to N p. The
verdict (a criterion) and what follows it (a policy) are therefore separate. With
`sync.rejected_set: store` the pictures a failed set has are stored all the same, and every such
set is listed in `unlocked.csv` with its tick, the verdict, the offset and the channels stored.
Without that list a stored set could not be told from a verified one. (design.md 4.3, 4.21)

### 4.4 Why Every Queue Has a Ceiling

When the encoder falls behind, uncompressed pictures pile up. One 1080p picture is about 3.1 MB;
four channels at 30 fps are about 373 MB per second. Without a ceiling the memory ends first.

`StageQueue` hands the item it pushed out back to the caller, who counts and logs it, so nothing
disappears silently. The counts are in the status (`dropped_frames`, `dropped_packets`). On a stop
the queues are closed and drained: the encoder flushes what it holds, the store thread writes what
is left, and after 30 s the rest is given up and counted. (design.md 4.4, 4.8)

### 4.5 Why the Server and the Broker Are Assumed to Fail First

HTTP and MQTT calls are made on their own thread, so capture, encoding and storing never wait for
a peer. `StatusReporter` does not pile up what it could not send. At most one status is in flight;
an undelivered one is replaced by the next, newer one. A failed send is retried once after 10 s
with the status of that moment, and then the normal period resumes. The broker connection is
re-established after 2, 4, 8, 16 s, at most 30 s, and the subscription is made again each time.
(design.md 4.5, 4.9)

### 4.6 Why a Change Is Bounded by a Tick Number, Not by a Time

`stop` and `start` leave the process running and take down or bring up only the pipeline; the main
thread alone does it. `set_channels` goes further and does not stop the pipeline at all: only the
fourth channel comes or goes.

Changing one part must not cost the availability of the parts that do not change. For that, every
thread must know the moment of the change as the same value. If each thread read "from now on" by
itself, some tick would be captured with three channels and judged with four. So the change is
given a tick number (`ChannelPlan`), and capture, trigger, set assembly, verdict and encoding all
ask for the channel count by tick number. The tick number travels with the frame through the
queues, so however far a stage is behind, one tick is handled with one channel count everywhere.
It is the method of bounding a reconfiguration by a sequence number (an epoch) instead of a time.
Interval boundaries are counted the same way, in ticks and not in the time the store thread happens
to run, so all channels and the sensor files change files at the same boundary.
(design.md 4.7, 4.10, 4.22)

### 4.7 Why a Storage Failure Stops Storing and Nothing Else

A failed write does not remove the channel and does not stop the collection. The packets of that
time are dropped and counted per channel (`write_failures`, `storing` in the status), and the
channel comes back by itself at its next keyframe, which the store stage asks the encoder for.
A full disk or a short I/O error goes away when room is made; a process that had stopped would
stay stopped until someone restarted it.

Three more rules follow the same line.

- A closed interval file is flushed to the disk (`fsync`, `FlushFileBuffers`) before it is entered
  in the index. A successful `write` only means the data reached the page cache.
- Sensor rows are written one by one without a buffer, so a failed row is known when it fails; a
  half-written row is cut off.
- Storing stops before the disk is full, at 90 % usage (`storage.disk_usage_stop_percent`), checked
  when an interval file is opened. A full disk is not this program's problem alone, so a user of a
  shared resource steps back at a high watermark and not at `ENOSPC`. It does not resume by itself
  when the usage falls, to avoid switching on and off around the limit; `stop` and `start` resume it.

(design.md 4.16, 4.17, 4.23)

### 4.8 Why Alternatives Are Kept Behind an Interface and Measured

Where two ways were possible, both were built behind one interface, measured under the same
condition, and the default was chosen from the numbers. The alternative stays selectable.

| Choice | Key | Default | What the measurement said |
|---|---|---|---|
| Queue between the stages | `queue.backend` | `mutex` | `lock_free` changed neither which conditions passed nor the CPU (32 runs, 4K input) |
| Waiting for the tick | `capture.tick_wait` | `spin` | `sleep` saves 0.15 to 0.28 cores and wakes 8 to 10 times later |
| Encoder binding | `encoder.backend` | `x264` | `ffmpeg` (the same libx264 through libavcodec) gave the same bytes in the same time per picture; 100 runs of 30 s each on Linux, none with a rejected set |
| HTTP client | `status.http_client` | `curl` | one hour with each on both systems: no rejected set and nothing dropped with either |
| Camera library | `capture.channels[].backend` | `opencv` | with the camera at hand ccap delivered 15 pictures per second, half of what was asked |
| A rejected set | `sync.rejected_set` | `drop` | the assignment asks for verification before encoding; `store` is for a consumer who would rather have three channels than none |

Two things were measured first and built only because they paid: the buffer pool (section 3.8,
stage 8) and encoding a set together (stage 9). (design.md 4.15, 4.18, 4.19, 4.20, 4.21)

### 4.9 All Decisions

| design.md | Decision |
|---|---|
| 4.1 | timestamps come from one clock of this program |
| 4.2 | every channel produces its frame at a common tick |
| 4.3 | only a set that passes the verdict is encoded |
| 4.4 | queues have a ceiling and drop their oldest item |
| 4.5 | the server and the broker are assumed to fail first |
| 4.6 | each channel wakes at the tick and stamps the frame; decoding is done before the tick |
| 4.7 | interval boundaries are counted in tick numbers |
| 4.8 | a stop saves what is queued |
| 4.9 | one status is built per period and sent to every receiver |
| 4.10 | a control command stops and starts the pipeline, not the process |
| 4.11 | all channels wake on one signal |
| 4.12 | the ticks start after every channel holds its first frame |
| 4.13 | a live input holds a few frames back before handing them out |
| 4.14 | a repeated webcam picture is counted and passed on |
| 4.15 | the queue between the stages is chosen in the configuration |
| 4.16 | a channel whose write failed is stored again from its next keyframe |
| 4.17 | a closed interval file is flushed to disk before it is indexed |
| 4.18 | picture buffers are reused |
| 4.19 | the channels of one set are encoded together |
| 4.20 | the way of waiting for the tick is chosen in the configuration |
| 4.21 | whether a rejected set is dropped or stored is chosen in the configuration |
| 4.22 | the channel count changes while the pipeline runs |
| 4.23 | storing stops when the disk usage reaches the limit |

---

## 5. Safety and Security Design

- No output moves a mechanism, so there is no safety state machine.
- Control commands are accepted from `video/control` only. An unknown command or a value out of
  range is refused and the reason is logged.
- The broker and the server use no accounts, so the configuration file holds no secret.
- Both connections can use TLS. An address that says `https://` or `ssl://` is TLS; `http://` or
  `tcp://` is plain.
- Verification is server-side authentication. The collector and the server check the peer's
  certificate against a CA file (`tls.ca_file`, `--tls-ca`) and its name against the host of the
  address. A peer that fails either is not talked to, and the send is counted as failed. There are
  no client certificates.
- The certificates come from a self-signed test CA made by `tools/make_test_certs.sh`. Private
  keys are not in the repository.
- A server that cannot read its certificate or key does not start.
- Every value from outside is checked before it is used (P3): lengths and counts in a status, the
  size of a received MQTT message (1024 bytes), the request body of the server (64 KiB), the
  picture size a camera or a file reports, each configuration key against its range.

---

## 6. Communication Protocols

### 6.1 Status JSON

Sent by HTTP POST to `/status` and published to `video/status`, once per period.

```json
{"collector_id":"collector01","timestamp":"2026-11-29 21:57:06.729",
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

| Field | Type | Definition | Checked on receipt |
|---|---|---|---|
| `collector_id` | string | the collector's name from the configuration | letters, digits, `_`, `-`; 1 to 64 characters |
| `timestamp` | string | local time the status was built | `YYYY-MM-DD HH:MM:SS.mmm` |
| `state` | string | `running` or `stopped` | one of the two |
| `target_fps` | integer | the configured common frame rate | 20 to 30 |
| `channel_status[]` | array | one entry per channel | 3 or 4 entries |
| `channel_status[].id` | integer | channel number, from 0 | 0 to 3 |
| `channel_status[].fps` | 1 decimal | frames captured since the previous status, divided by the time passed | 0 to 1000 |
| `channel_status[].queue_length` | integer | frames of that channel waiting to be encoded | not negative |
| `channel_status[].storing` | boolean | true while that channel is being written to a file | boolean; read as true when absent |
| `channel_status[].write_failures` | integer | packets of that channel not stored since the start | not negative; read as 0 when absent |
| `sync_status.max_offset_ms` | 2 decimals | worst offset between channels since the previous status | 0 or more |
| `sync_status.locked` | boolean | true when sets were verified since the previous status and none failed | boolean |
| `sensor_status` | object or null | the latest sensor sample, 2 decimals | three numbers, or null |
| `stored_files` | string array | files closed most recently, `session folder/file`, oldest first, at most 16 | at most 16, each 1 to 255 characters |
| `rejected_sets` | integer | sets not encoded since the start: above 2 ms and incomplete together | not negative |
| `dropped_frames` | integer | frames dropped by the full frame queue since the start | not negative |
| `dropped_packets` | integer | packets dropped by the full packet queue since the start | not negative |

A status that fails a check is refused with 400 and the reason.

### 6.2 Control JSON

```json
{"command":"start"}
{"command":"stop"}
{"command":"set_channels","count":3}
```

| Command | What the collector does |
|---|---|
| `stop` | stops capturing, saves what is queued, and waits. The process stays; `state` becomes `stopped` |
| `start` | collects again, into a new session folder |
| `set_channels` | uses the first N configured channels, N being 3 or 4. While collecting, only the fourth channel comes or goes |

### 6.3 Server API

The specification is [docs/openapi.yaml](docs/openapi.yaml).

| Request | Response |
|---|---|
| `POST /status` | 200 `{"result":"ok"}`. 400 `{"error":"..."}` for a body that fails a check. 500 when the history cannot be written |
| `GET /status` | 200 and the last status received, with `received_at` added. 404 when none was received |
| `GET /status/history?limit=N` | 200 `{"count":n,"statuses":[...]}`, newest first. `limit` is 1 to 1000, 20 without it. 503 from a server started without `--db` |
| `POST /control` | 200 `{"result":"published"}` once the broker acknowledged it. 400 for a body it cannot read. 503 when the broker cannot be reached |

The server runs 4 worker threads, keeps 10 connections waiting and closes one more at once, and
keeps a connection alive for 2 s. The three values come from an experiment over every combination
of idle clients and waiting commands (docs/usage.md, section 8).

### 6.4 Stored Files

```text
output/
└── collector01_20261129_215346/            one folder per start: {collector_id}_{YYYYMMDD_HHMMSS}
    ├── ch0_20261129_215346.h264            channel 0, first interval
    ├── ch0_20261129_215646.h264            channel 0, second interval
    ├── ...
    ├── sensor_20261129_215346.csv          sensor readings, the same intervals
    ├── index.csv                           one row per closed video file
    └── unlocked.csv                        only with sync.rejected_set: store
```

| File | Layout |
|---|---|
| `chN_*.h264` | H.264 Annex B. Every file starts with a keyframe, so each can be played on its own |
| `sensor_*.csv` | `no,time,temperature,humidity,acceleration`. `no` runs on through the files of a session; `time` is local time; values have two decimals. The same layout is read by `CsvSensorSource`, where a row is at most 256 characters and `#` comments and a header row are skipped |
| `index.csv` | `segment,channel,file,first_tick,last_tick,packets,bytes,cut_mode,starts_with_keyframe` |
| `unlocked.csv` | `tick,verdict,max_offset_us,stored_channels` |

---

## 7. Failure Detection and Recovery

| Peer | Detection | Recovery |
|---|---|---|
| Network stream | open 5 s, read 3 s, no new frame for 3 s. The end of a stream counts as a loss | the connection is closed and opened again after 2 s. Meanwhile `read()` answers `retry` and the run goes on; sets without that channel are rejected as incomplete. A failure at the first open is a configuration error and ends the run. A stream that comes back with another picture size is not accepted |
| Status server | no 200 within 3 s to connect and 3 s to answer | one retry after 10 s with the newest status, then the normal period. Every send opens a new connection, so a server that came back is reached at the next send |
| History file of the server | cannot be opened at the start; a write or a read fails while running | a server that cannot open it does not start. A status that could not be written is still kept as the last status and answered with 500; the collector counts a failure and sends again after 10 s |
| Collector, seen from the server | a status or a command that cannot be read | refused with 400, the reason logged. The status it held is kept |
| MQTT broker | a connection attempt not finished in 3 s; keepalive 20 s | reconnects. The wait starts at 2 s, doubles on each failure, at most 30 s, and returns to 2 s once connected. The subscription is made again on every connection. A publish while disconnected fails at once |
| Broker acknowledgement | none within 3 s of a publish | the collector retries once after 10 s; the server answers 503 |
| Sensor CSV | a row cannot be parsed | the row is skipped and counted |
| Video file write | the file cannot be opened; a write is short | the file is closed and writing resumes in a new file at the next keyframe. The channel is not removed and collecting does not stop. Packets of that time are dropped and counted per channel |
| Sensor file write | the file cannot be opened; the header or a row is short | a half-written row is cut off, the row is dropped and counted, the next row is tried again. Reading the sensor and reporting go on |
| Disk usage | the usage read just before an interval file is opened is at or above `storage.disk_usage_stop_percent` | no new file is opened. Packets and sensor rows are dropped and counted. Collecting goes on. Storing resumes only at a `start` after a `stop` |
| Encoder falls behind | a queue is full | the oldest item is dropped and handed back; counted in the status |
| A channel not ready at the tick | the trigger's wait of 8 ms runs out | the tick is released without it; the set is rejected as incomplete; a `tick missed` line records where the time went |
| Repeated webcam picture | byte for byte the previous picture | passed on and counted in the log; the set passes |
| Stop request | | what is queued is saved; after 30 s the rest is given up and counted |

---

## 8. Logging

```text
[I][18:16:13.720][1152] [sensor ][LIFE] opened source=csv_sensor path=... loop=false
 |  |             |      |        |     content: lower-case verb phrase, then key=value
 |  |             |      |        category tag
 |  |             |      device tag
 |  |             thread id
 |  time to the millisecond
 level
```

- Device tags: `app config bus loop capture sync encode store sensor status mqtt server test`.
- Category tags: `LIFE CFG NET TX RX CMD STAT HW PROT SYS TEST`.
- Written to the console and to a file: `logs/collector.log`, `logs/status_server.log`, next to
  where the program is started. The file is rotated at 5 MiB and three files are kept, so the log
  never takes more than 15 MiB.
- If the file cannot be opened the program goes on with the console alone and says so in one line.
- Every record is flushed at once. At a few lines per minute it costs nothing, and an abnormal end
  loses no line.
- A refusal or a drop always carries its reason:
  `storing stopped reason=disk_usage channel=0 tick=600 usage_percent=90 limit_percent=90`.

---

## 9. Configuration

One JSON file, read with `collector --config <file>`; the example is
[config/collector.example.json](config/collector.example.json). A missing key takes its default. A
value outside its range is refused with the reason and the collector does not start. A key that is
not known, a misspelt one for example, is refused the same way and named in the error: an ignored
key would silently fall back to a default, and a wrong input should surface at the earliest
boundary. Every key with its default and range is in section 9 of [docs/design.md](docs/design.md).

| Section | Keys |
|---|---|
| `capture` | `fps` (20 to 30), `channels[]` (3 or 4; a webcam channel may name its library with `backend`: `opencv` or `ccap`), `decoder_threads`, `release_wait_ms`, `tick_wait` (`spin` or `sleep`), `read_ahead_frames` (4; 0 turns it off), `jitter_buffer_frames` (3; 0 turns it off) |
| `encoder` | `backend` (`x264` or `ffmpeg`), `preset`, `zerolatency`, `threads` |
| `storage` | `output_dir`, `segment_seconds` (180), `cut_mode`, `disk_usage_stop_percent` (90; 0 turns it off) |
| `queue` | `frame_sets`, `packets`, `backend` (`mutex` or `lock_free`) |
| `sync` | `rejected_set` (`drop` or `store`) |
| `status` | `server_url`, `http_client` (`curl` or `httplib`), `period_s` (20 to 30), timeouts, `retry_delay_s` |
| `mqtt` | `broker_url`, `client_id`, `status_topic`, `control_topic` |
| `tls` | `ca_file`: the CA the server and the broker are verified against. Required with `https://` or `ssl://` |
| `sensor` | `type`, `path`, `loop`, `period_ms`, `seed`, value ranges |
| `shutdown` | `drain_limit_ms`: how long a stop may go on saving what is queued |

---

## 10. Build

Windows 11 x64, from an ordinary prompt (cmd or PowerShell):

```bat
build_3rdparty_window.bat         REM x264, FFmpeg, OpenCV, OpenSSL. once, about ten minutes
build_project_window.bat          REM configure, build, run the unit tests
build_docker_window.bat           REM base image, then the status server image
```

Ubuntu 24.04 x64:

```bash
sudo apt-get install -y build-essential cmake ninja-build nasm pkg-config libssl-dev
3rdparty/build_3rdparty.sh
./build_project_linux.sh
./build_docker_linux.sh
```

The shortest run is the integration test: the real collector for 15 seconds on the sample video
and sensor file in the repository, with 17 checks on what was stored and logged.

```bash
bash tools/run_integration_test.sh
```

The assignment's condition:

```bash
bash tools/make_test_video.sh 4 60 30 output/testvideo
```

```bat
docker compose --env-file docker/versions.env up -d
build\collector.exe --config config\collector.example.json --duration 200
docker compose --env-file docker/versions.env down
```

Requirements, the reasons behind the build scripts, TLS, and what each command prints are in
[docs/usage.md](docs/usage.md).

Every third-party library is pinned and committed under `3rdparty/`. Nothing is downloaded during
a build.

| Library | Version | Used for | License |
|---|---|---|---|
| x264 | stable b35605ac | H.264 encoding | GPL-2.0-or-later |
| FFmpeg | 8.0.1 | demuxing and decoding files and streams; one encoder, libx264, for `encoder.backend`: `ffmpeg` | GPL-2.0-or-later as built here (`--enable-gpl --enable-libx264`) |
| OpenCV | 4.14.0 | webcam; `core`, `imgproc`, `videoio` only | Apache-2.0 |
| ccap | 1.7.4 | second camera library of the webcam | MIT |
| Eclipse Paho MQTT C | 1.3.16 | MQTT client | EPL-2.0 or EDL-1.0 |
| OpenSSL | 3.5.9 | TLS for HTTP and MQTT. Built from the archive on Windows, the system's on Linux | Apache-2.0 |
| cpp-httplib | 0.67.0 | HTTP client and server | MIT |
| libcurl | 8.23.0 | second HTTP client of the status | curl |
| SQLite | 3.54.1 | status history of the server | public domain |
| nlohmann/json | 3.12.0 | JSON | MIT |
| spdlog | 1.16.0 | logging | MIT |
| Catch2 | 3.11.0 | tests | BSL-1.0 |

x264 is linked statically, so the `collector` executable falls under the terms of the GPL. FFmpeg
is built with its libx264 encoder and is GPL in this build as well. The status server builds
without the video libraries (`BUILD_COLLECTOR=OFF`).

---

## 11. Test Strategy

```bat
build\collector_tests.exe
```

448 test cases, 54,417 assertions (Windows x64, `Release`, 2026-12-28). The same 448 run on Ubuntu
24.04 with GCC 13.3: 54,722 assertions. Four need a real broker and are skipped unless it is named
in the environment.

| Kind | Covers |
|---|---|
| Unit | queues, the tick clock, the sync verdict, set assembly, configuration, status JSON, control commands, address checks, sensor inputs, file writers, the disk guard, the buffer pool |
| Stage, without threads | each stage class fed by hand through its queue |
| Integration, in process | the pipeline from capture to files, stop and restart, a change of the channel count while running, the HTTP sender against the real server over a socket, the server under load, an HLS stream with a lost server |
| Failure injection | a file that refuses to open or writes short (`ISegmentFile` fake), a slow encoder at a stop, a source that fails its first read, a broker that is not there |
| Integration, executable | `tools/run_integration_test.sh`, 17 checks |
| Experiment | `"[experiment]"`, hidden by default: the measurements behind the server's limits |
| Static | `tools/check_layers.sh`, clang-format, clang-tidy on product code |

Measured runs, each recorded with its log in `docs/experiments/`:

| Run | Result |
|---|---|
| One hour, files, Windows and Linux | the table of section 1.1 |
| One hour, a webcam and three public 1080p RTSP streams | 107,921 sets, 1,575 rejected (1.46 %), every one of them lacking a frame: a stream stood still for up to 5 s (1,505 sets), a late frame (51), a late wake-up (19). No complete set above 2 ms; worst offset 0.954 ms |
| Presets `ultrafast` to `medium`, 120 s each | no preset lost a set; 1.43 to 4.04 cores, 955 to 2,782 MB |
| 4K input, one to four 3840x2160 channels | with `ultrafast` and more decoder threads the Ryzen runs four with nothing rejected; the i7-8700 runs one |
| Broker stopped for 35 s in a 215 s run | collection went on; reconnected and subscribed again |
| Full disk; disk usage limit | storing stopped and resumed as specified on both systems; no missed tick |

---

## 12. Source Layout

```text
collection-system/
├── 3rdparty/                     pinned third-party libraries and their build script
├── config/                       example configuration
├── docker/                       base and server images, broker configuration, image versions
├── docs/
│   ├── usage.md                  build, run, stored files, measurements
│   ├── design.md                 full record of the design decisions
│   ├── openapi.yaml              API of the status server
│   └── experiments/              every measurement, with its log
├── src/
│   ├── app/                      collector executable (assembly root), ControlDispatcher, CollectorController
│   ├── server/                   status_server executable, StatusServer, StatusStore, IStatusHistory, IControlPublisher
│   ├── component/                StatusBuilder
│   ├── sensor/                   SensorCollector
│   ├── pipeline/                 CapturePipeline, CaptureStage, EncodeStage, EncoderGroup, StoreStage, StageContext,
│   │                             ChannelPlan, TickTrigger, FrameClock, FrameSetAssembler, SyncVerifier,
│   │                             IStageQueue, StageQueue, LockFreeStageQueue
│   ├── source/                   IVideoSource and ISensorSource with their implementations
│   ├── encoder/                  IEncoder, X264Encoder, FfmpegEncoder
│   ├── storage/                  SegmentWriter, ISegmentFile, NativeSegmentFile, IndexFile, UnlockedFile,
│   │                             SensorFileWriter, DiskGuard
│   ├── network/                  StatusReporter, IStatusSender and its senders, MqttClient
│   ├── protocol/                 StatusJson, ControlCommand
│   ├── config/                   AppConfig
│   ├── model/                    value types and limits
│   └── core/, util/              BoundedQueue, Logger, TickWaiter, TimeText, ServerUrl, BufferPool
├── tests/                        Catch2 tests and sample data: video, HLS, sensor CSV
├── tools/                        integration test, test video generator, layer check, measurement scripts
├── build_3rdparty_window.bat     x264, FFmpeg, OpenCV, OpenSSL
├── build_project_window.bat      configure, build, test
├── build_docker_window.bat       base and server images
├── compose.yaml                  broker and status server
└── CMakeLists.txt
```

---

## Appendix A. Design Problems in a Legacy System

Not applicable. This is a new system. The problems found in its own earlier stages, and what
replaced them, are in section 3.8.

## Appendix B. Field Verification Items

| # | Item | How to verify |
|---|---|---|
| B.1 | The units of the sensor values. The assignment's example (24.5, 60.2, 0.03) does not state them; °C, %RH and m/s² are assumed | ask the author of the assignment, or read the specification of the real sensor |
| B.2 | Whether the capture threads wake within 2 ms of each other on the target machine | measure with a `Release` build on that machine and record it in section 3.7 |
| B.3 | Several webcams at once. One was opened on Windows and two together on Linux; RTSP was run with four public streams | connect the devices and check by hand |
| B.4 | The margin on Linux. A 4-core laptop ran the assignment's condition for an hour with nothing rejected at 4.7 hardware threads of 8; it has little room left | a longer run on the target machine |
| B.5 | Why a capture thread that was signalled is sometimes not running 10 ms later on Windows. One traced case had every core busy and another capture thread of the same priority on its core for 8.8 ms. Whether the other cases are the same is not established | a scheduler trace of more cases |
| B.6 | A full disk and the usage limit on the real storage device of the collecting machine. Verified on a memory disk (Linux) and a 1 GB NTFS virtual disk (Windows) | the same two runs with the output folder on that device |

## Appendix C. Unimplemented and Unverified Items

| Item | Status |
|---|---|
| A GMSL capture device | not implemented; there is no hardware. It would be one more `IVideoSource` |
| A wait-free queue | not built. The lock-free queue already changed nothing measurable |
| Client certificates and accounts | not used. TLS verifies the server side only |
| `https` network streams | refused. FFmpeg is built without TLS |
| A Dockerfile for the collector | none. The container the assignment asks for is the server |
| Deleting the status history, or querying it by time | not implemented. The newest 100,000 statuses are kept |
| The buffer pool on the camera path | not applied. That path includes a colour conversion and was not measured |
| Shared libraries per layer, pimpl | not done (section 3.2) |
| Several webcams at once on Windows | not verified: one USB camera was at hand |
| Runs longer than one hour | not verified: the longest sync measurement is 3,600 s |
| `tick_wait: sleep` under heavy load or for one hour | not measured |
| A 4K camera or a 4K network stream | not at hand; 4K was measured with files |
| The rare missed tick on Windows while other programs load the machine | seen, cause not established (B.5) |
