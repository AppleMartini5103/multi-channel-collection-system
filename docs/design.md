# Design Document of the Multi-Channel Video and Sensor Data Collection System

> Status: the document as of the end of the implementation (2026-11-30). What was not verified is written in Appendix A, and whether each item is implemented is written in Appendix B.
> "Open Items" at the end of this document lists the decisions that wait for user confirmation. Nothing remains now.
> The document that shows the structure in one read is `README.md` at the repository root (the system design document). This document is the record that holds the specification table and the measured values of every decision. How to build and run is in `docs/usage.md`.

## 1. Introduction

### 1.1 Purpose

A multi-channel video and sensor data collection system based on the GMSL interface is implemented in simulation mode without hardware.
It captures 3 to 4 video channels at the same instant, verifies the timestamp offset between channels, encodes them with H.264 and stores them in a new file at every fixed interval.
It records sensor values periodically, reports its status to a server, and receives control commands that pass through the server.

### 1.2 Scope

| Directory | Contents |
| --- | --- |
| `src/` | The collection system (the subject of this document) |
| `src/server/` | The REST server that handles status aggregation and control commands |
| `tests/` | Unit tests |
| `tools/` | The integration test script `run_integration_test.sh`, the test video generation script `make_test_video.sh`, the stepwise measurement script by input size `step_channels.sh`, the test certificate generation script `make_test_certs.sh` |
| `3rdparty/` | External libraries committed with pinned versions |
| `docs/` | The usage guide (`usage.md`), the design document, the OpenAPI spec, the diagrams of the readme (`images/`), the experiment records |

### 1.3 Terms

| Term | Meaning |
| --- | --- |
| Channel | One video input. At least 3 and at most 4 |
| Capture tick (tick) | The common instant at which every channel produces a frame. The n-th tick is `base time + n / fps` |
| Frame set (frame set) | The collection of the frames that the channels produced at one tick |
| Locked (locked) | The state in which the difference between the latest timestamp and the earliest timestamp of a frame set is 2 ms or less |
| Loop thread | The main thread of the collector. The only thread that runs the command queue and makes the decisions to build and tear down the pipeline |
| Stage thread | A dedicated thread that handles capture, encode or store |

### 1.4 Development Environment

| Item | Value |
| --- | --- |
| Language | C++17 |
| Build | CMake 3.16 or later + Ninja, `Release` |
| Warning policy | MSVC `/W4 /WX /utf-8`, GCC and Clang `-Wall -Wextra -Wpedantic -Werror` |
| Verified environment | Windows 11 x64, Visual Studio 2022 Build Tools (MSVC 14.44) |
| Verified environment (Linux) | Ubuntu 24.04 x64, GCC 13.3. The collector and the server were built, and the unit tests and the integration test passed. The results of the long runs are in A.4 |

## 2. System Context

### 2.1 Context Diagram

```text
   +--------------+   REST    +----------------------+
   |  operator    |---------->|  status server       |
   |  (HTTP)      |<----------|  GET /status(/history)|
   +--------------+           |  POST /control       |
                              +---+--------------+---+
                 HTTP POST /status ^              | MQTT video/control
                                   |              v
                              +----+--------------+---+        +-----------+
                              |  collector            |<------>|  MQTT     |
                              |  (this document)      | status |  broker   |
                              +--+------+------+---+--+        +-----------+
                                 |      |      |   |
                              file   webcam  RTSP  sensor
                              MP4/AVI        HLS   CSV / random
```

### 2.2 External Interfaces

| Peer | Direction | Address | Protocol | Rate |
| --- | --- | --- | --- | --- |
| Status server | We connect | `status.server_url` | HTTP POST `/status`, JSON | Default 20 seconds. The configuration range is 20 seconds or more and 30 seconds or less (assignment 3.4, 3.6) |
| MQTT broker | We connect | `mqtt.broker_url` | MQTT 3.1.1, QoS 1. Publishes `video/status`, subscribes to `video/control` (assignment 3.5). The topics can be changed in the configuration | The status has the same period and the same content as HTTP, commands are events |
| Video file | We read | File path | MP4, AVI (assignment 3.1) | Common fps |
| Webcam | We read | Device number | OpenCV VideoCapture (assignment 3.1). ccap if the `backend` of the channel is `ccap` | Common fps |
| Network stream | We connect | URL | RTSP, HLS (assignment 3.1) | Common fps |
| Sensor | We read | File path or none | CSV or `std::mt19937` random numbers (assignment 3.1) | `sensor.period_ms`. Default 100 ms |

## 3. Architecture

### 3.1 Design Principles

| Principle | Statement | Meaning in this system |
| --- | --- | --- |
| P1. One loop | Component code runs only on the loop thread | The decisions to build and tear down the pipeline are made by the one main thread. Requests from other threads come in only through the command queue. The pure logic (`src/component`) has no threads and no locks |
| P2. Blocking goes outside | Blocking calls are made only on dedicated threads | Video reading, encoding, file writing, HTTP and MQTT each run on their own thread. Collection continues even when the server is disconnected |
| P3. Boundary checks | Lengths and indexes that come from outside are not trusted | CSV rows, control messages and configuration values are used only after their length and range are checked |
| P4. No silent failure | Failures are answered, and drops are recorded | Each dropped frame set is logged one by one, and the cumulative count is carried in the status |
| P5. Finite resources | Every queue has a ceiling | The queues between the stages drop the oldest item at the ceiling |

### 3.2 Layers

Dependencies go only from top to bottom.

| Layer | Directory | Contents |
| --- | --- | --- |
| app | `src/app` | The assembly root `main` of the collector, `ControlDispatcher` and `reduceControl` of the control path, `CollectorController` that builds and tears down the pipeline |
| server | `src/server` | The assembly root `main` of the status server, `StatusServer`, `StatusStore`, `IStatusHistory` and its SQLite implementation, `IControlPublisher` and its MQTT implementation |
| component | `src/component` | Pure logic with no threads and no locks. `StatusBuilder` |
| sensor | `src/sensor` | `SensorCollector`, the thread that reads the sensor at every period |
| pipeline | `src/pipeline` | The capture, encode and store stages and the queues between them, the common tick, the synchronization verdict |
| source | `src/source` | `IVideoSource`, `ISensorSource` and their implementations |
| encoder, storage | `src/encoder`, `src/storage` | `IEncoder` and its two implementations (one that calls x264 directly, one that calls it through libavcodec), file writing per interval |
| network | `src/network` | HTTP transport, the MQTT client, the status sending thread |
| protocol | `src/protocol` | Serialization and checking of the status JSON and the control JSON. The collector and the server share it |
| config | `src/config` | The configuration parser and the typed configuration structures |
| model | `src/model` | Value types. Frame, frame set, decoded picture, sensor value and its range, segmentation mode, status, limit constants |
| core, util | `src/core`, `src/util` | The queue with a ceiling, the logger, time strings, tick waiting, address checking (`ServerUrl`) |

Assembly is done in only two places: `src/app/main.cpp` of the collector and `src/server/main.cpp` of the server. The other layers know each other only through interfaces.

The direction of the dependencies is checked by `tools/check_layers.sh`. It reads every `#include` in `src` and fails if a lower layer of the table includes an upper layer. Layers in the same row may include each other, and the two assembly roots (`app`, `server`) cannot include each other. There are two reasons to keep the direction one-way. The dependency graph must have no cycle so that one layer can be built and tested on its own (the acyclic dependencies principle), and the implementation layers that change often must lean on the value types and the configuration that change less so that a change does not spread downward (depend in the direction of stability). On 2026-12-27 this check found four reversed dependencies, and they were fixed: three where the configuration included the headers of `source`, `storage` and `network`, and one where `IEncoder` included `IVideoSource`. The shared value types (`value_range`, `segment_cut_mode`, `decoded_picture`) were moved to `model`, and the address checking was moved to `util`.

### 3.3 Components

| Component | Thread | Period | What it does |
| --- | --- | --- | --- |
| `ControlDispatcher` | Main thread | When there is a command, the end of the pipeline or the end of the program | Takes an action, gets the next state and the work to do from `reduceControl`, and has `IControlTarget` do the work in order |
| `CollectorController` | Main thread | When a command arrives | Builds and tears down the pipeline and the sensor collection with start and stop. A change of the channel count is done by adding one channel to or removing one channel from the running pipeline (section 4.22) |
| `CapturePipeline` | N capture, 1 trigger, 1 encode, 1 store | 1 / fps | Produces frames at the common tick, groups and verifies them, encodes them and writes them to files per interval |
| `SensorCollector` | 1 | 100 ms | Reads the sensor, keeps the latest value and writes it to a CSV per interval |
| `StatusReporter` | 1 | 20 seconds | Builds one status and sends it over HTTP and MQTT. On failure it retries once after 10 seconds |
| `MqttClient` | 1 supervisor and the threads of the library | Event | Keeps the broker connection, checks the received commands and passes them to the queue |
| `StatusServer` (separate program) | 4 workers | When a request arrives | Receives and keeps the status, answers queries, and publishes commands to the broker |

`CapturePipeline` only starts the threads and collects their ends. What each stage does is in the stage classes (split on 2026-12-27. Before the fix they were three functions of one class).

| Class | Thread | Responsibility | What it knows |
| --- | --- | --- | --- |
| `CapturePipeline` | The caller | Configuration check, start and join of the stage threads, collecting the exceptions thrown by the stages into the result. While running, it adds and removes the capture thread of the last channel (section 4.22) | The three stage classes and `StageContext` |
| `CaptureStage` | 1 per channel | Opens the source, and at every tick stamps the picture with the time and puts it in the frame queue. It counts the time the picture waited until the tick (section 4.1). It ends when its channel is removed, and a channel that comes in while running receives its first tick after it holds its first picture (section 4.22) | `IVideoSource`, `StageContext` |
| `EncodeStage` | 1 | Groups the frames by tick and verifies them, encodes the sets that passed and puts them in the packet queue | `EncoderGroup`, `FrameSetAssembler`, `SyncVerifier`, `StageContext` |
| `EncoderGroup` | 1, with 1 thread per channel | Encodes the pictures of one set together on the per-channel threads and returns when all are done (section 4.19). Between one set and the next it takes in or gives up the encoder of a channel (section 4.22) | `IEncoder` |
| `StoreStage` | 1 | Writes the packets to the interval files and leaves an index. If the configuration is `store`, it writes the list of the rejected sets (`unlocked.csv`). It requests a keyframe of the channel whose write failed | `SegmentWriter`, `IndexFile`, `StageContext` |
| `StageContext` | None (called by several threads) | What the stages share: the two queues, the start gate and the common clock, the channel count of each tick, the stop request, the status. The per-channel slots are as many as the configured channel count | `IStageQueue`, `TickTrigger`, `ChannelPlan`, `FrameClock` |
| `ChannelPlan` | None (called by several threads) | Answers the channel count of each tick number. It remembers up to 8 changes (section 4.22) | None |

Grounds for the split:

- The stages do not know each other. They know only the output queue of the stage before and the input queue of the stage after (pipes and filters). Changing the inside of one stage leaves the code of the other stages as it is.
- The variables that several threads share were gathered in one place, `StageContext`. Which lock guards which variable is closed inside one class. Before the fix the three functions could see every member of the same class, so reading one function did not tell who else used that variable.
- One stage can be tested without threads. Items are put in the queue by hand, `run()` is called, and then the queue on the other side or the file is inspected. Before the fix everything from capture to store had to run to see the encode stage alone.
- The behavior seen from outside is the same. The public functions of `CapturePipeline`, the configuration, the status, the logs and the file formats were not changed.

The first design put the components on one libuv event loop, and its skeleton (`UvLoop`, `MessageBus`, `StateSlot`) was built first. It was not adopted, and the code and libuv were removed on 2026-12-27 (user decision 2026-12-27, the history is in `docs/experiments` section 28). An event loop is a structure that gathers work with much waiting and short computation (sockets, timers) on one thread. The work of this system is the opposite. Video decoding, encoding and file writing are blocking work that holds the CPU or the disk for a long time, so putting them on the loop stops the whole loop. So, as assignment 3.2 requires, each stage has a dedicated thread and the stages are connected with queues that have a ceiling. Of the work the loop was meant to take, the only thing that remains is "decisions in one place", and the main thread does that. Only the one main thread makes the decisions to build and tear down the pipeline, and requests from other threads come in only through a queue with a ceiling. If unused code is left in place, the reader guesses the structure wrongly, and the build and the static analysis carry even what is not used.

### 3.4 Thread Model

```text
 collector process

 main thread                          capture ch0 --+
 +------------------------------+     capture ch1 --+--> frame queue --> group + verify + encode --> packet queue --> store
 | CollectorController          |     capture ch2 --+     (StageQueue)        (one thread)           (StageQueue)   (one thread)
 | start / stop / set_channels  |     capture ch3 --+
 | polls every 100 ms           |          ^
 +---------------+--------------+          | released together at each tick
                 ^                    tick trigger (one thread)
                 | command queue (10)
        MQTT library thread           status reporter (one thread) --> HTTP POST /status, MQTT video/status
        (checks the command)          sensor collector (one thread) --> sensor CSV files
        MQTT supervisor (one thread, keeps the connection)

 status_server process:  4 worker threads, one listener, one MQTT supervisor
```

- The "capture thread to encode thread to store thread" of assignment 3.2 are the stage threads. The queue between the stages is `StageQueue`, built with `std::mutex` and `std::condition_variable`. A lock-free implementation can be chosen instead by configuration (section 4.15).
- The end and the exceptions of the stage threads are passed with `std::promise` / `std::future`. `CapturePipeline::wait()` joins all threads and then returns the reason of the first failure.
- There is one capture thread per channel, and one encode thread and one store thread. The encode thread groups the frames by tick and verifies them. The pictures of a set that passed are encoded together by the encoder threads, one per channel, and the encode thread waits until all are done (section 4.19).
- One trigger thread releases all capture threads together at every tick (section 4.11).
- Blocking calls are only inside the thread that owns that work (P2). Video reading is on the capture threads, encoding and file writing are on their stage threads, HTTP and MQTT publishing are on the status sending thread, and sensor reading and the sensor files are on the sensor thread.
- The only way into the main thread is the one command queue. The thread of the MQTT library only checks the format of the command and puts it in the queue.
- The status server is a separate executable, `status_server`. One worker thread handles one connection, and what is shared is `StatusStore`, guarded by a mutex, and the status history when it is started with `--db` (`SqliteStatusHistory`, one connection guarded by a mutex). The file I/O of the history happens on the worker thread that handles the request.

### 3.5 Message Flow

Frame path:

```text
 common tick n
   -> every channel produces one frame and stamps it with steady_clock      (assignment 3.2)
   -> frame set n
   -> SyncVerifier: latest - earliest <= 2 ms ?                              (assignment 3.2, 3.3)
        locked   -> encode each channel with libx264 -> segment file per channel + index file
        rejected -> not encoded. counted in the status, the change of state is logged
```

Command path:

```text
 POST /control (status_server) -> check -> MQTT video/control (QoS 1)
   -> MqttClient of the collector -> check -> command queue -> main thread
   -> ControlDispatcher: action -> reduceControl -> effects
   -> CollectorController (IControlTarget): stop / start / set_channel_count
```

Status path:

```text
 every 20 s: StatusReporter -> CollectorController::makeStatusInput() -> StatusBuilder -> status JSON
   -> HTTP POST /status (status_server stores it, GET /status hands it out)
   -> MQTT video/status
```

### 3.6 State Management

Shared state is guarded with a mutex by the side that owns it, and the reading side receives a copy. `CapturePipeline::get_status()`, `SensorCollector::get_latest()` and `StatusStore::get_latest()` work this way. No blocking call and no other component is called while a lock is held.
The values used for the status report are gathered once per period, only on the status sending thread (section 4.9).

### 3.7 Time Contract

The observed worst values were measured with the `Release` build. From the top, the rows follow the order in which the structure changed.

| Component | Period | Deadline | Handler budget | Observed worst | Conditions |
| --- | --- | --- | --- | --- | --- |
| Capture tick | 1 / fps (33.3 ms at 30 fps) | Offset within a set 2 ms (assignment 3.2) | Not applicable | 0.235 ms | 3 channels, 320x240, 30 fps, 5 runs of 2.5 seconds each, all 375 sets passed. Windows 11, Ryzen 7 7800X3D, `Release`, 2026-11-29 |
| Capture tick | Same as above | Same as above | Not applicable | 1.620 ms | The assignment's condition: 4 channels, 1920x1080, 30 fps, preset `veryfast`, 2 runs of 60 seconds each, all 3,591 sets passed. The same machine, 2026-11-29. Before the priority of the capture threads was raised, one set in 30 seconds was rejected at 4.116 ms |
| Capture tick | Same as above | Same as above | Not applicable | 5.198 ms. 4 rejected | The same assignment's condition with the status server, the broker, Docker and the sensor running together. 215 seconds, 4 of 6,444 sets rejected. This value was measured with the structure in which each channel woke up separately (section 4.11). 2026-11-29 |
| Capture tick | Same as above | Same as above | Not applicable | 0.872 ms | After the change to the common trigger. The same assignment's condition, 120 seconds with Docker, the server and the broker running, all 3,597 sets passed. 120 seconds with Docker turned off, all 3,596 sets passed, worst 0.475 ms. 2026-11-29 |
| Capture tick | Same as above | Same as above | Not applicable | 0.627 ms | After the wait for the trigger was changed not to yield. The same assignment's condition, wait limit 8 ms, 300 seconds, all 8,993 sets passed. Average 2.44 cores, maximum memory 1,873 MB. 2026-11-29 |
| Status report | 20 seconds (the range 20 ~ 30 seconds of assignment 3.4, 3.6) | Connect 3 seconds, response 3 seconds | Only on the status sending thread | 2.0 seconds until the connection failure when there is no server | The collector was run without a server. Failure at 20 seconds, the retry succeeded 10 seconds later, the normal period after that. 2026-11-29 |

### 3.8 Class Diagram

These are the main classes and interfaces of the collector. The places where an implementation is swapped are five interfaces.

```mermaid
classDiagram
    class IVideoSource {
        <<interface>>
        +open() bool
        +get_info() video_source_info
        +read() video_read_result
        +close()
    }
    class ISensorSource {
        <<interface>>
        +open() bool
        +read() sensor_sample
        +close()
    }
    class IEncoder {
        <<interface>>
        +open(encoder_config) bool
        +encode(picture, tick, forceKeyframe, output) bool
        +flush(output) bool
        +close()
    }
    class IStatusSender {
        <<interface>>
        +send(body) send_result
    }
    class ICameraDevice {
        <<interface>>
        +open(camera_request) bool
        +read(picture) bool
        +close()
    }
    IVideoSource <|.. FileVideoSource
    IVideoSource <|.. WebcamVideoSource
    IVideoSource <|.. NetworkStreamVideoSource
    IVideoSource <|.. ReadAheadVideoSource
    ReadAheadVideoSource o-- IVideoSource
    IVideoSource <|.. JitterBufferVideoSource
    JitterBufferVideoSource o-- IVideoSource
    FileVideoSource *-- FfmpegReader
    NetworkStreamVideoSource *-- FfmpegReader
    FfmpegReader *-- BufferPool
    WebcamVideoSource o-- ICameraDevice
    ICameraDevice <|.. OpenCvCameraDevice
    ICameraDevice <|.. CcapCameraDevice
    ISensorSource <|.. CsvSensorSource
    ISensorSource <|.. SimulatedSensorSource
    IEncoder <|.. X264Encoder
    IEncoder <|.. FfmpegEncoder
    IStatusSender <|.. HttpStatusSender
    IStatusSender <|.. CurlStatusSender
    IStatusSender <|.. MqttStatusSender
    MqttStatusSender o-- MqttClient

    class CollectorController {
        +start() bool
        +stop() pipeline_result
        +set_channel_count(count) bool
        +makeStatusInput() status_input
    }
    class CapturePipeline {
        +start() bool
        +requestStop()
        +wait() pipeline_result
        +get_status() pipeline_status
        +takePeriodWorstOffset() nanoseconds
    }
    class SensorCollector {
        +start() bool
        +stop()
        +get_latest() sensor_sample
    }
    class StatusReporter {
        +start() bool
        +stop()
    }
    class StatusBuilder {
        +build(status_input) collector_status
    }
    class IControlTarget {
        <<interface>>
        +start() bool
        +stop() pipeline_result
        +set_channel_count(count) bool
    }
    class ControlDispatcher {
        +dispatch(action)
        +get_state() control_state
        +get_last_result() pipeline_result
    }
    ControlDispatcher o-- IControlTarget
    ControlDispatcher ..> ControlFlow : reduceControl
    IControlTarget <|.. CollectorController
    CollectorController *-- CapturePipeline
    CollectorController *-- SensorCollector
    CapturePipeline *-- StageContext
    CapturePipeline *-- CaptureStage
    CapturePipeline *-- EncodeStage
    CapturePipeline *-- StoreStage
    CaptureStage o-- IVideoSource
    CaptureStage o-- StageContext
    EncodeStage o-- StageContext
    StoreStage o-- StageContext
    EncodeStage *-- EncoderGroup
    EncoderGroup *-- IEncoder
    StageContext *-- TickTrigger
    StageContext *-- ChannelPlan
    TickTrigger o-- ChannelPlan
    EncodeStage *-- FrameSetAssembler
    EncodeStage *-- SyncVerifier
    StoreStage *-- SegmentWriter
    SegmentWriter *-- ISegmentFile
    ISegmentFile <|.. NativeSegmentFile
    StoreStage *-- IndexFile
    StoreStage *-- UnlockedFile
    StageContext *-- IStageQueue
    IStageQueue <|.. StageQueue
    IStageQueue <|.. LockFreeStageQueue
    SensorCollector o-- ISensorSource
    SensorCollector *-- SensorFileWriter
    StatusReporter o-- IStatusSender
    StatusReporter ..> StatusBuilder : builds one status per period
    StatusBuilder ..> CollectorController : reads
```

These are the classes of the status server.

```mermaid
classDiagram
    class IControlPublisher {
        <<interface>>
        +publish(payload) bool
    }
    class StatusServer {
        +start() bool
        +stop()
        +get_port() int
    }
    class StatusStore {
        +put(status, receivedAt)
        +get_latest() stored_status
    }
    class IStatusHistory {
        <<interface>>
        +add(record) bool
        +get_latest(limit) records
    }
    StatusServer *-- StatusStore
    StatusServer o-- IStatusHistory
    IStatusHistory <|.. SqliteStatusHistory
    StatusServer o-- IControlPublisher
    IControlPublisher <|.. MqttControlPublisher
    MqttControlPublisher o-- MqttClient
    StatusServer ..> StatusJson : parseStatusJson, toStatusJson
    StatusServer ..> ControlCommand : parseControlCommand, toControlJson
```

### 3.9 Sequence Diagrams

This is how the frames of one tick become files.

```mermaid
sequenceDiagram
    participant T as TickTrigger
    participant C as capture threads (one per channel)
    participant Q1 as frame queue
    participant E as encode thread
    participant Q2 as packet queue
    participant S as store thread
    Note over C: each has read its next picture already
    T->>C: arm, 2 ms before tick n
    T->>C: release at tick n (waits up to 8 ms for a channel that is not ready)
    C->>C: stamp with steady_clock
    C->>Q1: push frame (tick n, channel, timestamp)
    C->>C: read the picture for tick n+1
    Q1->>E: pop
    E->>E: FrameSetAssembler groups by tick
    E->>E: SyncVerifier, latest - earliest <= 2 ms
    alt locked
        E->>E: X264Encoder per channel, keyframe at a segment boundary
        E->>Q2: push packets
        Q2->>S: pop
        S->>S: SegmentWriter, new file per interval, IndexFile row per closed file
    else rejected
        E->>E: count it, log the change of state, encode nothing
    end
```

This is the status report and the retry after a failure.

```mermaid
sequenceDiagram
    participant R as StatusReporter thread
    participant K as CollectorController
    participant B as StatusBuilder
    participant H as status_server
    participant M as MQTT broker
    loop every 20 s
        R->>K: makeStatusInput()
        K-->>R: pipeline totals, period worst offset, latest sensor reading
        R->>B: build()
        B-->>R: status of this period
        R->>H: POST /status (3 s connect, 3 s response)
        alt 200
            H-->>R: ok
        else no answer or error
            R->>R: log and count the failure, wait 10 s
            R->>H: POST /status with the then latest status, once
        end
        R->>M: publish video/status (QoS 1)
    end
```

This is how a command reaches the collector.

```mermaid
sequenceDiagram
    participant U as operator
    participant H as status_server
    participant M as MQTT broker
    participant L as MQTT thread of the collector
    participant X as main thread of the collector
    participant K as CollectorController
    U->>H: POST /control {"command":"stop"}
    H->>H: parseControlCommand
    alt not a valid command
        H-->>U: 400 with the reason
    else valid
        H->>M: publish video/control (QoS 1)
        alt acknowledged within 3 s
            M-->>H: ack
            H-->>U: 200 published
        else broker away
            H-->>U: 503 broker unavailable
        end
        M->>L: deliver
        L->>L: parseControlCommand, refuse and log what is not valid
        L->>X: command queue (10, oldest dropped)
        X->>K: stop()
        K->>K: stop capture, save what is queued, keep the process
        Note over K: the next status reports state "stopped"
    end
```


## 4. Key Design Decisions

### 4.1 Timestamps are taken with the one clock of this program

Assignment 3.2 requires "a high-resolution timestamp (for example `std::chrono::steady_clock`) assigned to each frame".
The time on the input side cannot be the reference. The time of an MP4 starts at 0 in every file, and the times of a webcam and of RTSP run separately for each device and stream.

The timestamp of a frame is the time at which the capture thread woke up at the tick and picked up the picture. It is not the time at which the picture was made. The picture had come in from the input before that and was waiting. The time at which a value arose (event time) and the time at which the value was read (sampling time) are different, and what the synchronization verdict compares is the time of reading. Even if the timestamps of four channels lie within 1 ms, if the time the picture waited differs per channel, the contents of the pictures are off by that much.

To make that difference visible, the input stamps the time at which it received the picture with the same clock and passes it along with the picture, and the time the picture waited until it was picked up at the tick (the age of the picture) is written to the statistics log per channel (user decision 2026-12-27: in the log only, the verdict stays as it is).

| Item | Content |
| --- | --- |
| Where the arrival time is stamped | Webcam: right after the device hands out the picture (`WebcamVideoSource`). File and stream: right after the decoder hands out the picture (`FfmpegReader`). The clock is the same `std::chrono::steady_clock` as the timestamp |
| How it is passed | `video_read_result.arrival`. The read-ahead buffer (`ReadAheadVideoSource`) and the jitter buffer (`JitterBufferVideoSource`) pass the value on without changing it |
| Age of the picture | The timestamp of the frame - the arrival time. A negative value is treated as 0. A picture without an arrival time (0) is not counted |
| Where it is reported | In the channel line of the statistics log, `picture_age_us` (the last picture) and `worst_picture_age_us` (the largest value since the start). It is not put in the status JSON |
| Verdict | It does not change. The verdict on a set looks only at the timestamps |
| How to read it | For a webcam, the depth of the jitter buffer is added to about one period (33 ms). For a file, it is the time read ahead and is unrelated to how far the contents are off. The difference in age between channels is the upper limit of how far the contents are off |
| What cannot be known | The time at which the sensor received the light. The time spent on exposure inside the device, transfer, driver buffers and decoding comes before the arrival time, so it is not included in this value. Knowing it requires a time stamped by the device or a hardware trigger |

### 4.2 All channels make frames at a common tick

If each channel runs at 30 fps on its own, the difference between the nearest frames settles at one value between 0 and 16.7 ms. If that value exceeds 2 ms, every frame is out of the criterion.
So one tick is shared. The tick time is computed every time as `base time + n / fps` and is not accumulated, so the error does not build up even over a long run (`FrameClock`, test: the tick after one hour is exactly one hour).
The capture itself is done by each channel on its own thread, so one slow channel does not block the other channels.

For the same reason, all channels use the same value of fps. It is configured within the assignment's range of 20~30.

### 4.3 Only sets that passed verification are encoded

Assignment 3.3 requires "synchronization guarantee: encode after verifying the frame timestamps". A set over 2 ms and a set with a missing channel are not encoded and are recorded. The configuration can change this so that they are stored, and then the rejected ticks are written separately (section 4.21).
There is one verdict. Is the value of the latest timestamp of the set minus the earliest timestamp 2 ms or less. This value is `max_offset_ms` in the status JSON, and whether it passed is `locked`.

### 4.4 Queues have a ceiling, and when they overflow the oldest item is dropped

If the encoder cannot keep up with the capture, uncompressed 1080p frames pile up. One frame is about 3.1 MB, and 4 channels at 30 fps is about 373 MB per second. Without a ceiling, memory runs out first.
`StageQueue` returns the item pushed out on overflow to the caller. The caller records it, so no item disappears silently.
On stop, the queue is closed, and the thread ends after all remaining items are processed.

### 4.5 The server and the broker are assumed to be the first to disconnect

HTTP and MQTT calls are made on dedicated threads. Even if the other side does not respond, capture, encode and store must not be affected.
HTTP is implemented. `StatusReporter` does not pile up what it has to send. There is at most one status being sent, and a status that could not be delivered is replaced by the new status made next. If a send fails, it sends once more 10 seconds later with the latest status at that point, and returns to the normal period regardless of the result (user decision 2026-11-28). Every failure is left in the log and in a cumulative count (`failedTotal`).
This was verified by running the collector without a server (2026-11-29). The send at 20 seconds failed, the retry 10 seconds after the server was started succeeded, and the normal-period sends at 40 seconds and 60 seconds followed. Storing continued during that time.

### 4.6 Each channel wakes up at the fixed tick and takes the timestamp

The capture thread decodes the next picture in advance before the tick, waits until the tick time, and then only takes the timestamp. The time decoding takes does not get mixed into the timestamp.
Windows wakes a sleeping thread in units of 15.6 ms by default, so 2 ms cannot be kept as it is. While the capture threads run, the timer is raised to 1 ms (`TimerResolutionGuard`), and for the 2 ms right before the tick the thread does not sleep and waits while yielding (`waitUntilTick`). This 2 ms is a value chosen by the implementation. The thread raises its priority (`raiseCurrentThreadPriority`). This was added after a measurement confirmed that, while the encoder threads used all cores, a capture thread failed to wake up at the tick and one set was rejected at 4.116 ms. On Windows it is `THREAD_PRIORITY_TIME_CRITICAL`. At first it was `THREAD_PRIORITY_HIGHEST`, but when two collectors differing only in priority were run together for 30 minutes, the late wake-ups split into 12 cases and a single incident, so it was raised (`docs/experiments` section 11). On Linux the lowest priority of `SCHED_FIFO` is requested, and without the permission a warning is left and it runs as it is. The color conversion of the webcam and the decoding of the stream run on the capture thread, so they run at the same priority.
The common clock is made after all inputs are open. Tick 0 is 200 ms after that. This 200 ms is also a value chosen by the implementation.
If one input ends or fails to read, every set becomes incomplete, so the whole run is stopped.

### 4.7 Segmentation boundaries are counted by tick number

The point at which a file is split is decided by `tick number / (segmentation interval * fps)`. Regardless of when the store thread runs, all channels are split at the same tick.
There are two segmentation modes. `force_keyframe` has the first set of the boundary encoded as a keyframe and switches the file at that keyframe. Each file is decoded on its own. `plain_cut` cuts at the boundary as it is. The mode is recorded in every row of the index file.
If the set at the boundary is rejected in verification, the next set that passed becomes the keyframe.

### 4.8 On stop, what remains in the queues is stored

When the capture threads end after a stop request, the frame queue is closed. The encode thread processes the remaining frames, flushes what the encoder was holding, and then closes the packet queue. The store thread writes the remaining packets and closes the files and the index.
Progress is written to the log every 1 second. When the allowed time (default 30 seconds) passes, the remaining items are dropped and their count is left in the status and the log.

| Queue | Ceiling | On overflow | Record |
| --- | --- | --- | --- |
| Frame queue (capture to encode) | `queue.frame_sets` * number of channels. Default 8 sets | The oldest frame is dropped. The set of that tick is rejected as incomplete | `droppedTotal` of the queue, `rejectedTotal` of the verification |
| Packet queue (encode to store) | `queue.packets`. Default 64 | The oldest packet is dropped. On shutdown, while the packets the encoder was holding are flushed, it waits until there is room (up to the shutdown limit). This is because that amount can be larger than the ceiling (`docs/experiments` section 20) | `droppedTotal` of the queue |
| Frames read ahead (per file channel, `ReadAheadVideoSource`) | `capture.read_ahead_frames`. Default 4 frames | The reading thread waits until there is room. Nothing is dropped | `get_high_water` |
| Frames held (per webcam and stream channel, `JitterBufferVideoSource`) | `capture.jitter_buffer_frames` + 1. Default 4 frames | The reading thread waits until there is room. Nothing is dropped. When it is empty, the ticks of that channel have no frame until it fills again | `get_refill_total`, log `jitter buffer empty` |
| Rows of the status history (status server, `--db`) | 100,000. A value chosen by the implementation. The file is 59 MB (`docs/experiments` section 14) | The oldest rows are deleted on every save | `get_trimmed_total` |
| Waiting sets (inside the encode thread) | 4 | The oldest set is passed on as incomplete | `incompleteTotal` of the assembler |
| Status send | No queue. There is at most one status being sent | A status that could not be delivered is replaced by the new status | `failedTotal` of `StatusReporter` and the log |
| Pending connections of the status server | 10. 4 worker threads, keep-alive 2 seconds. Values chosen by experiment (`docs/experiments`) | Connections over the limit are closed immediately | Recorded on the collector side as a send failure and retried 10 seconds later |
| File list carried in the status | 16 entries (user decision 2026-11-29) | The oldest name is removed | The full list remains in `index.csv` |
| Request body of the status server | 64 KiB. A value chosen by the implementation | Refused with 413 | Response code |
| Control command queue (MQTT thread to main thread) | 10 (user decision 2026-11-29) | The oldest command is dropped | Warning log |
| Messages received over MQTT | 1024 bytes. A value chosen by the implementation | Not processed and dropped | `refusedTotal` of `MqttClient` and a warning log |
| Messages sent over MQTT | Not piled up. Without a connection, the publish fails right away | The caller receives the failure | `publishFailureTotal` |
| Sensor file list carried in the status | 16 entries. Combined with the video file list, only the latest 16 are sent | The oldest name is removed | The files remain in the session folder |
| Sensor samples | No queue. A sample read is written to the file right away and only the latest one is kept | Samples from before the session folder exists are not written | `unsavedTotal` of `SensorCollector` |

### 4.9 The status is made once per period and sent to all destinations

The values of the status have three bases (user decision 2026-11-29).

| Basis | Values |
| --- | --- |
| Instant | `timestamp`, `state`, `queue_length`, `storing`, `sensor_status`, `stored_files` |
| Since the previous status was made | `fps`, `max_offset_ms`, `locked` |
| Cumulative since the start | `rejected_sets`, `dropped_frames`, `dropped_packets`, `write_failures` |

`fps` and `locked` are obtained from the difference of two cumulative values. `StatusBuilder` remembers the previous cumulative values. The worst value cannot be obtained from a difference of cumulative values, so the pipeline separately holds "the worst value since the last read", hands it out in `takePeriodWorstOffset()` and resets it to 0.
There must be only one reader of this value. If two read it, the one that reads later receives an empty value. So the status is made only once per period and the same content is sent over HTTP and MQTT. If only one side fails, the retry goes only to the side that failed.
If no set was verified since the previous status, `max_offset_ms` is 0.00 and `locked` is false (user decision 2026-11-29). If nothing was verified, it does not say that it matched.

A connection is opened and closed anew every time the status is sent. The reasons for not keeping the connection open and reusing it are as follows (user decision 2026-12-27).

| Fact | Basis |
| --- | --- |
| A send happens once every 20 seconds | The default of `status.period_s` |
| The server closes a connection with no request after 2 seconds | The value set in `docs/experiments` section 1 |
| The server uses one worker thread per connection, and there are 4 threads | The same section |
| One send over a new connection takes 0.35 ms on average with `curl` (Windows, a server on the same PC) | `docs/experiments` section 21.3 |

Reusing a connection (connection pool, keep-alive) pays off when the cost of establishing a connection is large compared with the interval between requests. Here the interval is 20 seconds and the cost is under 1 ms. Conversely, to keep a connection open for more than 20 seconds, the keep-alive time of the server has to be set longer than that, and then one collector keeps holding one worker thread of the server. With four collectors, all four threads are tied up and queries and commands wait. The experiment of section 1 measured this situation (an idle connection holding a thread) and set the keep-alive time to 2 seconds. For short requests that come rarely, a connection per request holds the fewest resources. The send is done on a dedicated thread, so the time to establish the connection does not delay the collection either (P2). With HTTPS, a TLS negotiation is added per connection. That time was not measured.
A status sent as a retry covers only the 10 seconds after the failed send. The `max_offset_ms` of the interval that the failed status covered is not delivered. It remains in `rejected_sets`, which is a cumulative value.

### 4.10 Control commands stop and start only the pipeline and keep the process

The collector starts collecting as soon as it is run. The commands after that behave as follows (user decision 2026-11-29).

| Command | Behavior |
| --- | --- |
| `stop` | Stops the capture, stores what remains in the queues, then reports `state` as `stopped` and waits. The process does not end |
| `start` | Makes a new pipeline and stores into a new session folder. If it is already collecting, the command is ignored and recorded |
| `set_channels` | Uses the first N channels of the configuration file. If it is collecting, it does not stop and only adds or removes the fourth channel (section 4.22). If the value is outside 3~4 or larger than the number of configured channels, it is refused |

A command is only checked for format on the thread of the MQTT library and is passed to the main thread through a queue with a ceiling. Only the one main thread stops and starts the pipeline (`CollectorController`). `stop` holds the main thread while what remains is stored. That time does not exceed the allowed stop time (default 30 seconds).
When the pipeline starts again, the cumulative values (`rejected_sets`, `dropped_frames`, `dropped_packets`) and `stored_files` become those of the new run. A change of the channel count does not restart the pipeline, so the cumulative values continue (section 4.22).
If the pipeline ends by itself because a source ends or a stage fails, the program also ends with that result. `--duration` and Ctrl+C also end the program.

Every change on the control path comes in by one road (user decision 2026-12-06). The start of the program, the three commands of the broker, the pipeline ending by itself and the end of the program are all actions and come in only through `ControlDispatcher::dispatch`.

| Step | What it does |
| --- | --- |
| Action | `start`, `stop`, `set_channels`, `pipeline_ended`, `shutdown`, `start_failed`, `channel_change_failed` |
| `reduceControl(state, action)` | Answers the next state (`running`, `finished`, `channelCount`) and the list of things to do, or the reason for refusal. It is a pure function with no input or output and no clock |
| Thing to do (effect) | `start_pipeline`, `stop_pipeline`, `set_channel_count`. The dispatcher has `IControlTarget` (`CollectorController`) do them in order |

- A change of the channel count is one thing to do (the channel count) whether it is running or not. If it is running, `CollectorController` applies it to the running pipeline (section 4.22). The same channel count has nothing to do. If it is out of range or more than the configured channels, it is refused.
- If the start fails, the dispatcher feeds the `start_failed` action back in and returns the state to stopped.
- The rules are gathered in a pure function, so they are tested without a pipeline. The behavior seen from outside was not changed. Only the log line changed from `command ...` to `action action=...`.

### 4.11 All channels wake up together on one trigger

At first each capture thread waited for the tick with its own timer per channel (section 4.6). Under the condition where the server, the broker and the sensor run together, 4 sets were rejected in 215 seconds. To isolate the cause, three values were measured per channel. They are the time by which the timestamp was taken later than the tick, the time taken to read one picture, and the number of ticks skipped.

| Measurement (the assignment's condition, 120 seconds) | Worst delay per channel | Worst read | Result |
| --- | --- | --- | --- |
| A timer per channel | 2.1 ~ 2.6 ms. Different per channel | 31 ms | 1 rejection over 2 ms |
| Same structure, another run | 7.62 ms on all four channels | 29 ms | No rejection. Offset between channels 1.7 ms |

The second run shows the cause. The four channels were late by the same 7.6 ms and yet the set passed. Being late together is not the problem, and being late separately is the problem. Four timers are late by amounts that differ from each other.

So the threads that time the tick were reduced to one (`TickTrigger`). It is the same structure as one frame sync signal making all cameras shoot together on a real machine.

1. The trigger thread wakes the capture threads 2 ms before the tick. From then on the capture threads wait without sleeping.
2. At the tick time the trigger thread writes one value and releases them all. A capture thread takes the timestamp as soon as it reads that value.
3. If a channel is not yet ready at the tick time, the trigger thread waits. The limit is `capture.release_wait_ms` and the default is 8 ms. During that time all channels are late together.
4. A channel that has not come even after the limit is left out and the rest are released. That set is rejected as incomplete and the count is recorded (`unwaitedTickTotal`).

In the intermediate stage without item 3, the offset between channels fell to 0.45 ms, but 3 ~ 5 incomplete sets appeared in 120 seconds. This is because a thread that woke late missed the trigger that had already passed. After item 3 was added, there was no rejection in two runs of 120 seconds each, the delayed ticks were 10 ~ 14 out of 3,600, and the delay was under 1 ms.

The time taken to read a picture is 28 ms at worst, close to the period of 33.3 ms. If a read exceeds the period, all are late together within the limit of item 3, and beyond the limit that channel skips the tick. A buffer that reads in advance was not added.
While waiting for the trigger, a thread does not yield and waits holding its core (`relaxProcessor`). If it yields, another thread can use that core for a few ms, and the timestamp is late by that much. When it yielded, an offset over 2 ms occurred about once in 120 seconds, and after it was made to wait holding the core there was none in 600 seconds. This stretch is 2 ms or less per tick.
This approach has a limitation. If all channels come on time, the time a core is held is 2 ms or less per tick, but if one channel is late, the capture threads that came first and the trigger thread wait holding their cores up to the limit (the 8 ms of item 3). With four channels, four cores are tied up during that time. If the remaining cores are busy with other work, it becomes harder for the late thread to get a core to run on. On a machine with fewer cores than the number of channels + 1, the waiting threads compete with each other for cores. An approach that yields once in a while during the wait was not measured (user decision 2026-12-07: no experiment).
The limit of 8 ms was set by measurement (user decision 2026-11-29: set it by experiment). In a 300 second run, 8 ms had no rejection and 2 ms had 3. The measurement table and the run logs are in `docs/experiments`. The wake-up time of 2 ms is a value chosen by the implementation.
If the whole system stalls for longer than the limit, no frames are made at the ticks during that time. Once in 300 seconds, 3 ticks were empty in that way. It is not a rejection but a gap, and it is recorded as `unwaitedTickTotal`.
If only one channel is later than the limit, the trigger leaves that channel out and releases the rest, and the set of that tick is rejected as incomplete. In a 3,600 second run, 2 out of 107,995 sets were like that. The worst offset of the complete sets was 0.434 ms (`docs/experiments` section 2.4).

### 4.12 The ticks start after every channel holds its first frame

The tick clock places tick 0 at 200 ms after the point at which the last channel became ready. At first, a channel was considered ready just by having opened its input. A real camera takes about 600 ms to read the first frame, so the 13 ticks right after the start had no frame from that channel.

Now a capture thread reports that it is ready only after it has opened the input and read the first frame. An input that cannot give a first frame (failure, end of stream) fails the run and releases the other channels that were waiting. `retry` reads again until the first frame comes. A stop request ends this wait.

While waiting for the last channel, a live input (`IVideoSource::isLive` is true: webcam, network stream) keeps being read and the earlier frames are dropped. If it is left unread, the stream falls behind the present and stalls later. In a run where the camera took 35 seconds to open, the three streams that were not read during that time stalled for up to 870 ms at the 6 second point of the run. A file is not a live input, so it is not kept being read. This is because skipping would leave that much content unstored.

With the same inputs (one webcam and three RTSP streams), rejections fell from 58 out of 2,478 sets to 6 out of 4,209 sets, and the rejections in the start-up stretch disappeared. The remaining 6 cases are those where one frame of a device or a stream came 44~74 ms after the frame before it (`docs/experiments` section 9). This case is handled by the buffer of section 4.13.

### 4.13 A live input holds a few frames and then hands them out

Cameras and streams give frames at their own pace. If one frame comes later than the tick interval (33 ms) plus the wait limit (8 ms), that tick has no frame from that channel and the set is rejected. This happened 39 times in a 1 hour run, and 31 of them were the webcam.

`JitterBufferVideoSource` wraps another `IVideoSource`. A dedicated thread reads the inner input and puts it into a queue with a ceiling, and the capture thread takes the oldest frame out of the queue.

- Until `capture.jitter_buffer_frames` frames (default 3) have gathered, it hands out nothing and answers `retry`. After that, even if a frame comes late, the tick is filled with what was being held.
- The queue holds one frame more than that. When it is full, the inner input is not read. Nothing is dropped. At first the oldest one was dropped, but with a stream that sends frames in bursts the buffer emptied between every burst, and 248 out of 3,520 sets were rejected in 120 seconds.
- When the queue becomes empty, it hands out nothing until that number of frames has gathered again. This is because, if it handed them out one at a time right away, the next late frame would miss the tick again. The ticks during that time have no frame. The occurrences are counted and logged (up to one line per 1 second).
- The end and the failure of the inner input are passed on after all the frames before them have been handed out.
- `isLive` answers what the inner input answers. Being kept read while waiting for the start of the run is the same as before wrapping (section 4.12).

The price is delay. The video of that channel is stored late by the number of frames held. The timestamps are those of the tick, so the verification of the offset between channels does not change. It is not used for file channels. For a file, read-ahead does the same job without delay.

The decoding of the stream also moves to the thread of the buffer. Because the capture thread runs at the highest priority, decoding on the capture thread makes the capture threads of other channels wait at a moment when there is no idle core (`docs/experiments` section 15).

In a 1 hour run, the late frames of the webcam fell from 31 to 2. It cannot cover stalls over 0.3 seconds and stream disconnections (`docs/experiments` section 13).

### 4.14 Repeated pictures of the webcam are counted and handed out as they are

While the camera cannot produce a new picture, the camera library sometimes gives the previous picture again (`docs/experiments` sections 18.4, 21.1). The collector does not block this and counts it (user decision 2026-12-12: count it and leave it in the log only. Do not reject the set and do not put it in the status JSON).

| Item | Content |
| --- | --- |
| Responsibility | Counts, among the pictures `WebcamVideoSource` handed out, those whose bytes are all equal to the picture right before |
| Replaces | New |
| Period | Every time a picture is read |
| External integration | None. It looks only at the picture given by the existing `ICameraDevice` |

| Kind | Name | Description |
| --- | --- | --- |
| Provided | `WebcamVideoSource::get_repeated_total` | The number of repeated pictures since the last `open()`. Called from the reading thread |
| Provided | Log | If there is a repeated picture, the warning `repeated picture source={} device={} repeated_total={}` up to once per 1 second. On close, one info line `closed source={} device={} repeated_total={}`. It is the same approach as `jitter buffer empty` of the jitter buffer (user decision 2026-12-13) |
| Required | `ICameraDevice::read` | One picture. Only pictures that passed the size check are compared |
| Required | Configuration | None. There is no key to turn it on and off |

| Behavior | Contract |
| --- | --- |
| Definition of a repeat | The bytes of a picture that passed the size check are all equal to the picture handed out right before |
| Repeated picture | Handed out exactly like any other picture. Only the count increases by 1 |
| First picture | The first picture after `open()` has nothing to compare with, so it is not counted. It is not compared with a picture of an earlier `open()` |
| `open()` | Resets the count to 0 |
| Failed read | A read where the device gave no picture or the size changed is not counted |
| Thread | The one thread that reads that channel. If the jitter buffer is on, it is the thread of the buffer. There is no lock |
| Queue | None. It holds the one previous picture (it shares memory with the picture, so it is not copied) |

| Time | Contract value | Source | Measurement |
| --- | --- | --- | --- |
| Average time added to one read | Below 1 % of the tick interval (33.3 ms) | A value chosen by the implementation. Judged by the average (user decision 2026-12-13) | Average 0.087 ms (0.3 %). The longest single one was 0.51 ms and is not the subject of this value (`docs/experiments` section 23) |

| Test | Item |
| --- | --- |
| Unit (fake device) | If the same picture comes two more times, both are handed out and 2 is counted. If a different picture comes, the count does not increase. On reopening, it starts from 0 and the first picture is not counted. A picture caught by the size check is not counted. Even if repeats come in succession, the warning is one line, and the line on close has the total. Without a repeat there is no warning |
| Field verification | The conditions under which repeats occur on a real camera. It was verified as far as their occurring when the exposure is long (`docs/experiments` section 18.4) |

### 4.15 The queue between stages is chosen by configuration

The queue between stages has two implementations and is chosen with `queue.backend` (user decision 2026-12-27). The default is `mutex`. Assignment 3.2 requires a queue made with `std::mutex` and `std::condition_variable`, so that implementation is the default, and `lock_free` was added to compare under the same conditions.

The two implementations follow the one `IStageQueue<T>`. `CapturePipeline` knows only this interface, and `makeStageQueue` decides which implementation to make by looking at the configuration. The frame queue and the packet queue use the same implementation. The control command queue stays the `mutex` implementation.

Specification of `LockFreeStageQueue<T>`:

| Item | Content |
| --- | --- |
| Responsibility | Passes items between several producers and several consumers in the order they came in. It has a ceiling |
| Data structure | The linked list queue of Michael and Scott. Nodes are taken from and returned to an array allocated once at creation. The head, the tail, the next node and the free node list hold an index and a generation count in one 64 bit value and change it with `compare_exchange`. The generation count prevents a reused node from being mistaken for the same node (ABA) |
| Progress guarantee | lock-free. Even if any thread is stalled, one of the other threads finishes a push or a pop within a finite number of steps. There is no guarantee that every single thread finishes within a finite number of steps (wait-free) |
| Lock | None. It does not use `std::mutex` and `std::condition_variable`. The allocation and release of the memory holding an item go through the standard allocator |
| Ceiling and overflow | The same as the `mutex` implementation. `drop_oldest` takes out the oldest item, returns it to the caller and puts in the new item. `reject` does not accept the new item. At a moment when producers push at the same time, the number of items can exceed the ceiling by up to the number of producers. 16 more nodes than the ceiling are allocated (a value chosen by the implementation). If even that is not enough, the new item is not accepted and is counted as a rejection |
| Waiting on an empty queue | Sleeps 1 ms at a time and looks again (user decision 2026-12-27). One item is taken out late by at most that much. `waitForRoom` also looks at the same interval |
| Close | A push after closing is rejected. All remaining items can be taken out, and after that `popWait` returns an empty value. An item that was being pushed at the moment of closing is not lost: the number of producers in the middle of a push is counted, and the end is announced only after that number is 0 and the queue is seen to be empty |
| Statistics | Number pushed, number popped, number dropped, number rejected, current size, largest size. All are atomic variables |
| Thread | Can be called from any thread. It has no thread of its own |
| Failure | A ceiling of 0 is corrected to 1. If nodes run short, it rejects. It does not throw exceptions (on the premise that moving an item does not throw) |
| Configuration key | `queue.backend`: `mutex` (default), `lock_free` |

The result of comparing the two implementations with 4K input was the same. Across 32 conditions on the Linux PC, the conditions that passed and the conditions that did not pass are the same, and the CPU usage is also the same (`docs/experiments` section 27). So the default was not changed. A wait-free implementation is not made (user decision 2026-12-27).

### 4.16 A channel whose write failed is stored again from the next keyframe

Even if a write fails, that channel is not removed and the collection does not stop either (user decision 2026-12-27). The packets during the failure are dropped and counted, and once writing is possible again, that channel comes back by itself. There are three grounds.

- Isolation of failure. Each channel has its own file, so there is no reason for a write failure of one channel to block the storing of other channels.
- The distinction between a transient failure and a permanent failure. A full disk (`ENOSPC`) or a brief input/output error goes away when room appears or the device comes back. If the process is stopped on such a failure, it does not recover until a person turns it on again. Retrying gives higher availability.
- Decodability of the stream. A picture of H.264 references earlier pictures, so a file written from the middle cannot be decoded until the next keyframe (IDR). So a new file starts only at a keyframe.

Before the fix, once a write failed, every write of that channel failed until that interval ended (default 180 seconds). This is because `std::ofstream` stays in the error state after a failure, and there was no code to clear that state.

Failure handling specification of `SegmentWriter`:

| Item | Content |
| --- | --- |
| Detection of failure | The file could not be opened, a write did not write all the requested bytes |
| The failed file | Truncated to the end of the last completely written packet and closed. If at least one packet was written, it is left in the index, and if none was, the file is deleted |
| After a failure | A packet that is not a keyframe is dropped without opening a file. When a keyframe comes, a new file is opened and writing resumes. Regardless of the segmentation mode (`cut_mode`), it restarts only at a keyframe |
| If it cannot be reopened | That keyframe is dropped too and the next keyframe is awaited. There is no limit on the number of attempts |
| Keyframe request | The store stage requests a keyframe from the encoder of that channel. The request is made once right after the failure, and after that once every `fps` ticks (1 second). Without a request, the next keyframe comes only after the default interval of x264 (at most 250 frames, 8.3 seconds at 30 fps) |
| File name | A reopened file is also named by the time of its starting tick. Two or more lines with the same interval number can appear in the index |
| What is counted | Per channel, the number of packets that could not be stored (`write_failures`), and whether it is storing now (`storing`). They are carried in `channel_status[]` of the status JSON and in the `STAT` log |
| Log | One `ERROR` line when the failure starts, one `INFO` line with the number dropped in the meantime when it comes back. It is not logged for every dropped packet (that would be 30 lines per second) |
| File layer | `ISegmentFile` (open, write, truncate, close). The real implementation is `NativeSegmentFile`, which uses the file handle of the operating system directly. Tests put in a fake that imitates failure |
| Thread | The one store thread. There is no lock. The keyframe request is handed to the encode thread through one `std::atomic<bool>` per channel |
| Queue | None |

| Time | Contract value | Source |
| --- | --- | --- |
| From when writing is possible again until storing comes back | The keyframe request interval of 1 second plus the time spent in the queue | An assumption of the implementation. A value matched to the behavior explained to the user as "from the next keyframe, about 1 second at the longest" and approved (2026-12-27) |

Sensor files follow the same principle too (user decision 2026-12-28). `SensorFileWriter` before the fix put a row into `std::ofstream` and looked only at the state of the stream. The stream gathers the bytes it received in its own buffer and hands them to the operating system when the buffer fills or on close (buffered I/O), so the call that puts in a row succeeds even when the disk is full. The failure occurs when the buffer is handed over, and it was not checked then. In fact, on a full disk it reported that it read 753 rows and wrote 752 rows, but 639 rows remained in the file (`docs/experiments` section 32.4). A write that reported success had actually failed, so the result of a write must be knowable within that call. So there is no buffer and a write call of the operating system is made per row. At 10 rows per second the cost of the call is not a problem.

Failure handling specification of `SensorFileWriter`:

| Item | Content |
| --- | --- |
| File layer | The same `ISegmentFile` as video. The real implementation is `NativeSegmentFile` and it has no buffer. Tests put in a fake that imitates failure |
| Detection of failure | The file could not be opened, the header row or a row was not written completely |
| The failed row | The file is truncated to the end of the last completely written row. No cut-off row remains in the file. That row is dropped and counted as a write failure (`write_failures`) |
| A file whose header row could not be written | Closed and deleted. It is reopened at the next row |
| After a failure | Writing resumes at the next row. There is no limit on the number of attempts. Sensor rows do not depend on each other, so no resume point like a keyframe is needed |
| Row number | Only written rows are counted. The numbers of dropped rows are not skipped (the same as until now) |
| Log | One `ERROR` line when the failure starts, one `INFO` line with the number dropped in the meantime when it comes back. It is not logged for every dropped row (that would be 10 lines per second) |
| On close | There is no buffer, so no row is lost on close. Flushing to disk (`sync`) is not done. The guarantee of section 4.17 is that of the video intervals and the index |
| Thread | The one sensor thread. There is no lock |

All channels write to one disk, so when the disk is full the four channels fail together. Even then the collection keeps running (user decision 2026-12-27), and `storing` of the status becomes false for all. Encoding runs to no purpose during that time.

### 4.17 A closing interval file is flushed to disk before it is written to the index

When an interval file is closed, the content held by the operating system is flushed to disk once (user decision 2026-12-27). Linux uses `fsync`, Windows uses `FlushFileBuffers`.

A successful `write` means that the data entered the page cache of the operating system, not that it is on disk. The operating system flushes the cache later (about 30 seconds by default on Linux), so if power is cut before that, a successful write also disappears. The call that demands a flush down to the disk is `fsync`. Before the fix this call was absent, so an interval file closed only a short time ago could also be lost to a power cut.

| Item | Content |
| --- | --- |
| When it flushes | Just before an interval file is closed. All of: closing at a boundary, closing at shutdown, closing after a write failure (when an intact part remains) |
| Why not per packet | `fsync` blocks the thread until the disk answers that it received the data. Packets arrive at 120 per second and one call can take from several ms to tens of ms, so the store thread cannot keep up if it is done per packet. Done per interval, it is once per channel in 180 seconds with the default configuration |
| Order | The interval file is flushed and closed, then the index line is written, and the index is flushed too. A file the index points to is always on disk (the target of the reference is made durable first) |
| Folder | On Linux, the folder is flushed too when a file is flushed for the first time. The name of a new file is content of the folder, so flushing only the file does not guarantee that the name remains. On Windows, flushing the file handle also flushes the metadata of that file |
| If the flush fails | It is logged as `ERROR`, and the file is closed and written to the index. The content remains in the cache of the operating system, so it is not dropped |
| What is guaranteed | A closed interval file and its index line remain even if power is cut |
| What is not guaranteed | The interval being written can lose the tail that the operating system has not flushed yet. The case where the disk device keeps its own cache and answers falsely that it flushed cannot be prevented |
| Thread | The store thread. It is a blocking call and the store thread is its dedicated thread (P2) |
| Log | The `segment closed` line carries `sync_us`, the time the flush took |

| Time | Contract value | Source | Measurement |
| --- | --- | --- | --- |
| Sum of the time to flush four channels at one boundary | Shorter than the time the packet queue takes to fill. The queue holds 64 and packets arrive at 120 per second, so 0.53 seconds | Calculated from the queue ceiling `queue.packets` and the frame rate of the assignment | 1 hour run under the assignment's condition, 20 boundaries: Windows 46 ~ 233 ms (average 131 ms), Linux PC 99 ~ 157 ms (average 136 ms). The packet queue filled to at most 32 and nothing was dropped (`docs/experiments` section 32.1) |

### 4.18 Picture buffers are reused

`FfmpegReader`, which reads files and streams, does not allocate a new buffer for each picture. It takes back used buffers and reuses them (`BufferPool`). It was decided to measure first and adopt it only if it had an effect (user decision 2026-12-27), and the measured result is below (`docs/experiments` section 29).

One picture is 3.1 MB at 1920x1080 and 12.4 MB at 3840x2160. Allocating a new buffer for each picture has two costs.

| Cost | Content | What was measured |
| --- | --- | --- |
| Page faults | A page of an address range newly received from the operating system enters the kernel on its first write and receives a physical page filled with 0. With 4 KiB pages, 3.1 MB is 760 pages and 12.4 MB is 3,038 pages. If the used range is returned to the operating system, this repeats on the next picture | Windows: 761 and 3,043 per picture. That is once per page. Linux: 0~45 and 40~496 depending on the run. glibc held most of the freed range |
| Writing twice | `std::vector` fills the whole range with 0 when it is created. The picture is copied on top of that, so the same memory is written twice | On Linux, even in a run with 0 faults, a new buffer took 1.76 ms and a reused buffer took 1.11 ms (1920x1080) |

When a buffer is reused, the pages stay attached and nothing is filled with 0.

| Time to put one picture into a buffer (average) | New buffer | `BufferPool` |
| --- | --- | --- |
| Windows PC, 1920x1080 | 0.78~0.86 ms | 0.29~0.31 ms |
| Windows PC, 3840x2160 | 2.98~3.05 ms | 1.19~1.30 ms |
| Linux PC, 1920x1080 | 1.76~2.12 ms | 1.30~1.31 ms |
| Linux PC, 3840x2160 | 8.83~12.20 ms | 4.21~4.22 ms |

The condition is four threads that each put one picture every 1/30 second. The effect on the whole collection program (rejected sets, CPU) is seen in the 1 hour run and the 4K measurement, not in this table.

| Item | Content |
| --- | --- |
| Responsibility | Lends byte buffers of the same size and takes them back when the last reference disappears |
| Provides | `acquire(byteCount)`: a buffer of that size. The content is unspecified and the receiver overwrites all of it. `get_stats()`: the number newly allocated, the number reused, the number released without being taken back, the number of idle buffers |
| How buffers are taken back | A buffer goes out as a `shared_ptr`. When the reference count becomes 0, the deleter puts the buffer into the pool. A picture leaves the reading thread and passes through the capture and encode threads, so the thread on which the last reference disappears is not fixed |
| Why buffers are not overwritten while in use | Only a buffer whose reference count became 0 enters the pool. A picture that someone holds does not go out again |
| Thread | Called from several threads. The list of idle buffers is protected by one mutex. The work done while locked is putting one pointer into the list or taking one out, 30 times per second per channel. Allocation and release are done outside the lock |
| Ceiling (P5) | Up to `idleLimit` idle buffers are kept. Beyond that, the buffer is not taken back and its memory is released. This does not drop data, so no log is written and only the count is kept |
| Value of the ceiling | Per channel, `queue.frame_sets` + the number of read-ahead pictures (`capture.read_ahead_frames` for a file, `capture.jitter_buffer_frames` for a stream) + 3. This is the number of pictures that can be alive at the same time in one channel. The 3 are the one being read, the one held by capture, and the one being encoded (an implementation assumption). A file channel with the default configuration has 15, which is 47 MB at 1920x1080 |
| A request of a different size | If the size of the idle buffer differs, that buffer is released and a new one is allocated |
| A buffer that outlives the pool | The deleter sees the pool through a weak reference. If the pool disappeared first, the buffer is simply freed |
| Failure | `std::bad_alloc` if memory cannot be allocated. This is the same as `make_shared` before the fix |
| Where it is not applied | Cameras (`OpenCvCameraDevice`, `CcapCameraDevice`). That path includes color conversion and it was not measured on that path |
| Configuration key | None. The ceiling is calculated from the existing keys above |

### 4.19 The channels of one set are encoded together

The encode stage encodes the pictures of one set that passed verification at the same time on per-channel threads, and moves to the next set after all of them finish (`EncoderGroup`. user decision 2026-12-27: finish together, no new queue). Before the fix, one encode thread encoded the channels in turn, starting from channel 0.

The encoders of the channels do not share state with each other. There is one encoder per channel and the input pictures are separate too. If one thread does in turn work that has no reason to be done in order, the time for one set is added up by the number of channels. With a structure that splits the work, does it at the same time and gathers it in one place (fork-join), the time for one set becomes the time of the channel that took the longest.

| Item | Content |
| --- | --- |
| Responsibility | Holds one encoder and one thread per channel, encodes the pictures of one set on their own threads, and returns when all of them finish |
| Provides | `encodeSet(jobs, outputs)`: packets per channel. false if even one fails. `stop()`: ends the threads. `flush(channel, output)`, `closeAll()`: on the caller's thread, after the threads have ended |
| Thread | 1 per channel. An encoder is used only on that thread. The "one thread only" condition of `IEncoder` is kept by pinning the thread. Encoding is not done while holding a lock |
| How work is handed over | There is no queue. The work of the current set is placed in one slot per channel and the thread is woken with a condition variable. The caller waits until the remaining work becomes 0. There is only one slot, so nothing accumulates (P5) |
| Order | One set at a time. The order of pictures within a channel does not change. Packets are put into the packet queue in channel number order after all of them finish. This is the same order as before the fix |
| When it falls behind | If encoding is slow, the frame queue fills and the oldest frame is dropped. This is the same as before the fix (section 4.4). No new queue was added, so there is no additional place for delay to hide |
| Failure | If an encoder returns false or throws an exception, `encodeSet` for that set is false. The work of the other channels is waited for to the end. The encode stage ends with an exception as before the fix. No exception is let out of a thread |
| P3 | If a channel number written in a job is out of range or appears twice in one set, nothing is encoded and the result is false |
| Configuration key | None. The default of `encoder.threads` (the number of threads one encoder uses internally) is unchanged. 0, 1 and 2 are measured and the recommended value is written in `docs/experiments` section 30 (user decision 2026-12-27) |

The waiting threads can outnumber the working threads. If `encoder.threads` is 0, x264 creates several threads per encoder, and when four channels run at the same time that number exceeds the number of cores. When there are more threads than cores, context switches only increase and the work does not get faster, so the value is decided by measurement.

Measured result (`docs/experiments` section 30, one 60 second run per condition):

| Condition | In turn | Together |
| --- | --- | --- |
| Four 1920x1080, `encoder.threads` 1, Windows PC | 2,639 frames dropped | Nothing dropped, memory 780 MB |
| Four 1920x1080, `encoder.threads` 1, Linux PC | 4,144 frames dropped | Nothing dropped, memory 845 MB |
| Four 1920x1080, `encoder.threads` 0 | Nothing dropped, 1,691 MB and 2,338 MB | Nothing dropped, 1,699 MB and 2,338 MB |
| Four 4K, `encoder.threads` 1, Windows PC | 3,729 frames dropped | Nothing dropped, memory 1,498 MB |
| Four 4K, `encoder.threads` 0, Linux PC (all cores used) | 306 sets stored, 783 missed ticks | 516 sets stored, 1,426 missed ticks |

- If the encoder already uses several threads and cores are left over (`encoder.threads` 0 or 2), nothing is gained by encoding together. The gain is that each encoder can now be given only one thread. In that case memory falls below half.
- On a machine that uses all cores, the place where data is lost moves from the frame queue to the capture threads. When the encode threads use all the cores, the capture threads cannot wake up on the tick. The stored sets were the same or more, but this structure does not make up for insufficient CPU.
- The encode time of one channel does not decrease. On the Linux PC, one thread for one 4K channel could not keep up even when encoding together.
- Recommendation: `encoder.threads` 1 for four 1920x1080 channels. The default stays 0 (user decision 2026-12-27).

### 4.20 The way to wait for a tick is chosen by configuration

There are two ways for a capture thread to wait for a tick, and `capture.tick_wait` chooses between them (user decision 2026-12-27). The default is `spin`, the way used until now. Thread priority is not changed by configuration (same decision).

The way to wait is a choice of which of two costs to pay. Waiting asleep (blocking) does not use a core in the meantime, but on wake-up the scheduler has to put the thread back on a core. That time depends on the resolution of the timer and on the thread that was using the core at that moment, and it differs from thread to thread. Waiting while holding the core (busy waiting) involves no wake-up, so the thread moves as soon as it sees the signal, but that core cannot do other work while it waits. The criterion of a spin lock is that waiting while holding the core pays off only when the waiting time is shorter than one context switch. This program mixes the two. It sleeps until 2 ms before the tick and waits while holding the core only for the last 2 ms (section 4.11).

| Value | Capture thread | Trigger thread | What is paid |
| --- | --- | --- | --- |
| `spin` (default) | Wakes up 2 ms before the tick and waits while holding the core until it is released | Wakes the capture threads 2 ms before the tick, waits while holding the core until the tick, then releases them by writing one value | On every tick, (number of channels + 1) threads each use a core for 2 ms. At 30 fps that is 6 % of a core per thread |
| `sleep` | Sleeps on a condition variable until it is released | Sleeps until the tick time, then wakes all of them with the condition variable | The wake-up time differs from thread to thread. That difference goes directly into the timestamp offset between channels |

| Item | Content |
| --- | --- |
| What is the same | One release per tick, a tick that has passed is not handed out, a channel that is not ready is waited for up to `capture.release_wait_ms`, when the limit is exceeded the channel is excluded, the others are released and it is counted, and on stop every waiting thread wakes up |
| Configuration key | `capture.tick_wait`: `spin` (default), `sleep`. Any other value refuses the start |
| Lock | `sleep` changes the release value while holding the lock and then notifies. If it were changed without the lock, a thread that has checked the condition and is just about to sleep would miss the notification (lost wakeup) |
| Measurement | Both values were measured on two machines (`docs/experiments` section 31). See the table below |
| Earlier decision | This decision (2026-12-27) changed the decision of 2026-12-07 that "the spin experiment is not done" |

The measured values are as follows. Four 1920x1080 channels, 240 seconds, two runs per value, written as ranges.

| Machine | `tick_wait` | Rejected | Worst between channels (us) | Worst lateness after the tick (us) | Average cores |
| --- | --- | --- | --- | --- | --- |
| Windows PC | `spin` | 0 | 99~216 | 218~281 | 2.42 |
| Windows PC | `sleep` | 0 | 200~316 | 2,115~2,494 | 2.26~2.27 |
| Linux PC | `spin` | 0 | 8~12 | 14~20 | 7.11~7.13 |
| Linux PC | `sleep` | 0 | 127~131 | 247~254 | 6.84~6.85 |

- The result came out as the theory said. `sleep` uses 0.15~0.28 fewer cores and pays for that with wake-up time. The lateness after the tick grew more than ten times on the Linux PC and more than eight times on Windows.
- The offset between channels, which the verdict looks at, also grew (from 12 us to 131 us on the Linux PC), but it is within the allowed value of 2,000 us. In the measured range, `sleep` also has no rejected sets.
- The default is kept as `spin`. The margin to the allowed value is larger, and the cores it costs are left over on both machines. On a machine where encoding falls behind for lack of cores, `sleep` is recommended. `sleep` was not measured under heavy load conditions or in a 1 hour run at that time.
- Both were measured on Windows on 2026-12-31 (`docs/experiments` section 34). `sleep` for 1 hour: 107,995 sets, none rejected, no missed tick, worst offset 451 us, 2.15 cores. With eight load processes so that no core is idle, 10 minutes each: `sleep` kept all 17,990 sets and dropped 20 frames at the frame queue; `spin` kept all 17,997 sets in one run and lost 17,994 of 17,995 in the other, with one channel missing at every tick from the third tick to the end. On a machine with no core left over `spin` can therefore lose synchronization completely, and the state is visible as `locked` false in the status. The default stays `spin` (user decision 2026-12-31): the conditions of the assignment leave cores over, and there `spin` has the smaller offset between channels. `sleep` is the setting that kept every set on a machine with no core left over. The state in which `spin` loses every set is a defect outside the conditions of the assignment and was not fixed. On the Linux PC with twelve load processes both values lost about 1 % of the sets (141 and 192 of about 17,980 with `spin`, 168 of 17,993 with `sleep`), by long reads of the file channels and not by late wake-ups, and `sleep` for 1 hour without load kept all 107,996 sets (`docs/experiments` section 35).

### 4.21 Whether a rejected set is dropped or stored is chosen by configuration

What to do with a set rejected by the verdict is chosen by `sync.rejected_set` (user decision 2026-12-27). The default is `drop`, the same as until now. It follows "encoding after timestamp verification" of the assignment 3.3 as written.

`drop` enlarges the problem of one channel into a loss on all channels. If one channel misses a tick, the pictures of the remaining healthy channels are dropped too. With N channels and a probability p that each channel misses a tick, the probability of losing a set is 1 - (1 - p)^N, which is close to N p when p is small. With four channels it is four times that of one channel. Whether to drop or not is a matter for the side that uses the data. The verdict (the criterion) and the handling after it (the policy) are separated, so the verdict is left as it is and only the handling is chosen.

`store` puts unverified data into the same files as verified data. For that reason, which tick was rejected and which channels were stored are always recorded together. Without the record, such a set cannot be told apart from a set that passed, and at a tick where a channel is missing it cannot be known that the property "the k-th picture of every channel file is the same tick" is broken.

| Item | Content |
| --- | --- |
| Configuration key | `sync.rejected_set`: `drop` (default), `store`. Any other value refuses the start |
| `drop` | A rejected set is not encoded. `unlocked.csv` is not created |
| `store` | The pictures of the channels present in a rejected set are encoded and stored, and one line per set is written to `unlocked.csv` |
| `unlocked.csv` | It is placed in the session folder. The columns are `tick, verdict, max_offset_us, stored_channels` (user decision 2026-12-27) |
| Values of `verdict` | `offset_exceeded` (all channels are present but 2 ms is exceeded), `incomplete_set` (a channel is missing). The names were chosen by the implementation |
| Values of `stored_channels` | The encoded channel numbers joined with `;` from the smallest. Example: `0;1;3`. The separator was chosen by the implementation |
| What is not stored | A set whose channel numbers are out of range or duplicated, and a set with mixed ticks (`tick_mismatch`). They cannot be handed to the encoder (P3). No line is written either |
| Counts | The counts of the verdict (`verified`, `locked`, `rejected`) are the same for both values. The number of sets that were rejected but stored is in `pipeline_status.unlockedStoredTotal` and in the exit log of the encode stage. The status JSON does not change |
| Keyframes | Making the first picture of an interval a keyframe is counted separately per channel. For a channel missing at the first tick of an interval, the first picture encoded in that interval becomes the keyframe |
| The path the record takes | The encode thread puts the verdict result into the packet queue ahead of the packets of that set, and the store thread writes it to the file. File writing is done only on the store thread (P2). There is no new queue. If the packet queue overflows, the record is dropped like a packet and the queue counts it (P5) |
| When it is flushed to disk | When an interval file is closed and at the end (the same times as section 4.17). Flushing per line would mean 30 flushes per second while one channel is dead, and the store thread would fall behind |
| Size of the file | Even if every tick is rejected, one line is about 40 bytes, so it is about 4 MB per hour. No ceiling was set |

### 4.22 The number of channels is changed while running

When `set_channels` is received during collection, only the fourth channel is added or removed without stopping the pipeline (user decision 2026-12-27). Before the fix, the whole pipeline was stopped and restarted, so the three channels that did not change also lost the pictures between the stop and the start and were split into a new session folder. The collector accepts only 3 or 4 channels, so what changes is always the last channel (number 3) alone.

Changing one part must not harm the availability of the parts unrelated to it. For that, every thread has to know the moment of the change as the same value. If each thread reads "from now" separately, some tick is seen as three channels by the capture threads and as four channels by the verdict. So one **tick number** of the change is fixed instead of a time of the change, and capture, trigger, set assembly, verdict and encode all ask for the number of channels by tick number (`ChannelPlan`). The tick number is carried in the frame and follows it through the stages, so however much is backed up in the queues, the same tick is processed with the same number of channels everywhere. This is the same method as fixing a boundary by a sequence number (epoch) instead of a time when a configuration is changed in a distributed system.

| Item | Content |
| --- | --- |
| Responsibility (`ChannelPlan`) | Answers the number of channels for each tick number. A change is recorded as "N channels from this tick" |
| Boundary tick | It is fixed inside the lock of the trigger thread: the tick after the tick that has been woken now (`TickTrigger::scheduleChannelCount`). Only the trigger thread hands out tick numbers, so that is also the only place that can pick, without fail, a tick that has not yet been handed out to anyone. When the trigger thread wakes a tick, it reads the number of channels of that tick inside the same lock. So there is no approximate value such as a margin of ticks. If it falls on the same tick as the previous change, it is pushed back by one tick |
| Verdict at the boundary | Sets are judged with the new number of channels starting from the set of the boundary tick (user decision 2026-12-27) |
| When removing | The capture thread of channel 3, while waiting for the boundary tick, receives the answer "there is no fourth channel at this tick", closes its input and ends. It is not counted as a ready thread, so the trigger thread waits for only three threads from the boundary. When the encode thread meets the boundary set, it ends the encoder thread of channel 3, emits the packets held by the encoder, closes the encoder (`EncoderGroup::detach`), and sends "close the file of channel 3" to the store thread through the packet queue (`queued_packet::endOfChannel`). The store thread closes that file and writes it to the index. This marker is put in after waiting until the queue has room |
| When adding | The input of channel 3 is opened on a new capture thread, which holds the first picture (a webcam takes a few seconds). During that time the three channels keep running as they are. The boundary tick is fixed after the first picture is held. Before that, the trigger thread does not wait for this channel. When the encode thread meets the boundary set, it opens a new encoder for channel 3 and attaches a thread (`EncoderGroup::attach`). The first picture becomes the first keyframe of a new file. When a channel that was removed earlier comes back, both the encoder and the file are new |
| If adding fails | If the input does not open, if there is no picture size or no first picture, or if the input throws an exception, no boundary is fixed. The three channels keep running as they are. The failure is recorded (P4), and the main thread notices it on its next patrol (`takeChannelChangeFailure`) and returns the number of channels in the control state to 3 (the `channel_change_failed` action). A failure after the channel has come in ends collection, like a failure of any other channel |
| What does not change | The session folder, the files and encoders of channels 0~2, the tick numbers, the cumulative counts. The format of the commands and of the status JSON |
| What changes | `set_channels` during collection does not stop and start. `channels` in the status JSON is the new number of channels from the moment of the request. The ceiling of the frame queue is counted with the configured number of channels (the length of `capture.channels`): `queue.frame_sets` × the configured number of channels |
| Threads and locks | `ChannelPlan` is protected by one short lock. Nothing waits or does input or output while holding the lock. A change is recorded only while holding the lock of the trigger thread. The lock order is the lock of the trigger thread, then the lock of `ChannelPlan`, and there is no reverse order. The threads that record are the main thread (when removing) and the capture thread of the incoming channel (when adding) |
| Ceiling (P5) | 8 changes are remembered. Beyond that, the oldest is forgotten. Processing of that tick has already finished |
| P3 | The number of channels is 3 or 4, and at most the configured number of channels. Anything else is refused. The same number has nothing to do. A channel number that crossed a queue is compared with the number of channels of that tick before it is used: a set containing a picture of a removed channel is rejected and not stored either, and a close marker for a channel that does not exist is refused and counted |
| One at a time | Until the added channel holds its first picture, the next change is refused and recorded (`reason=change_in_progress`). The control state returns to the number of channels the collector has |
| While starting | If there is no tick yet because the inputs are being opened, the main thread waits until the ticks start and then makes the change. If the start failed or a stop is in progress, it refuses without waiting. The main thread waits this way in `stop` too (section 4.10) |
| Thread of a removed channel | The capture thread of a removed channel ends at the boundary tick. When a channel is added to that slot again, the main thread waits for that thread to end. There are only as many thread slots as the configured number of channels and they do not grow (P5) |
| What is left in the queues | What was left in the frame queue and the packet queue at the moment of the change is processed as it is. A set is judged with the number of channels of its own tick, so even if four-channel sets from before the boundary and three-channel sets from after the boundary are mixed in a queue, each is a complete set |
| While stopped | The same as before the fix. The next start begins with that number of channels |

What was verified and what was not is as follows.

- While running with four fake inputs, one was removed and 40 more sets were stored. Rejected sets did not increase, there was one session folder, and the packet counts of channels 0~2 equaled the fixed number of sets. The file of the removed channel was closed and entered in the index before the run ended, and it decoded completely.
- While running with three fake inputs, an input that takes 400 ms to open was added. During the open the three channels stored more than 6 additional sets, and the first file of the incoming channel started with a keyframe.
- An input that does not open and an input that throws an exception on the first read were added. The three channels kept running as they were, the failure was reported once, and a normal input added after that came in.
- Adding again right after removing was done with both values, `spin` and `sleep`. The six refusal conditions (before start, fewer than 3, no slot, no input, adding in progress, after stop), a change while starting, and a stop while adding were tested.
- With real file inputs, `CollectorController` was changed to 4, 3, 4. There was one session folder.
- With `set_channels` commands that went through the server and the broker, the number was changed to 3, 4, 3, 4 while the fourth channel was switched among a file, a webcam and an RTSP stream (Linux PC, `docs/experiments` section 32.3). In all three runs there was one session folder and the other three channels lost no sets. The same was done on Windows with a webcam and an RTSP stream. The 1 rejected set of the webcam run was caused by the camera delivering a picture late.

### 4.23 Storing stops when disk usage reaches the limit

Storing stops before the disk becomes full (user decision 2026-12-28). The limit is a usage of 90 % and is changed with `storage.disk_usage_stop_percent`. Only storing stops, and collection, the verdict and the status report continue (same decision, the same direction as "only storing stops" in section 4.16).

A full disk is not a problem of this program alone. Other processes that use the same disk and the operating system also become unable to write, and a file system fragments more and slows down as free space shrinks. With a shared resource, the user of it has to step back on its own before it runs out (admission control), and the criterion has to be a level before that (high watermark), not the moment the resource runs out (`ENOSPC`). The failure handling of section 4.16 remains as it is. The limit prevents the disk from filling, and the failure handling covers the cases where a write fails for other reasons.

| Item | Content |
| --- | --- |
| Responsibility (`DiskGuard`) | Answers whether a new file may be opened. Once it sees that usage is at or above the limit, it keeps answering no from then on |
| Usage | (total size - free space available to this process) / total size, as a percentage with the fraction discarded. It is the value of the disk that holds the storage folder. `Use%` of `df` rounds up, so it can be larger by 1. The formula was chosen by the implementation |
| Configuration key | `storage.disk_usage_stop_percent`: 0~100, default 90. 0 turns the limit off. Any other value refuses the start (user decision 2026-12-28) |
| When it checks | Just before an interval file is opened (user decision 2026-12-28). For video it is per channel, and the same for the sensor file. The interval being written is written to the end. So the amount written beyond the limit is at most the size of one interval |
| After stopping | No new file is opened. Packets and sensor rows are dropped and counted (`write_failures`). `storing` in the status JSON becomes false. No keyframe is requested, because storing will not resume |
| Storing again | It does not happen by itself (user decision 2026-12-28). A `start` after a `stop` looks at the usage again. This removes storing switching on and off near the limit (thrashing) |
| If usage is already at or above the limit at start | Collection starts and storing is not done from the beginning. The session folder and the index file are created |
| If usage cannot be read | Storing is not blocked. A warning is logged once. If it stopped because usage cannot be read, the limit would harm availability. This was chosen by the implementation |
| Log | One `ERROR` line when it stops (`storing stopped reason=disk_usage`, with the usage and the limit). One line per channel and one for the sensor |
| Threads and locks | The store thread and the sensor thread use it together. The state is one `std::atomic<bool>`, and once it is set it is never cleared, so no lock is needed. The call that reads usage is blocking, and both threads are dedicated threads for file input and output (P2) |
| Queue | None |
| Lifetime | Created anew on every `start`. The pipeline and the sensor collection hold it together |

What was verified (Linux PC, 2026-12-28, `docs/experiments` section 33.2): the memory disk was filled to 89 % and the run used a limit of 90. When the third interval was opened, all four channels and the sensor logged `storing stopped reason=disk_usage usage_percent=90 limit_percent=90` and stopped. For the 50 seconds after that, free space did not fall from 789 MB, and collection continued up to 2,100 sets with no missed tick. After space was freed and `stop`, `start` were sent, the new session stored from the beginning. On Windows the same run was done with a 1 GB NTFS virtual disk (2026-12-29, section 33.3): it stopped with `usage_percent=91` when the third interval was opened, free space did not fall from 89 MB, collection continued up to 2,114 sets with no missed tick, and after `stop`, `start` the new session stored from the beginning.

## 5. Safety and Security Design

- There is no output that moves a mechanism, so a safety state machine is not applicable.
- Control commands are received only on `video/control`. Unknown commands and out-of-range values are refused and the reason is recorded.
- No accounts are used for the broker and the server, so the configuration file holds no secret values (user confirmation 2026-11-29).
- TLS can be used for the connections to the server and the broker (user decision 2026-11-28, scope 2026-11-30). If the address is `https://` or `ssl://` it is TLS, and if it is `http://` or `tcp://` it is plain text. The plain text path was completed first and TLS was laid on top of it.
- Verification is server-side authentication. The collector and the server check the certificate of the peer with a CA file (`tls.ca_file`, `--tls-ca`) and match the name in the certificate against the host of the address. If either is wrong, no connection is made and it is recorded as a transmission failure. No collector-side certificate or account is used.
- The certificates belong to the self-signed test CA that `tools/make_test_certs.sh` creates. Private keys are not put into the repository (`certs/` is in `.gitignore`). The unit tests create certificates in a temporary folder at run time and use them.
- If the server cannot read the certificate or the key, it does not start. Run arguments with only the certificate or only the key are refused.

## 6. Communication Protocols

| Protocol | Layout | Used by | Status |
| --- | --- | --- | --- |
| Status JSON | The table below. The example of the assignment 3.4 with fields added (user decision 2026-11-29) | HTTP POST `/status`, MQTT `video/status` | HTTP implemented |
| Control JSON | `{"command":"start"}`, `{"command":"stop"}`, `{"command":"set_channels","count":3}` | HTTP POST `/control`, MQTT `video/control` | implemented |
| Server API | `docs/openapi.yaml` | `status_server` | implemented |
| Sensor CSV | `no,time,temperature,humidity,acceleration` in one row (user decision 2026-11-28, 2026-11-29). On input, only whether `no` is a number and whether `time` is 1~32 characters are checked, and `time` is not used. Playback follows the reading period. `#` comments and the header row are skipped. Row length limit 256. When storing, `no` continues through the session, `time` is local time, and values have two decimal places | `CsvSensorSource`, `SensorFileWriter` | implemented |

The fields of the status JSON are as follows. The receiver checks the type and range of every field and, if one does not fit, refuses with the reason (`parseStatusJson`).

| Field | Type | Definition | Check on receipt |
| --- | --- | --- | --- |
| `collector_id` | string | The collector name in the configuration file | 1~64 characters of letters, digits, `_`, `-` |
| `timestamp` | string | The local time at which the status was created | `YYYY-MM-DD HH:MM:SS.mmm` |
| `state` | string | `running` or `stopped` | One of the two values |
| `target_fps` | integer | The configured common frame rate | 20~30 |
| `channel_status[]` | array | One per channel | 3~4 items |
| `channel_status[].id` | integer | Channel number. Starts from 0 | 0~3 |
| `channel_status[].fps` | decimal, 1 place | The number of frames captured since the previous status divided by the elapsed time | 0~1000 |
| `channel_status[].queue_length` | integer | The number of frames of that channel waiting for encoding | Non-negative integer |
| `channel_status[].storing` | boolean | true if that channel is being written to a file now. false after a write fails until it is stored again (section 4.16, user decision 2026-12-27) | Boolean. Read as true if absent |
| `channel_status[].write_failures` | integer | The number of packets that could not be stored on that channel since the start (user decision 2026-12-27) | Non-negative integer. Read as 0 if absent |
| `sync_status.max_offset_ms` | decimal, 2 places | The worst time offset between channels since the previous status | 0 or more |
| `sync_status.locked` | boolean | true if there are sets verified since the previous status and none was rejected | Boolean |
| `sensor_status` | object or null | The most recent sensor sample. 2 decimal places. null if there is none | Three numbers or null |
| `stored_files` | array of strings | Recently closed files. In the form `session folder/file`, oldest first. At most 16 (the assignment 3.6, user decision 2026-11-29). A file being written is not included | 16 or fewer, each 1~255 characters |
| `rejected_sets` | integer | The number of sets not encoded since the start. Sets over 2 ms and incomplete sets combined | Non-negative integer |
| `dropped_frames` | integer | The number of frames dropped since the start because the frame queue was full | Non-negative integer |
| `dropped_packets` | integer | The number of packets dropped since the start because the packet queue was full | Non-negative integer |

A decimal is the number rounded at that place. It is a JSON number, so trailing zeros are not written. 24.50 goes out as `24.5`.

The responses of the server are as follows (user decision 2026-11-29).

| Request | Response |
| --- | --- |
| `POST /status` | 200 `{"result":"ok"}`. A format error is 400 `{"error":"..."}`. If it cannot be written to the history, 500 `{"error":"history write failed"}` |
| `GET /status` | 200 and the last received status with `received_at` added. 404 if none was ever received |
| `GET /status/history?limit=N&from=T&to=T` | 200 `{"count":n,"statuses":[...]}`. Newest first, and each item has the same format as `GET /status`. An empty list if nothing matches. `limit` is 1~1000, 20 if absent, and 400 if out of range. `from` and `to` select by `received_at`, both ends included, each optional, in the notation of `received_at` (`YYYY-MM-DD HH:MM:SS.mmm`, user decision 2026-12-31); 400 if either is not such a time or `from` is later than `to`. A server started without `--db` answers 503. 500 if it cannot be read |
| `DELETE /status/history?before=T` | 200 `{"deleted":n}`. Deletes the statuses with a `received_at` earlier than `before`; without `before` it deletes all (user decision 2026-12-31). The latest status of `GET /status` is not touched. 400 if `before` is not a time in that notation, 503 without `--db`, 500 if the history cannot be changed. The deletion is logged as a warning with the row count. The server has no accounts, so whoever reaches it can call this |
| `POST /control` | 200 `{"result":"published"}`. A format error is 400. 503 if it cannot be published to the broker |

The status history is user decision 2026-12-06. Every received status is kept, `GET /status` is left as it is, and queries are served on a new path. The history is turned on by the server run argument `--db <file>`, and without it only the last status is kept in memory as until now. The default 20 and the maximum 1000 of `limit` and the row limit of 100,000 are values chosen by the implementation.

## 7. Failure Detection and Recovery

| Peer | Detection | Recovery | Status |
| --- | --- | --- | --- |
| Network stream | Open 5 seconds, read 3 seconds, frame stall 3 seconds (user decision 2026-11-11). The end of the stream also counts as a disconnection | Closes the connection and reconnects after 2 seconds. Meanwhile `read()` answers `retry` and the run continues. A set that lacks that channel is rejected as `incomplete_set`. A failure at the first open is treated as a configuration error and ends the run. If the size of the returned stream differs from the first one, it is not accepted and the open is tried again | implemented |
| Status server | 200 does not arrive within 3 seconds of connecting and 3 seconds of response (user decision 2026-11-28) | Retries once after 10 seconds with the latest status. After that, the normal period. Each transmission opens a new connection, so once the server is back the next transmission reaches it | implemented |
| File of the status history (server) | Cannot be opened at start. A write or a read fails during the run. A file locked by another process is waited on for up to 2 seconds (a value chosen by the implementation) | If it cannot be opened, the server does not start. A status that could not be written is still kept as the last status and the sender is answered with 500. The collector counts it as a failure and sends the latest status again after 10 seconds. A query that could not be read gets 500 | implemented |
| Collector (seen from the server) | A status or a command that cannot be read | Rejects it with 400 and records the reason. The status it held is kept | implemented |
| MQTT broker | A connection attempt does not finish within 3 seconds, keepalive 20 seconds (user decision 2026-11-29) | Connects again. The wait starts at 2 seconds and doubles on every failure, up to 30 seconds. Once connected it returns to 2 seconds. The subscription is made again on every connection. A publish during the disconnection fails at once | implemented |
| Response of the broker | No acknowledgement arrives within 3 seconds of a publish (an assumption of the implementation. The same value as the HTTP response limit) | The collector retries once after 10 seconds, the server answers 503 | implemented |
| Sensor CSV | A row fails to parse | Skips that row and records the cumulative count | implemented |
| Video file write | Open fails, a write does not write everything (`SegmentWriter`, section 4.16) | Closes that file and writes again to a new file from the next keyframe. It does not remove the channel or stop the collection. The packets in between are dropped and counted per channel | implemented |
| Sensor file write | Open fails, the header row or a row is not written completely (`SensorFileWriter`, section 4.16) | Cuts off the partly written row, drops that row and counts it. Writes again at the next row. Sensor reading and the status report continue | implemented |
| Disk usage | The usage read just before opening an interval file is at or above `storage.disk_usage_stop_percent` (`DiskGuard`, section 4.23) | Does not open a new file. Packets and sensor rows are dropped and counted. The collection continues. Nothing is stored again until the `start` after a `stop` | implemented |
| Repeated picture of the webcam | Every byte is the same as the previous picture (`WebcamVideoSource`, section 4.14) | Hands it over as it is and counts it. The set passes (user decision 2026-12-12: count it and leave it only in the log). It is not put in the status JSON. The log `repeated picture` records the cumulative count at most once per second and the total at close (user decision 2026-12-13) | implemented |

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

- Device tags: `app config capture sync encode store sensor status mqtt server test`. `status` marks the lines of the status transmission thread and is the same whether the status goes over HTTP or MQTT. Which one it is, `sender=` in the content tells
- Category tags: `LIFE CFG NET TX RX CMD STAT HW PROT SYS TEST`
- The log is written to the console and to a file together. The files are `logs/collector.log` and `logs/status_server.log` in the place where the program was run, and every line carries the date.
- The files are rotated by size. When 5 MiB is full the log moves to the next file, and up to 3 files are kept (user decision 2026-11-30). The log does not use more than 15 MiB of the disk. The hourly file scheme chosen at first was replaced with this.
- If the file cannot be opened, logging continues on the console alone and that fact is left in one line. The server inside the container is such a case.
- Every record is flushed to the file at once. At a few lines per minute it costs nothing, and no line is lost on an abnormal exit.

## 9. Configuration

The configuration is one JSON file (user decision 2026-11-29). It is read with `collector --config <file>`. A missing key uses its default, and if there is an unknown key, its name (`unknown key capture.decoder_thread`) is written and the start is refused (user decision 2026-12-27). If unknown keys are ignored, a misspelled key falls back to its default with no sign at all. Wrong input must be exposed at the earliest boundary (fail-fast), and in a measurement tool, whether the run used the intended configuration is the premise of the result. The check applies to all four levels, the top level, the sections, the channel entries and the sensor ranges, and it is case sensitive. Every value is accepted only after its range is checked. The example is `config/collector.example.json`.

| Key | Default | Allowed range |
| --- | --- | --- |
| `collector_id` | `collector01` | 1~64 characters of letters, digits, `_`, `-` |
| `capture.fps` | 30 | 20~30 (assignment overview) |
| `capture.decoder_threads` | 1 | 1~64. Set by measurement (`docs/experiments` section 16.3): 1 thread decodes 1080p at 440 frames per second, and adding more leaves CPU and rejections the same and only increases memory |
| `capture.release_wait_ms` | 8 | 0~16. The limit for waiting on a channel that is not ready at the tick time. 0 means no waiting |
| `capture.tick_wait` | `spin` | `spin`, `sleep`. How a capture thread waits for the tick (section 4.20) |
| `capture.read_ahead_frames` | 4 | 0~8. The number of frames a file channel decodes ahead of the tick. 0 means no read-ahead. The default is user decision 2026-12-01. The upper limit 8 is user decision 2026-12-06. At first it was 16. The memory was measured: with four 1080p channels each additional frame adds 11.9 MB, 8 frames add 94 MB and 16 frames add 190 MB (`docs/experiments` section 10). The longest delay seen in file reading was 0.05 seconds, which is less than two frames. It was lowered because no measurement requires more than 8 frames (0.27 seconds' worth) |
| `capture.jitter_buffer_frames` | 3 | 0~8. The number of frames a webcam or stream channel holds before handing them over. 0 means holding none. The default and the key are user decision 2026-12-06. The upper limit 8 is a value matched to the upper limit of the read-ahead. For each frame, the video of that channel is stored one tick later (section 4.13, `docs/experiments` section 13) |
| `capture.channels[]` | None. Required | 3~4 entries (assignment overview). `type` is `file`, `webcam`, `network`. `path` is required. The `path` of a webcam is a device number 0~63. On Linux, number N points to the device file `/dev/videoN` in both libraries (user decision 2026-12-22). The `path` of a network channel is an `rtsp://` or `http://` address of 1024 characters or fewer. `loop` is for files only. `backend` is for webcams only and is `opencv` (default) or `ccap`: it selects the library that reads the camera. Even after the measurements on the two systems the default stays `opencv` (user decision 2026-12-24, assignment 3.1 specifies OpenCV `VideoCapture`). Other values, and `backend` on a channel that is not a webcam, are rejected. User decision 2026-12-06. The measurement is in `docs/experiments` section 18 |
| `encoder.backend` | `x264` | `x264` (calls libx264 directly) or `ffmpeg` (calls the same libx264 through libavcodec). Other values are rejected. The contract of the two implementations (Annex B, SPS and PPS at every IDR, the tick as pts, the requested picture as IDR) is the same. User decision 2026-12-06. The measurement is in `docs/experiments` section 19 |
| `encoder.preset` | `veryfast` | The preset name of x264 |
| `encoder.zerolatency` | false | |
| `encoder.threads` | 0 (the encoder decides) | 0~64 |
| `storage.output_dir` | `output` | |
| `storage.segment_seconds` | 180 | 1~86400 |
| `storage.cut_mode` | `force_keyframe` | `force_keyframe`, `plain_cut` |
| `storage.disk_usage_stop_percent` | 90 | 0~100. If the disk usage is at or above this value, no new file is opened. 0 turns it off (section 4.23) |
| `queue.frame_sets` | 8 | 1~1024 |
| `queue.packets` | 64 | 1~65536 |
| `queue.backend` | `mutex` | `mutex`, `lock_free`. The implementation of the frame queue and the packet queue (section 4.15) |
| `sync.rejected_set` | `drop` | `drop`, `store`. Whether a set rejected by the verdict is dropped or stored (section 4.21) |
| `shutdown.drain_limit_ms` | 30000 | 0~600000. 0 means no limit |
| `status.server_url` | Empty. No status is sent | `http://host[:port]` or `https://host[:port]`. A path and other schemes are rejected |
| `status.http_client` | `curl` | `httplib` (cpp-httplib) or `curl` (libcurl). Other values are rejected. It selects the implementation that sends the status over HTTP. The contract of the two implementations (a new connection per transmission, only 200 is success, finishes within the connect limit + the response limit, `https` is verified with `tls.ca_file` and the host name) is the same. User decision 2026-12-06. The default was changed from `httplib` to `curl` on 2026-12-24 (user decision): one transmission took 10.86 ms versus 0.348 ms on Windows and 0.101 ms versus 0.113 ms on Linux, and the collection results are the same (`docs/experiments` sections 21.3, 22, 24.1, 24.4) |
| `status.period_s` | 20 | 20~30 (assignment 3.4) |
| `status.connect_timeout_ms` | 3000 | 1~60000 |
| `status.read_timeout_ms` | 3000 | 1~60000 |
| `status.retry_delay_s` | 10 | 1 or more, less than `status.period_s` |
| `mqtt.broker_url` | Empty. MQTT is not used | `tcp://host[:port]` (default 1883) or `ssl://host[:port]` (default 8883) |
| `mqtt.client_id` | Same as `collector_id` | 1~64 characters of letters, digits, `_`, `-` |
| `mqtt.status_topic` | `video/status` (assignment 3.5) | 1~128 characters. Wildcards and whitespace are rejected |
| `mqtt.control_topic` | `video/control` (assignment 3.5) | 1~128 characters. Wildcards and whitespace are rejected. It must differ from the status topic |
| `tls.ca_file` | Empty | Required if `status.server_url` is `https` or `mqtt.broker_url` is `ssl` |
| `sensor.type` | `simulated` | `simulated`, `csv` |
| `sensor.path` | Empty | Required when `csv` |
| `sensor.loop` | true | For `csv` only. From the end of the file back to the start |
| `sensor.period_ms` | 100 | 10~60000 |
| `sensor.seed` | 1 | For `simulated` only. A non-negative integer |
| `sensor.temperature.min`, `.max` | -40, 85 | For `simulated` only. min <= max, magnitude 1e6 or less |
| `sensor.humidity.min`, `.max` | 0, 100 | Same as above |
| `sensor.acceleration.min`, `.max` | -19.6, 19.6 | Same as above |
 They are decided again after the benchmark (user decision 2026-11-29). The upper limits of the allowed ranges are values chosen by the implementation to keep a typo from becoming thousands of threads or queues. `--duration <seconds>` requests a stop once that time has passed. It is used for measurement and demonstration.
 The sources are as follows.

| Item | Default | Source |
| --- | --- | --- |
| Period of reading the sensor | 100 ms | user decision 2026-11-28 |
| Temperature range of the simulated sensor | -40 ~ 85 °C | user decision 2026-11-28 |
| Humidity range of the simulated sensor | 0 ~ 100 %RH | user decision 2026-11-28 |
| Acceleration range of the simulated sensor | -19.6 ~ 19.6 m/s² | user decision 2026-11-28 |
| Notation of sensor values | To the second decimal place | user decision 2026-11-28 |
| Open, read, reconnect and frame stall time limits of the network input | 5000, 3000, 2000, 3000 ms | user decision 2026-11-11 |
| Default number of channels, fps | 4, 30 | user decision 2026-11-28 |
| File splitting interval | 180 seconds | user decision 2026-11-28 |
| Status transmission period | 20 seconds | user decision 2026-11-28 |
| HTTP connect and response time limits | 3 seconds each | user decision 2026-11-28 |
| Retry after a failed status transmission | Once after 10 seconds. After that it returns to the normal period | user decision 2026-11-28 |
| Time allowed for storing the remaining items at stop | 30 seconds | user decision 2026-11-28 |
| Field name of the collector identifier | `collector_id` | user decision 2026-11-28 |
| Command that changes the number of channels | `{"command":"set_channels","count":3}` | user decision 2026-11-28 |
| Storage folder and file names | `{collector_id}_{YYYYMMDD_HHMMSS}/ch{N}_{YYYYMMDD_HHMMSS}.h264`, `sensor_{YYYYMMDD_HHMMSS}.csv`, `index.csv`. Local time, no per-channel folders | user decision 2026-11-28 |
| TLS certificate | A self-signed certificate for testing | user decision 2026-11-28 |
| Configuration keys of the status transmission (`status.*`) | The table above | user decision 2026-11-29 |
| Fields and criteria of the status JSON | The table in section 6 | user decision 2026-11-29 |
| `sync_status` of a period with no sets | 0.00 and false | user decision 2026-11-29 |
| Time strings (`timestamp`, `received_at`, the time in the sensor CSV) | Local time `YYYY-MM-DD HH:MM:SS.mmm` | user decision 2026-11-29 |
| Port and run arguments of the status server | 8080, `status_server --port <port>` | user decision 2026-11-29 |
| File of the status history | The run argument `--db <file>` of the server. Without it there is no history. `compose.yaml` uses `/data/status_history.db` on the volume `server-data` | user decision 2026-12-06 |
| Response codes and bodies of the server | The table in section 6 | user decision 2026-11-29 |
| MQTT configuration keys (`mqtt.*`). The topics are configuration too | The table above | user decision 2026-11-29 |
| MQTT status publish | The same status at the same period as HTTP, QoS 1 | user decision 2026-11-29 |
| Broker connection | Connect limit 3 seconds, reconnect growing from 2 to 30 seconds, keepalive 20 seconds | user decision 2026-11-29 |
| Behavior of `start`, `stop` | The process stays, only the pipeline | user decision 2026-11-29 |
| List of stored files carried in the status | `stored_files`, the latest 16 | user decision 2026-11-29 |
| MQTT broker | Eclipse Mosquitto 2.0.22 container | user decision 2026-11-29 |
| Sensor configuration keys (`sensor.*`). The value ranges are configuration too | The table above | user decision 2026-11-29 |
| `no` of the stored sensor CSV | Continues through the session | user decision 2026-11-29 |
| Ceiling of the control command queue | 10 | user decision 2026-11-29 |
| Worker threads, waiting connections and keep-alive time of the status server | 4, 10, 2 seconds | Experiment `docs/experiments` section 1. Keeping keep-alive is user decision 2026-11-29 |
| Limit for the trigger that releases the tick to wait for a channel | 8 ms | Experiment `docs/experiments` section 2 |
| Configuration key `capture.release_wait_ms` | Kept | user decision 2026-11-30 |
| The unused event loop class in `src/core` and libuv | The code and the library were removed and the course of events was left in `docs/experiments` section 28 | user decision 2026-12-27. Before that they were left as they were (user decision 2026-11-30) |
| Log file | Rotates 3 files of 5 MiB. No configuration key | user decision 2026-11-30 |
| Scope and keys of TLS | Both HTTP and MQTT. `tls.ca_file`, `--tls-cert`, `--tls-key`, `--tls-ca` of the server, 8883 of the broker | user decision 2026-11-30 |
| Scope of clang-tidy | Product code only | user decision 2026-11-30 |
| Copyright notice in the README | Not included | user decision 2026-11-30 |

## 10. Build

```bat
build_project_window.bat            REM configure, build, run the tests
build_project_window.bat rebuild    REM wipe build\ first
```

`build_project_window.bat` configures and builds under code page 65001 and puts the console back as it was when it finishes. The compiler writes the "include file" note text in the code page of the console, and Ninja learns which headers a source depends on only from that text. If the build runs under a code page different from the one at configure time, the text is not recognized, not a single header is recorded, and from then on a change that only edits a header is missed. This was verified with a project of two files (2026-12-27): `no work to do` appeared after a header edit only in the two cases where configure and build were crossed between 949 and 65001. The script places a marker file (`.configured_under_code_page_65001`) in the `build\` it configured, and a folder without the marker is recreated once. When `cmake --build build` is run directly without the script, it must be in a console of the same code page.

| Library | Version | Purpose | Status |
| --- | --- | --- | --- |
| spdlog | 1.16.0 | Logging (header only) | in use |
| nlohmann/json | 3.12.0 | JSON (header only) | in use |
| Catch2 | 3.11.0 | Unit tests. Built from source with the project, not included in the distribution | in use |
| x264 | stable b35605ac | H.264 encoding (specified by the assignment). Built by the `build_3rdparty` script | in use |
| FFmpeg | 8.0.1 | Demuxing and decoding of file and network video. The only encoder is libx264 (`FfmpegEncoder`), so it is built as GPL. Built by the `build_3rdparty` script | in use |
| OpenCV | 4.14.0 | Webcam (specified by the assignment). Only `core`, `imgproc`, `videoio`. Codecs and display features are left out. Built by the `build_3rdparty` script | in use |
| ccap | 1.7.4 | The second library that reads the webcam (`CcapCameraDevice`). Only camera reading is turned on (file playback, file writing, tools and tests are left out) and it is linked statically. The archive is extracted into the build folder and built with the project | in use |
| OpenSSL | 3.5.9 | TLS. On Windows `build_3rdparty_window.bat` builds it from the archive (Perl for Windows is required). On Linux the one of the system (`libssl-dev`) | in use |
| cpp-httplib | 0.67.0 | HTTP client and server (header only) | in use |
| libcurl | 8.23.0 | The second HTTP client (`CurlStatusSender`). Only HTTP and HTTPS are turned on, TLS is the OpenSSL above, linked statically. The archive is extracted into the build folder and built with the project | in use |
| SQLite | 3.54.1 | Status history of the status server. The two source files of the amalgamation are extracted into the build folder and included statically | in use |
| Eclipse Paho MQTT C | 1.3.16 | MQTT client. The archive is extracted into the build folder and built with the project | in use |

The status server is built without the video libraries. The CMake option `BUILD_COLLECTOR=OFF` leaves out the collector and the tests and keeps only `status_server`. There are three Docker images. One is the base that holds the build environment, one is the server built on top of it, and one is the collector (`docker/collector.Dockerfile`, added 2026-12-31), which builds x264, FFmpeg and OpenCV inside the image and is started through the compose profile `collector` with `config/collector.docker.example.json`. The collector image reads files, network streams and the sensor inputs; a webcam is not passed into the container. The version of the images is written in one place only, `docker/versions.env`. The Dockerfile of the server has no default for `VERSION`, so a build that omits the argument stops instead of picking up an old base. The server includes SQLite statically (the amalgamation 3.54.1 in `3rdparty/sqlite`, two source files). `/data` in the image is a folder the server user can write to, and `compose.yaml` attaches a volume so the history remains even when the container is recreated. The broker and the server are brought up and down together with `compose.yaml`. Docker is used entirely through commands.

```bat
build_docker_window.bat                                      REM base image, then the server image
docker compose --env-file docker/versions.env up -d         REM broker and server
docker compose --env-file docker/versions.env down
```

This image verified that the server builds with `-Wall -Wextra -Wpedantic -Werror` under GCC on Ubuntu 24.04. The time zone of the containers is fixed to `TZ: Asia/Seoul` in `compose.yaml` (user decision 2026-11-30). The image contains only the time zone data, and which time zone to use is decided when the containers are brought up.

## 11. Test Strategy

The unit tests cover what can run without a device. At present 452 of 456 tests and 54,673 assertions pass (Windows x64, `Release`, 2026-12-31). Under GCC 13.3 on Ubuntu 24.04, 452 of the same 456 tests and 54,982 assertions passed (Linux PC, 2026-12-31). The 4 tests that need a real broker are skipped when the environment variables are absent. The 2 plaintext ones use `MQTT_TEST_BROKER`, the 2 TLS ones use `MQTT_TEST_TLS_BROKER` and `MQTT_TEST_CA_FILE`.

| Target | What is verified |
| --- | --- |
| `BufferPool` | The requested size, a returned buffer is handed out again, a buffer someone holds is not handed out, a buffer is not taken back until the last owner lets go, the limit on idle buffers and the overflow count, limit 0, requests of a different size, a buffer that outlives the pool, the contents and the counts of 2,000 returns from another thread |
| Buffers of `FileVideoSource` | The next picture is read into the buffer of a released picture (verified by the counts of the pool), six held pictures keep their contents and addresses while later pictures are read, pictures can be read even after the source is closed and destroyed |
| Time a picture was received (section 4.1) | `FileVideoSource` and `WebcamVideoSource` stamp it between the times before and after the read, `ReadAheadVideoSource` and `JitterBufferVideoSource` pass the value on unchanged, `CapturePipeline` reports the age of the picture per channel (at least the age the source stated, a time ahead counts as 0, a source that does not stamp is not counted) |
| `BoundedQueue` | Accepts up to the ceiling, drops the oldest at the ceiling and the cumulative count, the reject policy, correction of ceiling 0 |
| `StageQueue` | Returns the displaced item, drains the remaining items after close, a consumer waiting on an empty queue wakes on close, no loss with 4 producers + 1 consumer, on overflow the whereabouts of every item agree with the counters |
| `LockFreeStageQueue` | Arrival order, returns the displaced item, the reject policy, correction of ceiling 0, node reuse, move-only items, release on destruction, on rejection and on displacement, drains the remaining items after close, close and a late item end a waiting consumer, the four cases of waiting for room, no loss and per-producer order with 4 producers + 1 consumer, on overflow every item goes to exactly one place, no duplicates with 3 consumers, closing during a push does not lose an accepted item, the end is not signaled while an item is being pushed, the counters agree with 32 producers |
| `makeStageQueue` | Creates the two implementations according to the configuration, passes on the overflow policy, an unknown value gives the `mutex` queue |
| `SyncVerifier` | Locked within 2 ms, exactly 2 ms is locked, 2 ms + 1 µs is rejected, a missing channel, a duplicated channel, a frame of another tick, cumulative statistics |
| `FrameClock` | Tick time, no error even after one hour at 30 fps, the boundary of the next tick calculation, the whole range of 20~30 fps |
| `SimulatedSensorSource` | Stays in range, reproduction with the same seed, rejects a wrong range |
| `CsvSensorSource` | Boundaries and failures of row parsing, a missing file, the header row, comments and broken rows, looped playback, stops on a file with no valid row |
| `StatusJson`, `ControlCommand`, `ServerUrl` | Output and rounding in the assignment's format, reading back what was written, rejection of a field with a wrong type or out of range, an untrustworthy channel list, an unknown command, a channel count and a port out of range |
| `SegmentWriter` | A new file at the keyframe after the boundary, splitting at the boundary with `plain_cut`, file names, two files in the same second, rejection of an empty packet. Failure injection (fake file): the failed file is closed at the end of the last whole packet and left in the index, drops until the next keyframe and resumes in a new file, waits for a keyframe under `plain_cut` too, a file whose first write failed is not left behind, retries at every keyframe while the open keeps failing, the case where the disk stays full, the count of rejected packets. Real file: stores again after the folder appears. Flushing to disk: once before closing at a boundary and at exit (not per packet), the remaining part of a failed file is flushed and a file being deleted is not flushed, closes and leaves it in the index even when the flush fails. Disk limit: the file being written is written to the end and the next file is not opened, no keyframe is requested, no file if at the limit from the start, asks only once per file, when one channel stops the other channels also stop at the next file, the case where the limit is reached after a write failure |
| `NativeSegmentFile` | The bytes in the order written, appending after shortening the length, replacement of a file of the same name, rejection of every call in the closed state, an empty buffer, flushes an open file to disk (an empty file, twice in a row) |
| `StatusBuilder` | fps after the previous status, `locked` in a period with rejections and in a period that recovered, 0.00 and false in a period with no sets, the case where the cumulative values started over |
| `StatusReporter` | One new status per period, one retry after a failure and its time, if the retry also fails nothing is sent until the next period, survives a sender that throws, a stop that does not wait for the period |
| `CurlStatusSender` (integration) | The sent status comes out of `GET /status`, a body containing a 0 byte and `Content-Type`, the reason of a 400, six responses other than 200 and a redirect that is not followed, a missing server, gives up within the limit on a server that does not answer in time, a 4 MiB response. TLS: a server that verifies, a different CA and a missing CA file, a certificate of another host, plaintext and TLS crossed |
| `HttpStatusSender` + `StatusServer` (integration) | A status sent over a real socket comes out of `GET /status`, 404 before anything is received, 400 for an unreadable status and the existing status is kept, an oversized body, a missing server, 200, 400 and 503 for commands and the published content |
| `AppConfig` | Defaults for missing keys, range rejection for each value, rejection of an unknown key and its name (a section that does not exist, a wrong key in each of the eight sections, a channel entry, a sensor range, a key that differs only in case), acceptance of a document that writes every known key |
| `MqttClient` | Rejection of a wrong configuration, retries and publish failure when there is no broker, a stop that does not wait out the reconnect wait. With a real broker: what was published arrives at the subscriber, an oversized message is not passed on |
| `reduceControl`, `ControlDispatcher` | The next state and the work to do for each action, rejection of a start while running, a change of the channel count, the same value and out of range, ending by itself and the end of the program, rejection of actions after the end. Dispatcher: the order of the work, a rejected action does not touch the target, the stopped state after a failed start and a failed restart, keeping the result of a stopped run |
| `CollectorController` (integration) | Reports the stopped state before start, restarts into a new session folder after a stop, a change of the channel count and rejection out of range, detection of a pipeline that ended by itself, a source that cannot be opened |
| `TickTrigger` | Four waiting threads are released at the same tick, none is released before the tick, 9 in 10 or more of the common ticks are within 2 ms, a thread that came late gets the next tick and not the tick that passed, a stop wakes the waiting threads, the number of late ticks is 0 before any tick is issued, counts the ticks at which not all threads had arrived |
| Changing the number of channels while running (section 4.22) | `ChannelPlan`: the new count from the boundary tick, rejects one earlier than a previous change, pushes to the earliest tick, forgets old changes, queried from several threads. `FrameSetAssembler`: completes and counts sets by the count of each tick. `TickTrigger`: waits for only three threads from the boundary, tells the thread of the removed channel to leave, admits a new thread from the boundary tick, does not change without a plan or after a stop, a change before the first tick. `EncoderGroup`: an empty slot and rejection of work for that channel, taking and handing out, taking again, a failure when handing out. `EncodeStage`: closes the encoder at the boundary set and sends a close marker, opens an encoder at the boundary set, a new encoder for a channel that came back, ends if the open fails, rejection of a set that contains a picture of a removed channel, an end where the boundary never came. `StoreStage`: closes only the file of that channel at the close marker, a new file for a channel that came back, rejects a marker of a channel that does not exist. `CapturePipeline`: removing, adding, two add failures, removing and adding again (`spin`, `sleep`), six rejection conditions, a change while starting, a stop while adding. `reduceControl`, `ControlDispatcher`: one piece of work even while running, rollback of a failed change and the range check. `CollectorController` (integration): one session folder even when changing to 4, 3, 4, a fourth channel that does not open |
| `SqliteStatusHistory`, history of `StatusServer` (integration) | Newest first, an empty history, remains after a restart, deletion of rows beyond the limit and the count, strings containing quotes and line breaks, a file that cannot be opened. Server: 503 from a server without history, every received status is recorded, a rejected status is not recorded, the boundaries of `limit` and 7 kinds of wrong values, 500 for write and read failures |
| Load on `StatusServer` (integration) | Receiving status while a command waits for the broker, a request waits and is then handled when all threads are busy, an immediate disconnect when the threads and the waiting slots are all full, the time an idle keep-alive client holds a thread. The experiments that set the values are run separately with the `[experiment]` tag |
| TLS (integration) | With a CA and certificates created inside the test: a status sent over HTTPS is stored, nothing is sent to a server with a certificate of another CA, nothing is sent to a server with a certificate of another host name, mixing plaintext and TLS fails, the server does not start with an unreadable certificate or a mismatched key |
| `EncodeStage` (standalone) | With a fake encoder and frames put in by hand: encoding of a set with close times and the packets per channel, no packets for a set with spread times and a set with a missing channel, a keyframe request goes to the encoder of that channel only once, a request for a channel that does not exist is ignored, an exception if the encoder does not open, a run that failed to start only empties the queue |
| `EncoderGroup` | With fake encoders: returns the packets of all channels after all have finished, four encoders are inside `encode()` at the same time (fake encoders that wait for each other), each encoder always runs on the same thread and on a thread other than the caller's, the order of pictures within a channel, a set with only some channels and an empty set, a failed encoder and an exception are a failure of that set and the rest are waited for to the end, nothing is encoded if a channel number is duplicated or out of range (P3), flush and close on the caller's thread only after stopping, a group with no encoders |
| How to wait for the tick (section 4.20) | All tests of `TickTrigger` with the two values `spin` and `sleep`: released once per tick, a thread that came late gets the next tick, wakes on stop, the counts. Waits for a late thread and releases together (`delayedTotal`). Under `sleep` the CPU time of a waiting thread is below half of that under `spin` (measured as thread CPU time). `CapturePipeline` stores sets with `sleep`. `AppConfig`: the two values and the default, rejection of other values |
| `StoreStage` (standalone) | With packets put in by hand: the files per channel and the number of lines of the index, rejection of a packet of a channel that does not exist and storing of the rest, only the channel whose write failed requests a keyframe, an exception if the output folder cannot be created, a run that failed to start writes nothing |
| `UnlockedFile` | The header line and one line per set (`tick,verdict,max_offset_us,stored_channels`), channels joined with `;`, a line with no stored channel, rejection when not opened or after close, a missing folder, a new list when opened again |
| Storing rejected sets (section 4.21) | `EncodeStage`: under `store` a set that exceeded 2 ms is encoded and the record is pushed before the packets, a set with a missing channel is encoded for the present channels only and noted in the record, for a channel missing at the first tick of an interval the first picture to arrive is a keyframe, no record under `drop`, a set containing a channel number that does not exist is not stored (P3), the counts of the verdict are unchanged. `StoreStage`: writes the record to `unlocked.csv` and does not count it as a packet, a file with only the header line even when there are no rejections, under `drop` there is no file and the record is ignored. `CapturePipeline`: makes rejections with one slow channel and verifies the number of stored packets and the number of lines of the list. `AppConfig`: the two values and the default, rejection of other values and of an unknown key |
| Write failure in `CapturePipeline` | While the write of one channel fails the other channels are all stored, that channel comes back in a new file at the requested keyframe (about 1 second in a run with neither an interval boundary nor a keyframe of the encoder), both files decode on their own, the sum of the per-channel failure counts equals the total. Capture and encoding run to the end even when no channel can write |
| Stop of `CapturePipeline` | A stop while the encoder is backed up: without a limit everything backed up is stored, once the limit passes the rest is dropped, the count is recorded and the run ends near the limit |
| `SensorFileWriter` | Format of the header row and the rows, two decimal places, a new file per interval, numbers that continue through the session, samples before the session starts, a folder that cannot be written. Failure injection (a file that rejects): counts the rejected row and leaves no half row, while rejections continue it reports a failure for each row and writes again, a file whose header row could not be written is deleted and opened again, during and after failing opens, the previous file remains even when the next interval cannot be written. Disk limit: the file being written is written to the end and no new file is opened, nothing is created if at the limit from the start |
| `DiskGuard` | Allows below the limit, refuses from the limit, keeps refusing even when the usage goes down and does not ask the disk again, limit 0 allows without asking, allows if the usage cannot be read, when there is no read function, limit 100 and an answer out of range, no allowance after stopping when four threads ask together. `readDiskUsagePercent`: the value of a real disk is 0~100, a missing folder gives no value |
| `SensorCollector` | Reads once per period, keeps the latest sample, records every sample, samples before the session folder exists, the last sample after the source ends, a wrong configuration and a source that cannot be opened |
| `WebcamVideoSource` | With a fake device: delivers at the size the device reported, a missing device and a number out of range, rejection of an unusable size, failure when the device stops or changes size, the count of repeated pictures (section 4.14: hands out the same picture and counts it, starts from 0 when opened again, a picture caught by the size check is not counted). With OpenCV: conversion from BGR to I420, opening a missing camera. With ccap: opening a missing camera. Turning a device number into the device file path of Linux (`linuxCameraPath`): 0 and 63, rejection of a number out of range. Tidying of row padding and of pictures that come bottom-up (`packBgrRows`): padding removal, flipping, rejection of a size and a length that do not match |
| `NetworkStreamVideoSource` (integration) | With HLS and MP4 served by an HTTP server on loopback: the address check, the failure of the first open of a missing stream and its time, reconnection after the stream ends, `retry` and the retry interval while the server is down, recovery after the server comes back |

The integration test of the whole executable is `tools/run_integration_test.sh`. It runs the collector for 15 seconds with 4 channels of sample video and a sample sensor CSV, then checks the exit code, that every set passed, the worst offset, the video files and the index per interval, the header row and the continuing numbers of the sensor files and the drops of the queues, and if ffprobe is present it decodes the stored video and compares it with the counts of the index. 17 checks pass (`docs/experiments/integration_test.txt`).
The thread sanitizer build (`-DPROJECT_SANITIZER=thread`) was run on the Linux PC only for the tests of the queues and the pipeline (2026-12-27). The 38 tests of `StageQueue`, `LockFreeStageQueue` and `makeStageQueue` were run three times and the 13 tests of `CapturePipeline` once, with no warnings. Because of the address randomization of the kernel it could not start as it was, so it was run with `setarch $(uname -m) -R`. The remaining tests and the `address` build have not been done yet.

## 12. Source Layout

```text
collection-system/
├── 3rdparty/                     # pinned third-party libraries
├── config/                       # example configuration
├── docker/                       # base and server images, broker configuration, image versions
├── docs/usage.md                 # build, run, stored files, measurements
├── docs/design.md                # this document
├── docs/openapi.yaml             # API of the status server
├── docs/images/                  # diagrams of the readme
├── docs/experiments/             # measurements the chosen values come from
├── src/
│   ├── app/                      # collector executable (assembly root), ControlDispatcher, CollectorController
│   ├── component/                # StatusBuilder
│   ├── config/                   # AppConfig
│   ├── core/                     # BoundedQueue, IComponent
│   ├── encoder/                  # IEncoder, X264Encoder, FfmpegEncoder
│   ├── model/                    # VideoFrame, DecodedPicture, SensorSample, ValueRange, SegmentCutMode, CaptureLimits, CollectorStatus
│   ├── network/                  # StatusReporter, IStatusSender and its senders, MqttClient
│   ├── pipeline/                 # CapturePipeline, CaptureStage, EncodeStage, EncoderGroup, StoreStage, StageContext, ChannelPlan, TickTrigger, IStageQueue, StageQueue, LockFreeStageQueue, FrameClock, FrameSetAssembler, SyncVerifier
│   ├── protocol/                 # StatusJson, ControlCommand
│   ├── sensor/                   # SensorCollector
│   ├── server/                   # status_server executable, StatusServer, StatusStore, IStatusHistory, IControlPublisher
│   ├── source/                   # IVideoSource and ISensorSource with their sources
│   ├── storage/                  # SegmentWriter, ISegmentFile, NativeSegmentFile, IndexFile, UnlockedFile, SensorFileWriter, DiskGuard
│   └── util/                     # Logger, TickWaiter, TimeText, ServerUrl, BufferPool
├── tests/                        # Catch2 tests and sample data
├── tools/                        # integration test, test video generator, convention check, layer check
├── build_3rdparty_window.bat     # x264, FFmpeg, OpenCV
├── build_project_window.bat      # configure, build, test
├── build_docker_window.bat       # base and server images
├── compose.yaml                  # broker and status server; the collector behind a profile
└── CMakeLists.txt
```

## Appendix A. Field Verification Items

| # | Item | How to verify |
| --- | --- | --- |
| A.1 | The units of the sensor values. The example in the assignment (24.5, 60.2, 0.03) does not state the units. The units in section 9 are an assumption | Confirmation by the assignment's author, or the specification of the actual sensor |
| A.2 | Whether 4 threads wake up within 2 ms on the same tick | Measure with a `Release` build on the target machine and record it in the table of section 3.7 |
| A.5 | Why a waiting capture thread on Windows fails to run within 10 ms after the trigger. The one case seen in the scheduler record waited 8.8 ms behind another capture thread of the same priority (stream decoding) at a moment when no core was idle (`docs/experiments` section 15). The jitter buffer moves the decoding out of the capture thread (section 4.13). A second record (2026-12-31, `docs/experiments` section 34.3, read with `xperf -a dumper`) shows the priorities: the ready thread waited 9.36 ms while its ideal core and four other cores ran threads of its own priority 15 and three cores ran load processes of priority 8 that were not preempted. What remains: the rule by which Windows chose not to preempt them (an interpretation is in section 34.3), and why `spin` with no idle core stays in the state of one missing channel per tick in one run and never enters it in another | A scheduler record of a run that is in that state |
| A.3 | The behavior when several webcams are used together. Opening one on Windows and two together on Linux was verified (`docs/experiments` sections 5, 8). RTSP was verified with four public streams (section 7) | Connect the devices and verify by hand |
| A.4 | A long run of the assignment's condition (4 channels, 1920x1080, 30 fps) on Linux. The build, the unit tests and the integration test passed on Ubuntu 24.04. On the machine that was checked (a laptop with 4 cores and 8 threads), on 2026-12-01 the synchronization held but the encoding did not keep up (`docs/experiments` section 8), and in the two 1 hour runs of 2026-12-13 ~ 14 it used 4.7 cores with no rejected sets and no dropped frames (section 24.4). The margin is small. On a desktop with 6 cores and 12 threads (i7-8700) the two 1 hour runs of 2026-12-26 also ended with no rejected sets and no dropped frames and used 5.8 cores (section 25.1) | Verified on the 6 core machine (2026-12-26). The margin of the 4 core machine is unchanged |
| A.6 | The behavior on the actual storage device of the collecting machine when the disk becomes full and when the disk usage limit is exceeded. It was verified on a memory disk of a Linux PC and on a 1 GB NTFS virtual disk on Windows (`docs/experiments` sections 32.4, 33) | The same two runs with the storage device of the target machine as the storage folder |

## Appendix B. Unimplemented Items

| Item | Status |
| --- | --- |
| Video input `IVideoSource` and the file implementation `FileVideoSource` (FFmpeg 8.0.1) | Implemented |
| The webcam implementation of the video input (`WebcamVideoSource`, OpenCV VideoCapture) | Implemented. Verified with one USB camera as one of the four channels (2026-12-01). The camera gives only 25 fps, so `capture.fps` must be set to 25 to have no rejected sets. Several cameras were not tested (A.3) |
| A webcam read through ccap (`CcapCameraDevice`, `capture.channels[].backend`) | Implemented. Tests and a 60 second run on Windows. On the camera at hand ccap gives only 15 pictures per second, so half of the sets are rejected at 30 fps (`docs/experiments` section 18). The reason was not established. On Linux the number N is opened as the path `/dev/videoN`. When ccap receives a number it converts it into the name of the camera and opens the first device file that has that name, but Linux creates one more device file per camera that gives no pictures and has the same name, so the open fails when that file is found first (on Ubuntu 24.04 with two cameras plugged in, numbers 0~3 all failed, 2026-12-14). After the fix it was verified by running the collector for 8 seconds each on the same machine: numbers 0 and 2 open, and 1, a device file that gives no pictures, and 5, which does not exist, end with `device_not_available` (2026-12-22). It was measured 100 times each with the two cameras (`docs/experiments` sections 24.5, 24.6). On a Linux machine with only one camera it was opened as number 0 and measured 100 times each (sections 25.5, 25.6). On Linux ccap opens the camera in the format it is currently set to. A C920 set to an uncompressed format gives only 5 pictures per second at 1920x1080. There is no code that requests a format from the camera (section 25.9) |
| The network implementation of the video input (`NetworkStreamVideoSource`, RTSP and HLS over HTTP) | Implemented. HLS has an automated test, and RTSP was verified by receiving four public streams as four channels (`docs/experiments` section 7). https is not accepted. FFmpeg was built without TLS |
| libx264 encoder `X264Encoder` (`IEncoder`) | Implemented |
| Lock-free stage queue (`LockFreeStageQueue`, `queue.backend`) | Implemented. The default remains the `mutex` queue (section 4.15). The unit tests passed on Windows and Linux |
| libx264 encoder through libavcodec (`FfmpegEncoder`, `encoder.backend`) | Implemented. Tests and a 60 second run on Windows (`docs/experiments` section 19). On Linux the encoder alone 100 times, and the collector for 30 seconds 100 times (sections 24.2, 24.3) |
| Capture, encode and store stage threads and the propagation of the end through `std::future` (`CapturePipeline`) | Implemented |
| Splitting of the video files by interval (`SegmentWriter`), index file (`IndexFile`) | Implemented |
| Sensor reading and storing in files by interval (`SensorCollector`, `SensorFileWriter`) | Implemented |
| Stopping the storing at the disk usage limit (`DiskGuard`, `storage.disk_usage_stop_percent`) | Implemented. Verified on a memory disk of a Linux PC with a run that exceeds the limit (`docs/experiments` section 33.2). On Windows it was verified with a 1 GB NTFS virtual disk (section 33.3) |
| The executable `collector` and the configuration file (`AppConfig`) | Implemented. The input is chosen among file, webcam and network by `type` in the configuration |
| HTTP status sending (`StatusBuilder`, `StatusReporter`, `HttpStatusSender`) | Implemented. `sensor_status` is null when there is no sensor value |
| HTTP status sending through libcurl (`CurlStatusSender`, `status.http_client`) | Implemented. Tests, a 45 second run and a 1 hour run on Windows (section 22). 100 repetitions and a 1 hour run on Linux (sections 24.1, 24.4) |
| MQTT status publishing and control (`MqttClient`, `MqttStatusSender`, `MqttControlPublisher`, `CollectorController`) | Implemented |
| Status server (`status_server`), OpenAPI specification (`docs/openapi.yaml`), Dockerfile (base, server) | Implemented. Without `--mqtt-broker`, `POST /control` returns 503 |
| Status history (`--db`, `GET /status/history`) | Implemented. Verified on Windows and in a container. Deletion (`DELETE /status/history`) and the query by time (`from`, `to`) were added on 2026-12-31 and verified with unit tests on Windows and on the Linux PC |
| compose (broker and server), Docker build script | Implemented. The target of the assignment's 3.6 is the server. The collector has an image as well (`build_docker_window.bat collector`, compose profile `collector`): verified on 2026-12-31 in Docker Desktop on Windows with four 1920x1080 files for 60 s, 1,795 sets, none rejected, `stop` and `start` through `POST /control`, exit code 0. Not verified on a Linux host |
| Changing the number of channels without restarting the process | Implemented. The pipeline does not stop either: only the fourth channel is added or removed (section 4.22) |
| Log file | Implemented. 3 files rotated by size (section 8) |
| Integration test script, README (the system design document), usage guide (`docs/usage.md`), class and sequence diagrams | Implemented |
| Linux build of the collector | Implemented. `build_project_linux.sh`. The build, the unit tests, the integration test and the Docker image build passed on Ubuntu 24.04 with GCC 13.3. The capture threads request real-time scheduling (the lowest priority of `SCHED_FIFO`), and without the privilege they leave a warning and run as they are. A V4L2 camera is read as Motion-JPEG when it is opened with `opencv` |
| Read-ahead of the file channels (`ReadAheadVideoSource`) | Implemented. It moves the decoding to a dedicated thread and hands the pictures over through a queue with a ceiling. The worst read time of a file channel went down from about 30 ms to 0.02 ms |
| Starting the ticks after the first frame is held, and continuing to read the live input while waiting | Implemented (section 4.12). Tested with a fake input: a slow first read, a slow open, `retry`, a failure of the first frame, a stop while waiting |
| Jitter buffer of the live input (`JitterBufferVideoSource`) | Implemented (section 4.13). Tested with a fake input: nothing is handed out before it is filled, a late frame is overwritten, it does not read when it is full, it fills again after it becomes empty, the passing on of a failure and of `retry`, closing and opening again. A 1 hour run with a webcam and three RTSP streams |
| The record of a missed tick (`tick missed`) | Implemented. It leaves the time since the previous frame for each interval. It distinguishes a long read from a late wake-up (section 4.11 and `docs/experiments` section 6) |
| TLS (HTTPS, MQTT over TLS) | Implemented. Server side authentication. Both HTTPS and MQTT were verified with automated tests and with actual runs. The TLS test of MQTT runs only when a TLS broker is up |
| clang-tidy | The findings in the product code were fixed. The findings in the test code (unnamed numbers, optional access after a check) were left (user decision 2026-11-30) |

## Appendix C. Principle Exceptions

| ID | Principle | Location | Reason | Mitigation | Approved by | Review when | Status |
| --- | --- | --- | --- | --- | --- | --- | --- |
| None | | | | | | | |

## Open Items

No decision is waiting for user confirmation. The first table holds the decisions that were confirmed after confirmation. The second table holds what was chosen during the implementation, and all of it was confirmed except A4, A7 and A11, which are remaining facts.

| # | Item | Confirmed |
| --- | --- | --- |
| 1 | The ceilings of the set queue and the packet queue, the preset | Confirmed as 8, 64 and `veryfast`. Five presets were measured (`docs/experiments` section 3.1) and none had dropped frames. With `medium` the packet queue filled to 56 of 64, but this was the packets held by the encoder coming out all at once at shutdown, and during the run it was 4 (`docs/experiments` section 20). It was fixed so that it waits for room at shutdown |
| 3 | The content sent in a retry | The latest status at the time of the retry (user confirmation 2026-11-30) |
| 6 | The 64 KiB limit of the request body of the server | The implemented value as it is (user confirmation 2026-11-30) |
| 7 | The 1024 byte limit of a received MQTT message | The implemented value as it is (user confirmation 2026-11-30) |
| 8 | The time to wait for the publish acknowledgment of the broker. It was set to 3 seconds, the same as the HTTP response limit | The implemented value as it is (user confirmation 2026-11-30) |
| 9 | The `--control-topic` argument of the server. It was added to the server as well when the topic of the collector was made changeable by configuration | The implemented value as it is (user confirmation 2026-11-30) |
| 10 | MQTT retry. Once after 10 seconds, only to the destination that failed. The retry decision of HTTP was applied to MQTT as well | The implemented value as it is (user confirmation 2026-11-30) |
| 4 | Accounts of the broker and the server | Not used (user confirmation 2026-11-29). Mutual authentication is not used either |
| 11 | The log wording and the period of the repeated picture (section 4.14) | The same way as the log of the jitter buffer: the cumulative count in a warning, at most once per second, the total at close (user decision 2026-12-13) |

The following was chosen during the implementation. The ten items other than A4, A7 and A11 were confirmed by the user as they are (user decision 2026-12-27). A4, A7 and A11 are not decisions but remaining facts. A14 was found in the test of 2026-12-28 and fixed on the same day (user decision 2026-12-28). A15 is what the implementation chose in the handling of the disk limit and of the failures of the sensor file, and the user confirmed it as it is (user decision 2026-12-29).

| # | Item | What was chosen | Section | Confirmed |
| --- | --- | --- | --- | --- |
| A1 | The interval of the keyframe requests of a channel whose write failed | Once right after the failure, then every 1 second | 4.16 | User decision 2026-12-27 |
| A2 | The formula that counts the limit of the picture buffer pool and the number in it (`PICTURES_IN_FLIGHT` 3) | A formula chosen by the implementation | 4.18 | User decision 2026-12-27 |
| A3 | The picture buffer of the camera path | The pool is not used. It was not measured | 4.18 | User decision 2026-12-27 |
| A4 | The case where the disk is actually full | Verified by filling a memory disk. The video path behaved as section 4.16 describes (`docs/experiments` section 32.4) | 4.16 | Verified 2026-12-28 |
| A5 | The key names `picture_age_us` and `worst_picture_age_us` of the statistics log | Names chosen by the implementation | 4.1 | User decision 2026-12-27 |
| A6 | The names of the `verdict` values of `unlocked.csv` (`offset_exceeded`, `incomplete_set`), the `;` that joins the channels, flushing to the disk when the interval is closed | Chosen by the implementation | 4.21 | User decision 2026-12-27 |
| A7 | The 1 missed tick and 1 rejected set that appear rarely on Windows | The cause was not looked for. It occurred in three of ten 15 second runs while other programs were using the cores. It did not occur in four 240 second runs and a 1 hour run with the other programs closed (`docs/experiments` sections 30.3, 31, 32.1, A.5 of Appendix A). With eight load processes it was reproduced at full size on 2026-12-31: `spin` lost 17,994 of 17,995 sets in one 10 minute run and none in another, `sleep` lost none; one scheduler record shows the ready thread waiting behind threads of its own priority (section 34) | 4.2 | Remaining fact |
| A8 | The number of changes that `ChannelPlan` remembers | 8 | 4.22 | User decision 2026-12-27 |
| A9 | The next change while a channel is being added | It is refused and recorded | 4.22 | User decision 2026-12-27 |
| A10 | The case of a stop before the adding fails | The failure is not carried over to the next start. The number of channels remains the requested value, and the next start opens with that number | 4.22 | User decision 2026-12-27 |
| A11 | Removing a channel whose input is being reopened | The pictures of the last one or two ticks may be missing. Those sets are rejected | 4.22 | Remaining fact |
| A12 | The status JSON when a channel is added | `channels` is the new number from the moment of the request, and the fields of the channel that is coming in are filled with empty values | 4.22 | User decision 2026-12-27 |
| A13 | The action name `channel_change_failed`, the log wording (`channel joined`, `channel left`, `reason=change_in_progress`) | Names chosen by the implementation | 4.10, 4.22 | User decision 2026-12-27 |
| A14 | The sensor file when the disk is full | Fixed. Each row is written without a buffer and its result is checked in that call. A row that could not be written is cut off and counted as a failure. In the recheck under the same condition 753 rows were read, 611 rows were written and 141 rows were counted as failures, and the file also had 611 rows (`docs/experiments` section 33.1) | 4.16 | User decision 2026-12-28 |
| A15 | What the implementation chose in the handling of the disk limit and of the failures of the sensor file | The formula of the usage (the fraction is truncated), not blocking the storing when the usage cannot be read, the sensor file following the same limit, counting the packets and rows dropped by the limit together in `write_failures`, the log wording (`storing stopped reason=disk_usage`, `sensor storing stopped`, `sensor storing resumed`), not calling `sync` on the sensor file at close | 4.16, 4.23 | The implemented value as it is (user decision 2026-12-29) |
