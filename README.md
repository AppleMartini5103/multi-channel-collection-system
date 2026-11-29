# 다채널 비디오·센서 데이터 수집 시스템

GMSL 카메라 여러 대와 센서에서 데이터를 모으는 수집 시스템을, 하드웨어 없이 시뮬레이션 입력으로 구현한 것이다. C++17 로 썼고 Windows 에서 빌드하고 측정했다.

| 하는 일 | 내용 |
| --- | --- |
| 비디오 캡처 | 3 ~ 4 채널, 20 ~ 30 fps. 입력은 파일 (MP4, AVI), 웹캠, 네트워크 스트림 (RTSP, HLS) |
| 프레임 동기화 | 모든 채널이 신호 하나에 함께 타임스탬프를 찍는다. 채널 간 차이가 2 ms 이내인 묶음만 인코딩한다 |
| 인코딩 | libx264 로 H.264 스트림 (`.h264`) |
| 분리 저장 | 영상과 센서 데이터 모두 설정한 간격 (기본 3 분) 마다 새 파일 |
| 센서 수집 | 온도, 습도, 가속도. CSV 파일 재생 또는 `std::mt19937` 난수 |
| 상태 전송 | 20 초마다 HTTP POST 와 MQTT 로 상태 JSON |
| 제어 | MQTT `video/control` 로 start, stop, 채널 수 변경 |
| 상태 서버 | `POST /status`, `GET /status`, `POST /control`. OpenAPI 명세와 Dockerfile 포함 |

설계의 이유와 측정은 [docs/design.md](docs/design.md), API 는 [docs/openapi.yaml](docs/openapi.yaml), 값을 정한 실험은 [docs/experiments/README.md](docs/experiments/README.md) 에 있다.

## 1. 구성

프로그램은 셋이다.

```text
 collector  ------ HTTP POST /status ------>  status_server  <---- GET /status, POST /control ---- operator
     ^  |                                           |
     |  +---- MQTT video/status ---->  broker  <----+---- MQTT video/control
     +------- MQTT video/control <---  (Mosquitto)
```

| 프로그램 | 역할 | 실행 |
| --- | --- | --- |
| `collector` | 수집 시스템 본체 | 이 PC 에서 직접 |
| `status_server` | 상태를 받아 보관하고 명령을 전달하는 서버 | Docker 컨테이너 또는 직접 |
| MQTT 브로커 | 메시지 중계. Eclipse Mosquitto 2.0.22 | Docker 컨테이너 |

## 2. 빌드

### 2.1 필요한 것 (Windows 11 x64)

| 도구 | 용도 |
| --- | --- |
| Visual Studio 2022 Build Tools, C++ 워크로드 | 컴파일러. CMake 와 Ninja 가 함께 들어 있다 |
| MSYS2 (`C:\msys64`) 와 `pacman -S --needed make nasm diffutils pkgconf` | x264 와 FFmpeg 의 빌드 |
| Docker Desktop | 상태 서버와 브로커. 수집기만 돌릴 때는 필요 없다 |
| ffmpeg 명령 | 1080p 시험 영상을 만들 때만. 저장소의 작은 샘플로 돌릴 때는 필요 없다 |

외부 라이브러리는 전부 `3rdparty/` 에 버전을 고정해 넣어 두었다. 빌드 중에 내려받는 것은 없다.

### 2.2 빌드 순서

x264, FFmpeg, OpenCV 를 먼저 빌드한다. 한 번만 하면 되고 10 분쯤 걸린다.

```bat
build_3rdparty_window.bat
```

그다음 프로젝트를 빌드한다. 구성, 빌드, 단위 시험까지 한 번에 한다.

```bat
build_project_window.bat
```

결과물은 `build\collector.exe`, `build\status_server.exe`, `build\collector_tests.exe` 다.

상태 서버와 브로커의 이미지를 만든다.

```bat
build_docker_window.bat
```

Linux 용 스크립트 (`3rdparty/build_3rdparty.sh`, `build_docker_linux.sh`) 도 있다. 상태 서버는 Ubuntu 24.04 컨테이너의 GCC 에서 빌드되는 것을 확인했다. 수집기의 Linux 빌드는 아직 확인하지 않았다.

## 3. 실행

### 3.1 가장 짧은 실행: 통합 시험

저장소의 샘플 영상과 샘플 센서 CSV 로 수집기를 15 초 돌리고 결과를 검사한다. Git Bash 또는 Linux 셸에서 실행한다.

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

전체 출력은 [docs/experiments/integration_test.txt](docs/experiments/integration_test.txt) 에 있다.

### 3.2 과제 조건으로 실행 (4 채널, 1920x1080, 30 fps)

시험 영상을 만든다. 채널마다 60 초짜리 파일 하나이고 수집기가 반복 재생한다.

```bash
bash tools/make_test_video.sh 4 60 30 output/testvideo
```

브로커와 서버를 띄운다.

```bat
docker compose --env-file docker/versions.env up -d
```

수집기를 실행한다. `--duration` 을 빼면 Ctrl+C 를 누를 때까지 돈다.

```bat
build\collector.exe --config config\collector.example.json --duration 200
```

끝낼 때는 이렇게 한다.

```bat
docker compose --env-file docker/versions.env down
```

서버와 브로커 없이 수집만 하려면 설정의 `status.server_url` 과 `mqtt.broker_url` 을 빈 문자열로 둔다.

### 3.3 저장되는 것

```text
output/
└── collector01_20261129_215346/            one folder per start: {collector_id}_{YYYYMMDD_HHMMSS}
    ├── ch0_20261129_215346.h264            channel 0, first interval
    ├── ch0_20261129_215646.h264            channel 0, second interval (3 minutes later)
    ├── ch1_20261129_215346.h264
    ├── ...
    ├── sensor_20261129_215346.csv          sensor readings, same intervals
    ├── sensor_20261129_215646.csv
    └── index.csv                           one row per closed video file
```

센서 파일의 모양이다. `no` 는 파일이 바뀌어도 이어진다.

```text
no,time,temperature,humidity,acceleration
1,2026-11-29 21:53:46.828,84.88,23.61,-4.05
2,2026-11-29 21:53:46.927,8.49,66.97,17.07
```

`index.csv` 는 파일마다 구간, 채널, 첫 눈금과 끝 눈금, 패킷 수, 크기, 키프레임으로 시작하는지를 적는다. 영상 파일은 각각 키프레임에서 시작하므로 따로 재생할 수 있다.

### 3.4 상태 조회와 제어

```bash
curl http://127.0.0.1:8080/status
```

```json
{"collector_id":"collector01","timestamp":"2026-11-29 21:57:06.729","received_at":"2026-11-29 12:57:06.731",
 "state":"running","target_fps":30,
 "channel_status":[{"id":0,"fps":30.0,"queue_length":0},{"id":1,"fps":30.0,"queue_length":0},
                   {"id":2,"fps":30.0,"queue_length":0},{"id":3,"fps":30.0,"queue_length":0}],
 "sync_status":{"max_offset_ms":0.41,"locked":true},
 "sensor_status":{"temperature":24.51,"humidity":60.2,"acceleration":0.03},
 "stored_files":["collector01_20261129_215346/ch0_20261129_215346.h264","..."],
 "rejected_sets":0,"dropped_frames":0,"dropped_packets":0}
```

```bash
curl -X POST -d '{"command":"stop"}' http://127.0.0.1:8080/control
curl -X POST -d '{"command":"set_channels","count":3}' http://127.0.0.1:8080/control
curl -X POST -d '{"command":"start"}' http://127.0.0.1:8080/control
```

| 명령 | 수집기의 동작 |
| --- | --- |
| `stop` | 캡처를 멈추고 큐에 남은 것을 저장한 뒤 기다린다. 프로그램은 끝나지 않고 `state` 가 `stopped` 가 된다 |
| `start` | 새 세션 폴더에 다시 수집한다 |
| `set_channels` | 설정 파일의 앞에서부터 N 개 채널로 다시 시작한다. N 은 3 또는 4 |

서버의 응답은 200 (브로커가 받음), 400 (형식 오류), 503 (브로커에 닿지 않음) 이다. 컨테이너에는 시간대 설정이 없어 `received_at` 은 UTC 로 나온다.

## 4. 시뮬레이션 입력

채널마다 입력 종류를 고른다. 설정 파일의 `capture.channels[]` 다.

| `type` | `path` | 구현 | 확인한 범위 |
| --- | --- | --- | --- |
| `file` | 파일 경로 | `FileVideoSource`. FFmpeg 로 MP4, AVI | 단위 시험과 과제 조건의 실행 |
| `webcam` | 장치 번호 0 ~ 63 | `WebcamVideoSource`. OpenCV `VideoCapture` | 가짜 장치로 한 단위 시험과 색 변환 시험. 실제 카메라로는 돌려 보지 않았다 |
| `network` | `rtsp://...` 또는 `http://...` | `NetworkStreamVideoSource`. FFmpeg | HTTP 위의 HLS 로 시험. RTSP 는 스트림 서버가 없어 돌려 보지 않았다. `https` 는 받지 않는다 |

센서는 `sensor.type` 으로 고른다.

| `type` | 구현 | 내용 |
| --- | --- | --- |
| `simulated` | `SimulatedSensorSource` | `std::mt19937`. 같은 `seed` 는 같은 값. 범위는 `sensor.temperature` 등의 `min`, `max` |
| `csv` | `CsvSensorSource` | `no,time,temperature,humidity,acceleration`. `time` 은 읽기만 하고 재생은 `period_ms` 를 따른다. 샘플은 `tests/data/sensor/sample_sensor_10s.csv` |

입력은 인터페이스 (`IVideoSource`, `ISensorSource`) 뒤에 있다. 실제 GMSL 캡처 장치를 붙일 때는 구현 클래스 하나를 더하고 조립하는 곳 (`CollectorController`) 에서 고르면 된다.

## 5. 동기화

### 5.1 방식

1. 모든 채널이 하나의 눈금 (`FrameClock`, 1 / fps) 을 쓴다.
2. 신호 스레드 하나 (`TickTrigger`) 가 눈금 시각에 모든 캡처 스레드를 한꺼번에 푼다. 캡처 스레드는 풀리는 즉시 `std::chrono::steady_clock` 으로 타임스탬프를 찍는다. 실제 장비에서 프레임 동기 신호 하나가 모든 카메라를 함께 촬영시키는 것과 같은 구조다.
3. 눈금 시각에 준비되지 않은 채널이 있으면 8 ms 까지 기다렸다가 함께 푼다. 모두 같이 늦으므로 묶음의 동기는 유지된다.
4. 인코딩 스레드가 같은 눈금의 프레임을 묶고 `SyncVerifier` 가 검사한다. 가장 늦은 타임스탬프와 가장 이른 타임스탬프의 차이가 2 ms 이내이고 모든 채널이 있을 때만 통과다.
5. 통과한 묶음만 인코딩한다. 탈락한 묶음은 저장하지 않고 수를 센다. 저장된 데이터는 항상 2 ms 이내다.

### 5.2 확인하는 방법

| 방법 | 어디서 |
| --- | --- |
| 통합 시험 스크립트 | `bash tools/run_integration_test.sh`. 모든 묶음이 통과했는지와 최악 차이를 검사한다 |
| 로그 | 20 초마다, 그리고 끝날 때 한 줄. 상태가 바뀔 때마다 한 줄 |
| 상태 API | `GET /status` 의 `sync_status.max_offset_ms`, `sync_status.locked`, `rejected_sets` |
| 단위 시험 | `SyncVerifier` (2 ms 경계, 채널 누락, 중복), `TickTrigger`, `FrameSetAssembler`, `CapturePipeline` |

로그의 모양이다.

```text
[I][23:47:42.103][21976] [app    ][STAT] sync verified=8993 locked=8993 rejected=0 last_offset_us=0 worst_offset_us=627 last_locked=true
[I][23:47:42.103][21976] [app    ][STAT] trigger delayed_ticks=43 unwaited_ticks=3
[W][21:54:12.009][8772] [sync   ][STAT] sync lost tick=752 frames=4 offset_us=2352
[I][21:54:12.037][8772] [sync   ][STAT] sync locked tick=753 offset_us=0
```

| 값 | 뜻 |
| --- | --- |
| `verified`, `locked`, `rejected` | 검사한 묶음, 통과한 묶음, 탈락한 묶음 |
| `worst_offset_us` | 시작 이후 채널 간 차이의 최악값 |
| `delayed_ticks` | 준비되지 않은 채널을 기다리느라 늦게 푼 눈금 수 |
| `unwaited_ticks` | 한도까지 기다려도 오지 않아 그 채널을 빼고 푼 눈금 수 |
| `skipped_ticks` (채널별) | 그 채널이 프레임을 만들지 못한 눈금 수 |

### 5.3 측정한 결과

조건은 4 채널, 1920x1080, 30 fps, preset `veryfast`, 센서 100 ms 주기다. 장비는 Windows 11, Ryzen 7 7800X3D (8 코어), `Release` 빌드다.

| 실행 | 묶음 | 통과 | 탈락 | 최악 차이 |
| --- | --- | --- | --- | --- |
| 300 초, 대기 한도 8 ms | 8,993 | 8,993 | 0 | 0.627 ms |
| 300 초, 대기 한도 2 ms | 8,996 | 8,993 | 3 | 0.224 ms |

처음 구조는 채널마다 자기 타이머로 깨어났고, 같은 조건에서 215 초에 4 묶음이 탈락했으며 최악 차이는 5.198 ms 였다. 원인을 채널별 측정으로 가려 지금의 구조로 바꾼 과정은 [docs/experiments/README.md](docs/experiments/README.md) 2 절과 [docs/design.md](docs/design.md) 4.11 절에 있다.

한계도 적는다. 8 ms 실행에서 시스템 전체가 약 115 ms 멈춘 일이 한 번 있었고, 그동안의 눈금 3 개에는 프레임이 만들어지지 않았다. 탈락은 아니지만 9,000 개 중 3 개가 비었다. 이것은 `unwaited_ticks` 로 기록된다.

## 6. CPU 와 메모리

5.3 절의 300 초 실행에서 함께 잰 값이다.

| 항목 | 값 |
| --- | --- |
| 조건 | 4 채널, 1920x1080, 30 fps, libx264 preset `veryfast`, 센서 포함 |
| 평균 CPU | 2.44 코어. 8 코어의 약 30 % |
| 최대 메모리 | 1,873 MB |
| 큐에서 버린 프레임과 패킷 | 0 |
| 프레임 큐의 최대 적재 | 4. 묶음 하나 |

CPU 는 프로세스의 누적 CPU 시간을 실행 시간으로 나눈 값이고, 메모리는 0.5 초마다 본 최대 작업 집합이다. 실행 로그는 `docs/experiments/run_spin_wait8_300s.txt` 다. preset 을 바꿔 가며 비교하는 측정은 하지 않았다.

## 7. 설정

파일 하나 (JSON) 다. 예시는 [config/collector.example.json](config/collector.example.json) 이고, 모든 키의 기본값과 허용 범위는 [docs/design.md](docs/design.md) 9 절의 표에 있다. 범위를 벗어난 값은 이유와 함께 거절하고 시작하지 않는다.

| 구역 | 주요 키 |
| --- | --- |
| `capture` | `fps` (20 ~ 30), `channels[]` (3 ~ 4 개), `decoder_threads`, `release_wait_ms` |
| `encoder` | `preset`, `zerolatency`, `threads` |
| `storage` | `output_dir`, `segment_seconds` (기본 180), `cut_mode` |
| `queue` | `frame_sets`, `packets` |
| `status` | `server_url`, `period_s` (20 ~ 30), 제한 시간, `retry_delay_s` |
| `mqtt` | `broker_url`, `client_id`, `status_topic`, `control_topic` |
| `sensor` | `type`, `path`, `loop`, `period_ms`, `seed`, 값 범위 |
| `shutdown` | `drain_limit_ms`. 정지할 때 남은 것을 저장하는 데 허용할 시간 |

## 8. 장애에 대한 동작

| 상황 | 동작 | 확인 |
| --- | --- | --- |
| 상태 서버가 죽음 | 수집은 계속된다. 전송 실패를 기록하고 10 초 뒤 한 번 재시도한 뒤 정상 주기로 돌아간다 | 실제 실행 |
| 브로커가 죽음 | 수집은 계속된다. 2, 4, 8, 16 초로 늘리며 (최대 30 초) 다시 연결하고 구독을 다시 건다 | 215 초 실행 중 35 초 동안 브로커를 내림 |
| 네트워크 스트림이 끊김 | 2 초 뒤 재접속한다. 그동안 그 채널이 빠진 묶음은 탈락한다 | HLS 시험 |
| 인코더가 캡처를 못 따라감 | 큐가 차면 가장 오래된 것을 버리고 수를 상태에 싣는다 | 단위 시험 |
| 정지 요청 | 큐에 남은 것을 저장하고 끝난다. 30 초가 지나면 남은 것을 버리고 그 수를 기록한다 | 단위 시험 |
| 서버에 요청이 몰림 | 스레드 4 개, 대기 10 개. 넘는 연결은 즉시 닫는다 | 부하 시험과 실험 |
| 읽을 수 없는 상태나 명령 | 400 으로 거절하고 이유를 기록한다 | 단위 시험 |

서버의 스레드 수, 대기 자리, keep-alive 시간은 실험으로 정했다. 요약하면 이렇다. 수집기는 응답을 3 초 기다리므로 keep-alive 가 5 초면 스레드가 모두 잡혔을 때 상태 전송이 실패하고, 2 초면 기다렸다가 성공한다. 표는 [docs/experiments/README.md](docs/experiments/README.md) 1 절에 있다.

## 9. 시험

```bat
build\collector_tests.exe
```

단위 시험과 통합 시험 171 개, 단언 8,912 개가 통과한다 (Windows x64, `Release`). 실제 브로커가 필요한 2 개는 환경 변수 `MQTT_TEST_BROKER=tcp://127.0.0.1:1883` 이 없으면 건너뛴다.

| 종류 | 대상 |
| --- | --- |
| 단위 | 큐, 눈금, 동기 판정, 묶음 조립, 설정, 상태 JSON, 제어 명령, 주소 검사, 센서 입력, 파일 기록 |
| 통합 (프로세스 안) | 캡처에서 저장까지의 파이프라인, 정지와 재시작, 실제 소켓의 HTTP 전송과 서버, 서버의 부하, HLS 스트림 |
| 통합 (실행 파일) | `tools/run_integration_test.sh` |
| 실험 | `build\collector_tests.exe "[experiment]"`. 서버의 값을 정한 측정. 10 분쯤 걸린다 |

## 10. 확인하지 못한 것

| 항목 | 상태 |
| --- | --- |
| 실제 웹캠 | 장치가 없어 돌려 보지 않았다 |
| RTSP 스트림 | 스트림 서버가 없어 돌려 보지 않았다. HLS 만 시험했다 |
| 수집기의 Linux 빌드 | 하지 않았다. 서버만 Linux 컨테이너에서 빌드했다 |
| TLS | 넣지 않았다. HTTP 와 MQTT 모두 평문이고 계정도 없다. 닫힌 시험망을 전제로 한다 |
| 5 분보다 긴 실행 | 동기 측정은 300 초가 가장 길다 |
| preset 별 비교 | `veryfast` 만 쟀다 |
| 센서 값의 단위 | 과제가 밝히지 않아 온도 °C, 습도 %RH, 가속도 m/s² 로 가정했다 |

## 11. 폴더

```text
3rdparty/        pinned third-party libraries (archives or sources)
config/          example configuration
docker/          Dockerfiles, broker configuration, image versions
docs/            design document, OpenAPI specification, experiments
src/             app, server, pipeline, source, encoder, storage, sensor, network, protocol, config, model, core, util
tests/           Catch2 tests and sample data (video, HLS, sensor CSV)
tools/           integration test, test video generator, convention check
```

## 12. 외부 라이브러리

| 라이브러리 | 버전 | 용도 | 라이선스 |
| --- | --- | --- | --- |
| x264 | stable b35605ac | H.264 인코딩 | GPL-2.0 이상 |
| FFmpeg | 8.0.1 | 파일과 스트림의 디먹싱, 디코딩. 인코더와 GPL 부분은 뺐다 | LGPL-2.1 이상 |
| OpenCV | 4.14.0 | 웹캠. `core`, `imgproc`, `videoio` 만 | Apache-2.0 |
| Eclipse Paho MQTT C | 1.3.16 | MQTT 클라이언트 | EPL-2.0 또는 EDL-1.0 |
| cpp-httplib | 0.67.0 | HTTP 클라이언트와 서버 | MIT |
| nlohmann/json | 3.12.0 | JSON | MIT |
| spdlog | 1.16.0 | 로그 | MIT |
| Catch2 | 3.11.0 | 시험 | BSL-1.0 |
| libuv | 1.51.0 | `src/core` 의 이벤트 루프 클래스. 실행 파일은 쓰지 않는다 | MIT |

`3rdparty/openssl` 의 OpenSSL 3.5.9 압축 파일은 TLS 를 넣을 때 쓰려고 둔 것이고 지금은 빌드하지 않는다.

x264 를 정적으로 링크하므로 `collector` 실행 파일은 GPL 의 조건을 따른다.
