# 다채널 비디오·센서 데이터 수집 시스템 설계 문서

> 상태: 구현을 마친 시점의 문서 (2026-11-30). 확인하지 못한 것은 Appendix B, 구현 여부는 Appendix C 에 적는다.
> 이 문서 끝의 "미결 항목" 에는 사용자 확인을 기다리는 결정을 적는다. 지금은 남은 것이 없다.
> 구조를 한 번에 읽는 문서는 저장소 루트의 `README.md` (영문 시스템 설계 문서) 다. 이 문서는 결정마다의 명세 표와 잰 값을 모두 담은 기록이다. 빌드와 실행 방법은 `docs/usage.md` 에 있다.

## 1. Introduction

### 1.1 목적

GMSL 인터페이스 기반 다채널 비디오·센서 데이터 수집 시스템을 하드웨어 없이 시뮬레이션 모드로 구현한다.
영상 3~4 채널을 같은 순간에 캡처하고, 채널 간 타임스탬프 차이를 검증한 뒤 H.264 로 인코딩해 일정 간격마다 새 파일로 저장한다.
센서 값을 주기적으로 기록하고, 상태를 서버에 보고하며, 서버를 거친 제어 명령을 받는다.

### 1.2 범위

| 디렉터리 | 내용 |
| --- | --- |
| `src/` | 수집 시스템 (이 문서의 주제) |
| `src/server/` | 상태 집계와 제어 명령을 맡는 REST 서버 |
| `tests/` | 단위 시험 |
| `tools/` | 통합 시험 스크립트 `run_integration_test.sh`, 시험용 영상 생성 스크립트 `make_test_video.sh`, 입력 크기별 단계 측정 스크립트 `step_channels.sh`, 시험용 인증서 생성 스크립트 `make_test_certs.sh` |
| `3rdparty/` | 버전을 고정해 커밋한 외부 라이브러리 |
| `docs/` | 사용 안내 (`usage.md`), 설계 문서, OpenAPI 스펙, 실험 기록 |

### 1.3 용어

| 용어 | 뜻 |
| --- | --- |
| 채널 | 영상 입력 하나. 3 개 이상 4 개 이하 |
| 캡처 눈금(tick) | 모든 채널이 프레임을 만드는 공통 시점. n 번째 눈금은 `기준 시각 + n / fps` |
| 프레임 묶음(frame set) | 한 눈금에서 각 채널이 만든 프레임의 모음 |
| 잠김(locked) | 프레임 묶음의 가장 늦은 타임스탬프와 가장 이른 타임스탬프의 차이가 2 ms 이하인 상태 |
| 루프 스레드 | 수집기의 주 스레드. 명령 큐를 돌며 파이프라인을 세우고 내리는 결정을 하는 유일한 스레드 |
| 단계 스레드 | 캡처, 인코딩, 저장을 맡는 전용 스레드 |

### 1.4 개발 환경

| 항목 | 값 |
| --- | --- |
| 언어 | C++17 |
| 빌드 | CMake 3.16 이상 + Ninja, `Release` |
| 경고 정책 | MSVC `/W4 /WX /utf-8`, GCC 와 Clang `-Wall -Wextra -Wpedantic -Werror` |
| 확인된 환경 | Windows 11 x64, Visual Studio 2022 Build Tools (MSVC 14.44) |
| 확인된 환경 (Linux) | Ubuntu 24.04 x64, GCC 13.3. 수집기와 서버를 빌드했고 단위 시험과 통합 시험이 통과했다. 긴 실행의 결과는 B.4 에 있다 |

## 2. System Context

### 2.1 문맥도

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

### 2.2 외부 인터페이스

| Peer | Direction | Address | Protocol | Rate |
| --- | --- | --- | --- | --- |
| 상태 서버 | 우리가 접속 | `status.server_url` | HTTP POST `/status`, JSON | 기본 20 초. 설정 범위는 20 초 이상 30 초 이하 (과제 3.4, 3.6) |
| MQTT 브로커 | 우리가 접속 | `mqtt.broker_url` | MQTT 3.1.1, QoS 1. `video/status` 발행, `video/control` 구독 (과제 3.5). 토픽은 설정으로 바꿀 수 있다 | 상태는 HTTP 와 같은 주기에 같은 내용, 명령은 이벤트 |
| 영상 파일 | 우리가 읽음 | 파일 경로 | MP4, AVI (과제 3.1) | 공통 fps |
| 웹캠 | 우리가 읽음 | 장치 번호 | OpenCV VideoCapture (과제 3.1). 채널의 `backend` 가 `ccap` 이면 ccap | 공통 fps |
| 네트워크 스트림 | 우리가 접속 | URL | RTSP, HLS (과제 3.1) | 공통 fps |
| 센서 | 우리가 읽음 | 파일 경로 또는 없음 | CSV 또는 `std::mt19937` 난수 (과제 3.1) | `sensor.period_ms`. 기본 100 ms |

## 3. Architecture

### 3.1 설계 원칙

| Principle | Statement | 이 시스템에서의 뜻 |
| --- | --- | --- |
| P1. 하나의 루프 | 컴포넌트 코드는 루프 스레드에서만 실행한다 | 파이프라인을 세우고 내리는 결정은 주 스레드 하나가 한다. 다른 스레드의 요청은 명령 큐로만 들어온다. 순수 로직 (`src/component`) 에는 스레드도 락도 없다 |
| P2. 블로킹은 밖으로 | 블로킹 호출은 전용 스레드에서만 한다 | 영상 읽기, 인코딩, 파일 쓰기, HTTP, MQTT 는 각자의 스레드에서 한다. 서버가 끊겨도 수집은 계속된다 |
| P3. 경계 검사 | 외부에서 온 길이와 인덱스는 믿지 않는다 | CSV 행, 제어 메시지, 설정 값은 길이와 범위를 검사한 뒤에 쓴다 |
| P4. 조용히 실패하지 않기 | 실패에는 응답하고, 버림은 기록한다 | 버린 프레임 묶음은 건별로 남기고 누적 수를 상태에 싣는다 |
| P5. 유한한 자원 | 모든 큐에는 상한이 있다 | 단계 사이의 큐는 상한에서 가장 오래된 것을 버린다 |

### 3.2 계층

위에서 아래로만 의존한다.

| 계층 | 디렉터리 | 내용 |
| --- | --- | --- |
| app | `src/app` | 수집기의 조립 루트 `main`, 제어 경로의 `ControlDispatcher` 와 `reduceControl`, 파이프라인을 세우고 내리는 `CollectorController` |
| server | `src/server` | 상태 서버의 조립 루트 `main`, `StatusServer`, `StatusStore`, `IStatusHistory` 와 SQLite 구현, `IControlPublisher` 와 MQTT 구현 |
| component | `src/component` | 스레드도 락도 없는 순수 로직. `StatusBuilder` |
| sensor | `src/sensor` | 센서를 주기마다 읽는 스레드 `SensorCollector` |
| pipeline | `src/pipeline` | 캡처, 인코딩, 저장 단계와 그 사이의 큐, 공통 눈금, 동기 판정 |
| source | `src/source` | `IVideoSource`, `ISensorSource` 와 구현 |
| encoder, storage | `src/encoder`, `src/storage` | `IEncoder` 와 두 구현 (x264 를 직접 부르는 것, libavcodec 을 거쳐 부르는 것), 간격별 파일 기록 |
| network | `src/network` | HTTP 전송, MQTT 클라이언트, 상태 전송 스레드 |
| protocol | `src/protocol` | 상태 JSON 과 제어 JSON 의 직렬화와 검사. 수집기와 서버가 함께 쓴다 |
| config | `src/config` | 설정 파서와 타입 있는 설정 구조체 |
| model | `src/model` | 값 타입. 프레임, 프레임 묶음, 해독된 그림, 센서 값과 그 범위, 분할 방식, 상태, 한계 상수 |
| core, util | `src/core`, `src/util` | 상한 있는 큐, 로거, 시각 문자열, 눈금 대기, 주소 검사 (`ServerUrl`) |

조립은 두 곳에서만 한다. 수집기의 `src/app/main.cpp` 와 서버의 `src/server/main.cpp` 다. 다른 계층은 인터페이스로만 서로를 안다.

의존의 방향은 `tools/check_layers.sh` 가 검사한다. `src` 의 모든 `#include` 를 읽어, 표의 아래 계층이 위 계층을 포함하면 실패한다. 같은 행의 계층끼리는 허용하고, 두 조립 루트 (`app`, `server`) 는 서로를 포함할 수 없다. 방향을 한쪽으로만 두는 이유는 둘이다. 의존 그래프에 순환이 없어야 계층 하나를 따로 빌드하고 시험할 수 있고 (비순환 의존 원칙), 자주 바뀌는 구현 계층이 덜 바뀌는 값 타입과 설정에 기대야 변경이 아래로 번지지 않는다 (안정된 쪽으로 의존). 2026-12-27 에 이 검사로 거꾸로 된 의존 넷을 찾아 고쳤다: 설정이 `source`, `storage`, `network` 의 헤더를 포함하던 셋과 `IEncoder` 가 `IVideoSource` 를 포함하던 하나다. 함께 쓰는 값 타입 (`value_range`, `segment_cut_mode`, `decoded_picture`) 은 `model` 로, 주소 검사는 `util` 로 옮겼다.

### 3.3 구성 요소

| 구성 요소 | 스레드 | 주기 | 하는 일 |
| --- | --- | --- | --- |
| `ControlDispatcher` | 주 스레드 | 명령, 파이프라인의 끝, 프로그램의 끝이 있을 때 | 액션을 받아 `reduceControl` 로 다음 상태와 할 일을 구하고, 할 일을 `IControlTarget` 에 차례로 시킨다 |
| `CollectorController` | 주 스레드 | 명령이 올 때 | start, stop 으로 파이프라인과 센서 수집을 세우고 내린다. 채널 수 변경은 도는 파이프라인에 채널 하나를 넣거나 빼는 것으로 한다 (4.22 절) |
| `CapturePipeline` | 캡처 N 개, 신호 1 개, 인코딩 1 개, 저장 1 개 | 1 / fps | 공통 눈금에 프레임을 만들고, 묶어 검증하고, 인코딩해 간격별 파일로 쓴다 |
| `SensorCollector` | 1 개 | 100 ms | 센서를 읽어 최신 값을 보관하고 간격별 CSV 로 쓴다 |
| `StatusReporter` | 1 개 | 20 초 | 상태 하나를 만들어 HTTP 와 MQTT 로 보낸다. 실패하면 10 초 뒤 한 번 재시도한다 |
| `MqttClient` | 감시 1 개와 라이브러리의 스레드 | 이벤트 | 브로커 연결을 유지하고, 받은 명령을 검사해 큐로 넘긴다 |
| `StatusServer` (별도 프로그램) | 작업 4 개 | 요청이 올 때 | 상태를 받아 보관하고, 조회에 답하고, 명령을 브로커로 발행한다 |

`CapturePipeline` 은 스레드를 세우고 끝을 모으는 일만 한다. 단계마다 하는 일은 단계 클래스에 있다 (2026-12-27 에 나눔. 고치기 전에는 한 클래스의 세 함수였다).

| 클래스 | 스레드 | 책임 | 아는 것 |
| --- | --- | --- | --- |
| `CapturePipeline` | 부르는 쪽 | 설정 검사, 단계 스레드의 시작과 합류, 단계가 던진 예외를 결과로 모음. 도는 중에 마지막 채널의 캡처 스레드를 넣고 뺀다 (4.22 절) | 단계 클래스 셋과 `StageContext` |
| `CaptureStage` | 채널마다 1 개 | 소스를 열고, 눈금마다 그림에 시각을 찍어 프레임 큐에 넣는다. 그림이 눈금까지 기다린 시간을 센다 (4.1 절). 채널이 빠지면 끝나고, 도는 중에 들어오는 채널은 첫 그림을 쥔 뒤 첫 눈금을 받는다 (4.22 절) | `IVideoSource`, `StageContext` |
| `EncodeStage` | 1 개 | 프레임을 눈금별로 묶어 검증하고, 통과한 묶음을 인코딩해 패킷 큐에 넣는다 | `EncoderGroup`, `FrameSetAssembler`, `SyncVerifier`, `StageContext` |
| `EncoderGroup` | 1 개, 스레드는 채널마다 1 개 | 한 묶음의 그림을 채널마다의 스레드에서 함께 인코딩하고 모두 끝나면 돌아온다 (4.19 절). 묶음과 묶음 사이에 채널의 인코더를 받거나 내준다 (4.22 절) | `IEncoder` |
| `StoreStage` | 1 개 | 패킷을 구간 파일에 쓰고 색인을 남긴다. 설정이 `store` 이면 탈락한 묶음의 목록 (`unlocked.csv`) 을 쓴다. 쓰기가 실패한 채널의 키프레임을 요청한다 | `SegmentWriter`, `IndexFile`, `StageContext` |
| `StageContext` | 없음 (여러 스레드가 부름) | 단계들이 함께 쓰는 것: 두 큐, 시작 관문과 공통 시계, 눈금마다의 채널 수, 정지 요청, 상태. 채널별 자리는 설정한 채널 수만큼 둔다 | `IStageQueue`, `TickTrigger`, `ChannelPlan`, `FrameClock` |
| `ChannelPlan` | 없음 (여러 스레드가 부름) | 눈금 번호마다의 채널 수를 답한다. 바뀜을 8 개까지 기억한다 (4.22 절) | 없음 |

나눈 근거:

- 단계는 서로를 모른다. 앞 단계의 출력 큐와 뒤 단계의 입력 큐만 안다 (파이프와 필터). 한 단계의 내부를 바꿔도 다른 단계의 코드는 그대로다.
- 여러 스레드가 함께 쓰는 변수는 `StageContext` 한 곳에 모았다. 어떤 변수를 어떤 잠금이 지키는지가 한 클래스 안에서 닫힌다. 고치기 전에는 세 함수가 같은 클래스의 멤버를 모두 볼 수 있어, 함수 하나를 읽어서는 그 변수를 누가 더 쓰는지 알 수 없었다.
- 단계 하나를 스레드 없이 시험할 수 있다. 큐에 손으로 넣고 `run()` 을 부른 뒤 반대쪽 큐나 파일을 본다. 고치기 전에는 캡처부터 저장까지 다 돌려야 인코딩 단계 하나를 볼 수 있었다.
- 바깥에서 보는 동작은 그대로다. `CapturePipeline` 의 공개 함수, 설정, 상태, 로그, 파일 형식을 바꾸지 않았다.

처음 설계는 libuv 이벤트 루프 하나에 컴포넌트를 올리는 것이었고, 그 뼈대 (`UvLoop`, `MessageBus`, `StateSlot`) 를 먼저 만들었다. 채택하지 않았고 2026-12-27 에 코드와 libuv 를 뺐다 (사용자 결정 2026-12-27, 경과는 `docs/experiments` 28 절). 이벤트 루프는 기다림이 많고 계산이 짧은 일 (소켓, 타이머) 을 스레드 하나에 모으는 구조다. 이 시스템의 일은 반대다. 영상 해독, 인코딩, 파일 쓰기는 CPU 나 디스크를 오래 쥐는 블로킹 작업이라 루프에 올리면 루프 전체가 멈춘다. 그래서 과제 3.2 가 요구한 대로 단계마다 전용 스레드를 두고 상한 있는 큐로 이었다. 루프가 맡으려던 일 가운데 남는 것은 "결정은 한 곳에서" 뿐이고, 그것은 주 스레드가 한다. 파이프라인을 세우고 내리는 결정은 주 스레드 하나만 하고, 다른 스레드의 요청은 상한이 있는 큐로만 들어온다. 쓰지 않는 코드를 남겨 두면 읽는 사람이 구조를 잘못 짐작하고, 빌드와 정적 분석이 쓰지 않는 것까지 떠안는다.

### 3.4 스레드 모델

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

- 과제 3.2 의 "캡처 스레드 → 인코딩 스레드 → 저장 스레드" 가 단계 스레드다. 단계 사이의 큐는 `std::mutex` 와 `std::condition_variable` 로 만든 `StageQueue` 다. 설정으로 락 없는 구현을 대신 고를 수 있다 (4.15 절).
- 단계 스레드의 종료와 예외는 `std::promise` / `std::future` 로 전달한다. `CapturePipeline::wait()` 가 모든 스레드를 합류시킨 뒤 첫 실패의 이유를 돌려준다.
- 캡처 스레드는 채널마다 하나, 인코딩 스레드와 저장 스레드는 하나씩이다. 인코딩 스레드가 프레임을 눈금별로 묶고 검증한다. 통과한 묶음의 그림은 채널마다 하나씩 있는 인코더 스레드가 함께 인코딩하고, 인코딩 스레드는 모두 끝나기를 기다린다 (4.19 절).
- 신호 스레드 하나가 눈금마다 모든 캡처 스레드를 함께 푼다 (4.11 절).
- 블로킹 호출은 그 일을 맡은 스레드 안에만 있다 (P2). 영상 읽기는 캡처 스레드, 인코딩과 파일 쓰기는 각 단계 스레드, HTTP 와 MQTT 발행은 상태 전송 스레드, 센서 읽기와 센서 파일은 센서 스레드다.
- 주 스레드로 들어오는 길은 명령 큐 하나뿐이다. MQTT 라이브러리의 스레드는 명령의 형식만 검사해 큐에 넣는다.
- 상태 서버는 별도의 실행 파일 `status_server` 다. 연결 하나를 작업 스레드 하나가 맡고, 공유하는 것은 뮤텍스로 지키는 `StatusStore` 와, `--db` 로 시작했을 때의 상태 이력 (`SqliteStatusHistory`, 연결 하나를 뮤텍스로 지킴) 이다. 이력의 파일 I/O 는 요청을 맡은 작업 스레드에서 일어난다.

### 3.5 메시지 흐름

프레임 경로:

```text
 common tick n
   -> every channel produces one frame and stamps it with steady_clock      (assignment 3.2)
   -> frame set n
   -> SyncVerifier: latest - earliest <= 2 ms ?                              (assignment 3.2, 3.3)
        locked   -> encode each channel with libx264 -> segment file per channel + index file
        rejected -> not encoded. counted in the status, the change of state is logged
```

명령 경로:

```text
 POST /control (status_server) -> check -> MQTT video/control (QoS 1)
   -> MqttClient of the collector -> check -> command queue -> main thread
   -> ControlDispatcher: action -> reduceControl -> effects
   -> CollectorController (IControlTarget): stop / start / set_channel_count
```

상태 경로:

```text
 every 20 s: StatusReporter -> CollectorController::makeStatusInput() -> StatusBuilder -> status JSON
   -> HTTP POST /status (status_server stores it, GET /status hands it out)
   -> MQTT video/status
```

### 3.6 상태 관리

공유하는 상태는 가진 쪽이 뮤텍스로 지키고, 읽는 쪽은 복사본을 받는다. `CapturePipeline::get_status()`, `SensorCollector::get_latest()`, `StatusStore::get_latest()` 가 그렇다. 락을 쥔 채로 블로킹 호출이나 다른 구성 요소를 부르지 않는다.
상태 보고에 쓰는 값은 주기마다 한 번, 상태 전송 스레드에서만 모은다 (4.9 절).

### 3.7 시간 계약

측정 최악값은 `Release` 빌드에서 쟀다. 위에서부터 구조가 바뀐 순서다.

| Component | Period | Deadline | Handler budget | Observed worst | Conditions |
| --- | --- | --- | --- | --- | --- |
| 캡처 눈금 | 1 / fps (33.3 ms at 30 fps) | 묶음 내 차이 2 ms (과제 3.2) | 해당 없음 | 0.235 ms | 3 채널, 320x240, 30 fps, 2.5 초씩 5 회, 묶음 375 개 모두 통과. Windows 11, Ryzen 7 7800X3D, `Release`, 2026-11-29 |
| 캡처 눈금 | 위와 같음 | 위와 같음 | 해당 없음 | 1.620 ms | 과제 조건: 4 채널, 1920x1080, 30 fps, preset `veryfast`, 60 초씩 2 회, 묶음 3,591 개 모두 통과. 같은 장비, 2026-11-29. 캡처 스레드의 우선순위를 올리기 전에는 30 초에 묶음 하나가 4.116 ms 로 탈락했다 |
| 캡처 눈금 | 위와 같음 | 위와 같음 | 해당 없음 | 5.198 ms. 탈락 4 건 | 같은 과제 조건에 상태 서버, 브로커, Docker, 센서가 함께 돌 때. 215 초, 묶음 6,444 개 중 4 개 탈락. 채널마다 따로 깨어나던 구조에서 잰 값이다 (4.11 절). 2026-11-29 |
| 캡처 눈금 | 위와 같음 | 위와 같음 | 해당 없음 | 0.872 ms | 공통 신호로 바꾼 뒤. 같은 과제 조건, Docker 와 서버와 브로커가 도는 상태에서 120 초, 묶음 3,597 개 모두 통과. Docker 를 끈 상태에서 120 초, 묶음 3,596 개 모두 통과, 최악 0.475 ms. 2026-11-29 |
| 캡처 눈금 | 위와 같음 | 위와 같음 | 해당 없음 | 0.627 ms | 신호를 기다리며 양보하지 않게 한 뒤. 같은 과제 조건, 대기 한도 8 ms, 300 초, 묶음 8,993 개 모두 통과. 평균 2.44 코어, 최대 메모리 1,873 MB. 2026-11-29 |
| 상태 보고 | 20 초 (과제 3.4, 3.6 의 범위 20 ~ 30 초) | 연결 3 초, 응답 3 초 | 상태 전송 스레드에서만 | 서버가 없을 때 연결 실패까지 2.0 초 | 서버 없이 수집기를 실행. 20 초에 실패, 10 초 뒤 재시도 성공, 그 뒤 정상 주기. 2026-11-29 |

### 3.8 클래스 다이어그램

수집기의 주요 클래스와 인터페이스다. 구현을 바꿔 끼우는 곳이 인터페이스 다섯 개다.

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

상태 서버의 클래스다.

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

### 3.9 시퀀스 다이어그램

한 눈금의 프레임이 파일이 되기까지다.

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

상태 보고와 실패 뒤의 재시도다.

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

명령이 수집기에 닿기까지다.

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

### 4.1 타임스탬프는 이 프로그램의 시계 하나로 찍는다

과제 3.2 는 "각 프레임에 고해상도 타임스탬프(예: `std::chrono::steady_clock`) 부여" 를 요구한다.
입력 쪽의 시각은 기준이 될 수 없다. MP4 의 시각은 파일마다 0 에서 시작하고, 웹캠과 RTSP 의 시각은 장치와 스트림마다 따로 흐른다.

프레임의 타임스탬프는 캡처 스레드가 눈금에 깨어나 그림을 집은 시각이다. 그림이 만들어진 시각이 아니다. 그림은 그 전에 입력에서 들어와 기다리고 있었다. 값이 생긴 시각 (event time) 과 값을 읽은 시각 (sampling time) 은 다르고, 동기화 판정이 견주는 것은 읽은 시각이다. 네 채널의 타임스탬프가 1 ms 안에 있어도 채널마다 그림이 기다린 시간이 다르면 그림의 내용은 그만큼 어긋나 있다.

그 차이를 볼 수 있게, 입력이 그림을 받은 시각을 같은 시계로 찍어 그림과 함께 넘기고, 눈금에서 집을 때까지 기다린 시간 (그림의 나이) 을 채널마다 통계 로그에 남긴다 (사용자 결정 2026-12-27: 로그에만, 판정은 그대로).

| 항목 | 내용 |
| --- | --- |
| 받은 시각을 찍는 곳 | 웹캠: 장치가 그림을 내준 직후 (`WebcamVideoSource`). 파일과 스트림: 디코더가 그림을 내준 직후 (`FfmpegReader`). 시계는 타임스탬프와 같은 `std::chrono::steady_clock` |
| 넘기는 방법 | `video_read_result.arrival`. 미리 읽는 버퍼 (`ReadAheadVideoSource`) 와 지터 버퍼 (`JitterBufferVideoSource`) 는 값을 바꾸지 않고 넘긴다 |
| 그림의 나이 | 프레임의 타임스탬프 - 받은 시각. 음수는 0 으로 본다. 받은 시각이 없는 그림 (0) 은 세지 않는다 |
| 내보내는 곳 | 통계 로그의 채널 줄에 `picture_age_us` (마지막 그림) 와 `worst_picture_age_us` (시작부터 가장 큰 값). 상태 JSON 에는 넣지 않는다 |
| 판정 | 바뀌지 않는다. 묶음의 판정은 타임스탬프만 본다 |
| 읽는 법 | 웹캠은 한 주기 (33 ms) 안팎에 지터 버퍼의 깊이만큼이 더해진다. 파일은 미리 읽어 둔 시간이고 내용의 어긋남과 무관하다. 채널 사이의 나이 차이가 내용이 어긋난 정도의 상한이다 |
| 알 수 없는 것 | 센서가 빛을 받은 시각. 장치 안의 노출, 전송, 드라이버 버퍼, 디코딩에 든 시간은 받은 시각보다 앞이라 이 값에 들어 있지 않다. 그것을 알려면 장치가 찍은 시각이나 하드웨어 트리거가 필요하다 |

### 4.2 모든 채널은 공통 눈금에서 프레임을 만든다

채널이 제각기 30 fps 로 돌면 가장 가까운 프레임끼리의 차이는 0 에서 16.7 ms 사이의 한 값으로 굳는다. 그 값이 2 ms 를 넘으면 모든 프레임이 기준을 벗어난다.
그래서 눈금 하나를 공유한다. 눈금 시각은 `기준 시각 + n / fps` 로 매번 계산하고 누적하지 않으므로 오래 돌아도 오차가 쌓이지 않는다 (`FrameClock`, 시험: 한 시간 뒤의 눈금이 정확히 한 시간).
캡처 자체는 채널마다 자기 스레드에서 하므로 한 채널이 느려도 다른 채널을 막지 않는다.

같은 이유로 fps 는 모든 채널이 같은 값을 쓴다. 과제의 범위 20~30 안에서 설정한다.

### 4.3 검증을 통과한 묶음만 인코딩한다

과제 3.3 은 "동기화 보장: 프레임 타임스탬프 검증 후 인코딩" 을 요구한다. 2 ms 를 넘은 묶음, 채널이 빠진 묶음은 인코딩하지 않고 기록한다. 설정으로 저장하게 바꿀 수 있고, 그때는 탈락한 눈금을 따로 적는다 (4.21 절).
판정은 한 가지다. 묶음의 가장 늦은 타임스탬프에서 가장 이른 타임스탬프를 뺀 값이 2 ms 이하인가. 이 값이 상태 JSON 의 `max_offset_ms`, 통과 여부가 `locked` 다.

### 4.4 큐에는 상한이 있고, 넘치면 가장 오래된 것을 버린다

인코더가 캡처를 따라가지 못하면 압축 전 1080p 프레임이 쌓인다. 프레임 하나가 약 3.1 MB 이고 4 채널 30 fps 는 초당 약 373 MB 다. 상한이 없으면 메모리가 먼저 끝난다.
`StageQueue` 는 넘칠 때 밀려난 항목을 호출자에게 돌려준다. 호출자가 그것을 기록하므로 조용히 사라지는 항목이 없다.
정지할 때는 큐를 닫고, 남은 항목을 모두 처리한 뒤에 스레드를 끝낸다.

### 4.5 서버와 브로커는 가장 먼저 끊긴다고 가정한다

HTTP 와 MQTT 호출은 전용 스레드에서 한다. 상대가 응답하지 않아도 캡처, 인코딩, 저장은 영향을 받지 않아야 한다.
HTTP 는 구현되었다. `StatusReporter` 는 보낼 것을 쌓아 두지 않는다. 전송 중인 상태는 많아야 하나이고, 전달하지 못한 상태는 다음에 만드는 새 상태로 대신한다. 전송이 실패하면 10 초 뒤에 그 시점의 최신 상태로 한 번만 다시 보내고, 결과와 상관없이 정상 주기로 돌아간다 (사용자 결정 2026-11-28). 실패는 모두 로그와 누적 수(`failedTotal`)로 남는다.
서버가 없는 상태에서 수집기를 돌려 확인했다 (2026-11-29). 20 초에 전송이 실패하고, 서버를 띄운 뒤 10 초 뒤의 재시도가 성공하고, 40 초와 60 초의 정상 주기 전송이 이어졌다. 그동안 저장은 계속되었다.

### 4.6 채널마다 정해진 눈금에 깨어나 타임스탬프를 찍는다

캡처 스레드는 다음 사진을 눈금 전에 미리 디코딩해 두고, 눈금 시각까지 기다린 뒤 타임스탬프만 찍는다. 디코딩에 걸리는 시간이 타임스탬프에 섞이지 않는다.
Windows 는 잠든 스레드를 기본 15.6 ms 단위로 깨우므로 그대로는 2 ms 를 지킬 수 없다. 캡처 스레드가 도는 동안 타이머를 1 ms 로 올리고 (`TimerResolutionGuard`), 눈금 직전 2 ms 는 잠들지 않고 양보하며 기다린다 (`waitUntilTick`). 이 2 ms 는 구현이 정한 값이다. 스레드는 우선순위를 올린다 (`raiseCurrentThreadPriority`). 인코더 스레드가 모든 코어를 쓰는 동안 캡처 스레드가 눈금에 깨어나지 못해 묶음 하나가 4.116 ms 로 탈락한 것을 실측으로 확인하고 넣었다. Windows 에서는 `THREAD_PRIORITY_TIME_CRITICAL` 이다. 처음에는 `THREAD_PRIORITY_HIGHEST` 였는데, 우선순위만 다른 두 수집기를 30 분 함께 돌렸을 때 늦은 깨우기가 12 건과 한 번의 사건으로 갈려서 올렸다 (`docs/experiments` 11 절). Linux 에서는 `SCHED_FIFO` 의 가장 낮은 우선순위를 요청하고, 권한이 없으면 경고를 남기고 그대로 돈다. 웹캠의 색 변환과 스트림의 해독은 캡처 스레드에서 돌므로 같은 우선순위로 실행된다.
모든 입력이 열린 뒤에 공통 시계를 만든다. 0 번 눈금은 그로부터 200 ms 뒤다. 이 200 ms 도 구현이 정한 값이다.
입력 하나가 끝나거나 읽기에 실패하면 모든 묶음이 불완전해지므로 실행 전체를 정지한다.

### 4.7 분할 경계는 눈금 번호로 센다

파일을 나누는 시점은 `눈금 번호 / (분할 간격 * fps)` 로 정한다. 저장 스레드가 언제 도는지와 무관하게 모든 채널이 같은 눈금에서 나뉜다.
분할 방식은 두 가지다. `force_keyframe` 은 경계의 첫 묶음을 키프레임으로 인코딩하게 하고 그 키프레임에서 파일을 바꾼다. 파일마다 따로 디코딩된다. `plain_cut` 은 경계에서 그대로 자른다. 방식은 인덱스 파일의 행마다 기록한다.
경계의 묶음이 검증에서 탈락하면 그다음에 통과한 묶음이 키프레임이 된다.

### 4.8 정지할 때 큐에 남은 것을 저장한다

정지 요청 뒤에 캡처 스레드가 끝나면 프레임 큐를 닫는다. 인코딩 스레드는 남은 프레임을 처리하고 인코더가 쥐고 있던 것을 내보낸 뒤 패킷 큐를 닫는다. 저장 스레드는 남은 패킷을 쓰고 파일과 인덱스를 닫는다.
진행률은 1 초마다 로그에 남긴다. 허용 시간 (기본 30 초) 이 지나면 남은 항목을 버리고 그 수를 상태와 로그에 남긴다.

| 큐 | 상한 | 넘칠 때 | 기록 |
| --- | --- | --- | --- |
| 프레임 큐 (캡처 -> 인코딩) | `queue.frame_sets` * 채널 수. 기본 8 묶음 | 가장 오래된 프레임을 버림. 그 눈금의 묶음은 불완전으로 탈락 | 큐의 `droppedTotal`, 검증의 `rejectedTotal` |
| 패킷 큐 (인코딩 -> 저장) | `queue.packets`. 기본 64 | 가장 오래된 패킷을 버림. 종료할 때 인코더가 쥐고 있던 패킷을 내보내는 동안에는 자리가 날 때까지 기다린다 (종료 한도까지). 그 분량이 상한보다 많을 수 있기 때문이다 (`docs/experiments` 20 절) | 큐의 `droppedTotal` |
| 미리 읽은 프레임 (파일 채널마다, `ReadAheadVideoSource`) | `capture.read_ahead_frames`. 기본 4 장 | 읽는 스레드가 자리가 날 때까지 기다림. 버리지 않음 | `get_high_water` |
| 쥐고 있는 프레임 (웹캠과 스트림 채널마다, `JitterBufferVideoSource`) | `capture.jitter_buffer_frames` + 1. 기본 4 장 | 읽는 스레드가 자리가 날 때까지 기다림. 버리지 않음. 비면 다시 찰 때까지 그 채널의 눈금에 프레임이 없음 | `get_refill_total`, 로그 `jitter buffer empty` |
| 상태 이력의 행 (상태 서버, `--db`) | 100,000. 구현이 정한 값. 파일 59 MB (`docs/experiments` 14 절) | 저장마다 가장 오래된 행을 지움 | `get_trimmed_total` |
| 기다리는 묶음 (인코딩 스레드 안) | 4 | 가장 오래된 묶음을 불완전으로 넘김 | 조립기의 `incompleteTotal` |
| 상태 전송 | 큐 없음. 전송 중인 상태는 많아야 하나 | 전달하지 못한 상태는 새 상태로 대신함 | `StatusReporter` 의 `failedTotal` 과 로그 |
| 상태 서버의 대기 연결 | 10. 작업 스레드 4 개, keep-alive 2 초. 실험으로 정한 값 (`docs/experiments`) | 넘는 연결은 즉시 닫음 | 수집기 쪽에서 전송 실패로 기록되고 10 초 뒤 재시도 |
| 상태에 싣는 파일 목록 | 16 개 (사용자 결정 2026-11-29) | 가장 오래된 이름을 뺌 | 전체 목록은 `index.csv` 에 남음 |
| 상태 서버의 요청 본문 | 64 KiB. 구현이 정한 값 | 413 으로 거절 | 응답 코드 |
| 제어 명령 큐 (MQTT 스레드 -> 주 스레드) | 10 (사용자 결정 2026-11-29) | 가장 오래된 명령을 버림 | 경고 로그 |
| MQTT 로 받는 메시지 | 1024 바이트. 구현이 정한 값 | 처리하지 않고 버림 | `MqttClient` 의 `refusedTotal` 과 경고 로그 |
| MQTT 로 보내는 메시지 | 쌓아 두지 않음. 연결이 없으면 발행이 바로 실패 | 호출자가 실패를 받음 | `publishFailureTotal` |
| 상태에 싣는 센서 파일 목록 | 16 개. 영상 파일 목록과 합쳐 최근 16 개만 보냄 | 가장 오래된 이름을 뺌 | 파일은 세션 폴더에 남음 |
| 센서 표본 | 큐 없음. 읽은 표본은 바로 파일에 쓰고 최신 하나만 보관 | 세션 폴더가 생기기 전의 표본은 쓰지 않음 | `SensorCollector` 의 `unsavedTotal` |

### 4.9 상태는 주기마다 한 번 만들어 모든 수신처로 보낸다

상태의 값은 기준이 셋이다 (사용자 결정 2026-11-29).

| 기준 | 값 |
| --- | --- |
| 순간 | `timestamp`, `state`, `queue_length`, `storing`, `sensor_status`, `stored_files` |
| 직전 상태를 만든 뒤 | `fps`, `max_offset_ms`, `locked` |
| 시작 이후 누적 | `rejected_sets`, `dropped_frames`, `dropped_packets`, `write_failures` |

`fps` 와 `locked` 는 누적값 두 개의 차이로 구한다. `StatusBuilder` 가 직전의 누적값을 기억한다. 최악값은 누적값의 차이로 구할 수 없으므로, 파이프라인이 "마지막으로 읽은 뒤의 최악값" 을 따로 들고 있다가 `takePeriodWorstOffset()` 에서 내주고 0 으로 되돌린다.
이 값을 읽는 쪽은 하나여야 한다. 둘이 읽으면 뒤에 읽는 쪽이 빈 값을 받는다. 그래서 상태는 주기마다 한 번만 만들고 같은 내용을 HTTP 와 MQTT 로 보낸다. 한쪽만 실패하면 재시도는 실패한 쪽으로만 간다.
직전 상태 뒤에 검증한 묶음이 하나도 없으면 `max_offset_ms` 는 0.00, `locked` 는 false 다 (사용자 결정 2026-11-29). 검증한 것이 없으면 맞았다고 말하지 않는다.

상태를 보낼 때마다 연결을 새로 열고 닫는다. 연결을 열어 두고 다시 쓰지 않는 이유는 다음과 같다 (사용자 결정 2026-12-27).

| 사실 | 근거 |
| --- | --- |
| 전송은 20 초에 한 번이다 | `status.period_s` 의 기본값 |
| 서버는 요청이 없는 연결을 2 초 뒤에 끊는다 | `docs/experiments` 1 절에서 정한 값 |
| 서버는 연결 하나에 작업 스레드 하나를 쓰고, 스레드는 4 개다 | 같은 절 |
| 새 연결로 보내는 전송 한 번은 `curl` 로 평균 0.35 ms 다 (Windows, 같은 PC 의 서버) | `docs/experiments` 21.3 절 |

연결을 다시 쓰는 것 (연결 풀, keep-alive) 은 연결을 맺는 비용이 요청 사이의 간격에 비해 클 때 이득이다. 여기서는 간격이 20 초이고 비용이 1 ms 에 못 미친다. 반대로 연결을 20 초 넘게 열어 두려면 서버의 유지 시간을 그보다 길게 잡아야 하고, 그러면 수집기 한 대가 서버의 작업 스레드 하나를 계속 쥔다. 수집기가 네 대면 스레드 넷이 모두 묶여 조회와 명령이 기다린다. 1 절의 실험이 이 상황 (쉬는 연결이 스레드를 쥠) 을 재서 유지 시간을 2 초로 정한 것이다. 드물게 오는 짧은 요청에는 요청마다의 연결이 자원을 가장 적게 쥔다. 전송은 전용 스레드에서 하므로 연결을 맺는 시간이 수집을 늦추지도 않는다 (P2). HTTPS 에서는 연결마다 TLS 협상이 더해진다. 그 시간은 재지 않았다.
재시도로 보내는 상태는 실패한 전송 뒤의 10 초만 담는다. 실패한 상태가 담고 있던 구간의 `max_offset_ms` 는 전달되지 않는다. 누적값인 `rejected_sets` 에는 남는다.

### 4.10 제어 명령은 프로세스를 둔 채 파이프라인만 멈추고 시작한다

수집기는 실행하면 바로 수집을 시작한다. 그 뒤의 명령은 다음과 같이 동작한다 (사용자 결정 2026-11-29).

| 명령 | 동작 |
| --- | --- |
| `stop` | 캡처를 멈추고 큐에 남은 것을 저장한 뒤 `state` 를 `stopped` 로 보고하며 기다린다. 프로세스는 끝나지 않는다 |
| `start` | 새 파이프라인을 만들어 새 세션 폴더에 저장한다. 이미 수집 중이면 무시하고 기록한다 |
| `set_channels` | 설정 파일의 앞에서부터 N 개 채널을 쓴다. 수집 중이면 멈추지 않고 네 번째 채널만 넣거나 뺀다 (4.22 절). 3~4 를 벗어나거나 설정한 채널 수보다 크면 거절한다 |

명령은 MQTT 라이브러리의 스레드에서 형식만 검사하고 상한이 있는 큐로 주 스레드에 넘긴다. 파이프라인을 멈추고 시작하는 일은 주 스레드 하나만 한다 (`CollectorController`). `stop` 은 남은 것을 저장하는 동안 주 스레드를 붙잡는다. 그 시간은 정지 허용 시간 (기본 30 초) 을 넘지 않는다.
파이프라인이 다시 시작하면 누적값 (`rejected_sets`, `dropped_frames`, `dropped_packets`) 과 `stored_files` 는 새 실행의 것으로 바뀐다. 채널 수 변경은 파이프라인을 다시 시작하지 않으므로 누적값이 이어진다 (4.22 절).
소스가 끝나거나 단계가 실패해 파이프라인이 스스로 끝나면 프로그램도 그 결과로 끝난다. `--duration` 과 Ctrl+C 도 프로그램을 끝낸다.

제어 경로의 모든 변화는 한 길로 들어온다 (사용자 결정 2026-12-06). 프로그램의 시작, 브로커의 명령 셋, 파이프라인이 스스로 끝남, 프로그램의 끝은 모두 액션이고 `ControlDispatcher::dispatch` 로만 들어온다.

| 단계 | 하는 일 |
| --- | --- |
| 액션 | `start`, `stop`, `set_channels`, `pipeline_ended`, `shutdown`, `start_failed`, `channel_change_failed` |
| `reduceControl(state, action)` | 다음 상태 (`running`, `finished`, `channelCount`) 와 할 일의 목록, 또는 거절 사유를 답한다. 입출력도 시계도 없는 순수 함수다 |
| 할 일 (effect) | `start_pipeline`, `stop_pipeline`, `set_channel_count`. 디스패처가 순서대로 `IControlTarget` (`CollectorController`) 에 시킨다 |

- 채널 수 변경은 실행 중이든 아니든 할 일 하나 (채널 수) 다. 실행 중이면 `CollectorController` 가 도는 파이프라인에 적용한다 (4.22 절). 같은 채널 수는 할 일이 없다. 범위 밖이거나 설정한 채널보다 많으면 거절한다.
- 시작이 실패하면 디스패처가 `start_failed` 액션을 다시 넣어 상태를 정지로 되돌린다.
- 규칙이 순수 함수에 모여 있어 파이프라인 없이 시험한다. 밖에서 본 동작은 바꾸지 않았다. 로그의 줄만 `command ...` 에서 `action action=...` 으로 바뀌었다.

### 4.11 모든 채널은 신호 하나에 함께 깨어난다

처음에는 캡처 스레드가 채널마다 자기 타이머로 눈금을 기다렸다 (4.6 절). 서버, 브로커, 센서가 함께 도는 조건에서 215 초 동안 묶음 4 개가 탈락했다. 원인을 가리려고 채널마다 세 값을 재게 했다. 눈금보다 늦게 타임스탬프를 찍은 시간, 사진 하나를 읽는 데 걸린 시간, 건너뛴 눈금 수다.

| 측정 (과제 조건, 120 초) | 채널별 최악 지연 | 읽기 최악 | 결과 |
| --- | --- | --- | --- |
| 채널마다 타이머 | 2.1 ~ 2.6 ms. 채널마다 다름 | 31 ms | 2 ms 초과 탈락 1 건 |
| 같은 구조, 다른 실행 | 네 채널 모두 7.62 ms | 29 ms | 탈락 없음. 채널 간 차이 1.7 ms |

두 번째 실행이 원인을 보여 준다. 네 채널이 똑같이 7.6 ms 늦었는데도 묶음은 통과했다. 함께 늦는 것은 문제가 아니고 따로 늦는 것이 문제다. 타이머 네 개는 서로 다른 만큼 늦는다.

그래서 눈금을 재는 스레드를 하나로 줄였다 (`TickTrigger`). 실제 장비에서 프레임 동기 신호 하나가 모든 카메라를 함께 촬영시키는 것과 같은 구조다.

1. 신호 스레드가 눈금 2 ms 전에 캡처 스레드들을 깨운다. 캡처 스레드는 그때부터 잠들지 않고 기다린다.
2. 눈금 시각에 신호 스레드가 값 하나를 써서 모두를 푼다. 캡처 스레드는 그 값을 읽는 즉시 타임스탬프를 찍는다.
3. 눈금 시각에 아직 준비되지 않은 채널이 있으면 신호 스레드가 기다린다. 한도는 `capture.release_wait_ms` 이고 기본 8 ms 다. 그동안은 모든 채널이 함께 늦는다.
4. 한도가 지나도 오지 않은 채널은 빼고 푼다. 그 묶음은 불완전으로 탈락하고 수가 기록된다 (`unwaitedTickTotal`).

3 번이 없던 중간 단계에서는 채널 간 차이가 0.45 ms 로 줄었지만 불완전한 묶음이 120 초에 3 ~ 5 건 나왔다. 늦게 깬 스레드가 이미 지나간 신호를 놓쳤기 때문이다. 3 번을 넣은 뒤에는 120 초씩 두 번의 실행에서 탈락이 없었고, 신호를 늦춘 눈금은 3,600 개 중 10 ~ 14 개, 늦어진 시간은 1 ms 미만이었다.

사진을 읽는 데 걸리는 시간은 최악 28 ms 로 주기 33.3 ms 에 가깝다. 읽기가 주기를 넘으면 3 번의 한도 안에서는 모두 함께 늦고, 한도를 넘으면 그 채널이 눈금을 건너뛴다. 읽기를 미리 해 두는 버퍼는 넣지 않았다.
신호를 기다리는 동안 스레드는 양보하지 않고 코어를 쥔 채 기다린다 (`relaxProcessor`). 양보하면 그 코어를 다른 스레드가 몇 ms 쓸 수 있고, 그만큼 타임스탬프가 늦는다. 양보하던 때에는 120 초에 한 번꼴로 2 ms 를 넘는 차이가 났고, 쥐고 기다리게 한 뒤에는 600 초 동안 없었다. 이 구간은 눈금마다 2 ms 이하다.
이 방식의 한계가 있다. 모든 채널이 제때 오면 코어를 쥐는 시간은 눈금마다 2 ms 이하지만, 한 채널이 늦으면 먼저 온 캡처 스레드들과 신호 스레드가 한도 (3 번의 8 ms) 까지 코어를 쥔 채 기다린다. 네 채널에서는 그동안 코어 넷이 묶인다. 남은 코어가 다른 일로 바쁘면 늦은 스레드가 실행될 코어를 받기가 더 어려워진다. 코어 수가 채널 수 + 1 보다 적은 장비에서는 기다리는 스레드끼리 코어를 다툰다. 기다리는 동안 한 번씩 양보하는 방식은 재지 않았다 (사용자 결정 2026-12-07: 실험하지 않는다).
한도 8 ms 는 측정으로 정했다 (사용자 결정 2026-11-29: 실험으로 정한다). 300 초 실행에서 8 ms 는 탈락이 없었고 2 ms 는 3 건이었다. 측정 표와 실행 로그는 `docs/experiments` 에 있다. 2 ms 의 깨움 시간은 구현이 정한 값이다.
시스템 전체가 한도보다 길게 멈추면 그동안의 눈금에는 프레임이 만들어지지 않는다. 300 초에 한 번, 눈금 3 개가 그렇게 비었다. 탈락이 아니라 빈자리이고 `unwaitedTickTotal` 로 기록된다.
한 채널만 한도보다 늦으면 신호는 그 채널을 빼고 나머지를 풀고, 그 눈금의 묶음은 불완전으로 탈락한다. 3,600 초 실행에서 묶음 107,995 개 중 2 개가 그랬다. 다 모인 묶음의 최악 차이는 0.434 ms 였다 (`docs/experiments` 2.4 절).

### 4.12 눈금은 모든 채널이 첫 프레임을 쥔 뒤에 시작한다

눈금 시계는 마지막 채널이 준비된 시점에서 200 ms 뒤에 0 번 눈금을 둔다. 처음에는 입력을 연 것만으로 준비되었다고 보았다. 실제 카메라는 첫 프레임을 읽는 데 약 600 ms 가 걸려서, 시작 직후 13 개 눈금에 그 채널의 프레임이 없었다.

지금은 캡처 스레드가 입력을 열고 첫 프레임을 읽은 뒤에야 준비되었다고 알린다. 첫 프레임을 주지 못하는 입력 (실패, 스트림의 끝) 은 실행을 실패시키고, 기다리던 다른 채널을 풀어 준다. `retry` 는 첫 프레임이 올 때까지 다시 읽는다. 정지 요청은 이 대기를 끝낸다.

마지막 채널을 기다리는 동안 실시간 입력 (`IVideoSource::isLive` 가 참: 웹캠, 네트워크 스트림) 은 계속 읽고 앞의 프레임을 버린다. 읽지 않고 두면 스트림이 현재보다 뒤처지고 나중에 멈춘다. 카메라가 여는 데 35 초 걸린 실행에서, 그동안 읽지 않은 스트림 셋이 실행 6 초 지점에 최대 870 ms 멈췄다. 파일은 실시간 입력이 아니므로 계속 읽지 않는다. 건너뛰면 그만큼의 내용이 저장되지 않기 때문이다.

같은 입력 (웹캠 하나와 RTSP 스트림 셋) 에서 탈락이 2,478 묶음 중 58 개에서 4,209 묶음 중 6 개로 줄었고, 시작 구간의 탈락은 없어졌다. 남은 6 건은 장치나 스트림의 프레임 하나가 앞 프레임보다 44~74 ms 뒤에 온 경우다 (`docs/experiments` 9 절). 이 경우는 4.13 절의 버퍼가 맡는다.

### 4.13 실시간 입력은 프레임 몇 장을 쥐고 있다가 내준다

카메라와 스트림은 제 속도로 프레임을 준다. 프레임 하나가 눈금 간격 (33 ms) 과 대기 한도 (8 ms) 보다 늦게 오면 그 눈금에는 그 채널의 프레임이 없고 묶음이 탈락한다. 1 시간 실행에서 39 번 있었고 그중 31 번이 웹캠이었다.

`JitterBufferVideoSource` 는 다른 `IVideoSource` 를 감싼다. 전용 스레드가 안쪽 입력을 읽어 상한 있는 큐에 넣고, 캡처 스레드는 큐에서 가장 오래된 프레임을 꺼낸다.

- `capture.jitter_buffer_frames` 장 (기본 3) 이 모일 때까지는 내주지 않고 `retry` 를 답한다. 그 뒤로는 늦게 오는 프레임이 있어도 쥐고 있던 것으로 눈금을 채운다.
- 큐는 그보다 한 장 더 담는다. 가득 차면 안쪽 입력을 읽지 않는다. 버리지 않는다. 처음에는 가장 오래된 것을 버리게 했는데, 프레임을 뭉쳐서 보내는 스트림에서 버퍼가 뭉치 사이마다 비어 120 초에 3,520 묶음 중 248 개가 탈락했다.
- 큐가 비면 다시 그 장수가 모일 때까지 내주지 않는다. 한 장씩 바로 내주면 다음에 늦는 프레임이 다시 눈금을 놓치기 때문이다. 그동안의 눈금에는 프레임이 없다. 횟수를 세고 로그에 남긴다 (1 초에 한 줄까지).
- 안쪽 입력의 끝과 실패는 그 앞의 프레임을 다 내준 뒤에 전한다.
- `isLive` 는 안쪽 입력의 것을 그대로 답한다. 실행의 시작을 기다리는 동안 계속 읽히는 것은 감싸기 전과 같다 (4.12 절).

대가는 지연이다. 그 채널의 영상은 쥐고 있는 장수만큼 늦게 저장된다. 타임스탬프는 눈금의 것이므로 채널 간 차이의 검증은 달라지지 않는다. 파일 채널에는 쓰지 않는다. 파일은 미리 읽기가 같은 일을 지연 없이 한다.

스트림의 해독도 버퍼의 스레드로 옮겨 간다. 캡처 스레드는 가장 높은 우선순위로 돌기 때문에, 해독을 캡처 스레드에서 하면 쉬는 코어가 없는 순간에 다른 채널의 캡처 스레드를 기다리게 한다 (`docs/experiments` 15 절).

1 시간 실행에서 웹캠의 늦은 프레임은 31 번에서 2 번으로 줄었다. 0.3 초 넘는 멈춤과 스트림의 끊김은 덮지 못한다 (`docs/experiments` 13 절).

### 4.14 웹캠의 되풀이된 그림은 세고 그대로 내준다

카메라가 새 그림을 내지 못하는 동안 카메라 라이브러리가 앞의 그림을 다시 주는 경우가 있다 (`docs/experiments` 18.4, 21.1 절). 수집기는 이것을 막지 않고 센다 (사용자 결정 2026-12-12: 세어서 로그에만 남긴다. 묶음을 탈락시키지 않고 상태 JSON 에 넣지 않는다).

| 항목 | 내용 |
| --- | --- |
| 책임 | `WebcamVideoSource` 가 내준 그림 가운데 직전 그림과 바이트가 모두 같은 것의 수를 센다 |
| 대체 대상 | 신규 |
| 주기 | 그림을 읽을 때마다 |
| 외부 연동 | 없음. 이미 있는 `ICameraDevice` 가 준 그림만 본다 |

| 종류 | 이름 | 설명 |
| --- | --- | --- |
| 제공 | `WebcamVideoSource::get_repeated_total` | 마지막 `open()` 뒤로 되풀이된 그림의 수. 읽는 스레드에서 부른다 |
| 제공 | 로그 | 되풀이된 그림이 있으면 경고 `repeated picture source={} device={} repeated_total={}` 을 1 초에 한 번까지. 닫을 때 정보 `closed source={} device={} repeated_total={}` 한 줄. 지터 버퍼의 `jitter buffer empty` 와 같은 방식이다 (사용자 결정 2026-12-13) |
| 요구 | `ICameraDevice::read` | 그림 하나. 크기 검사를 통과한 그림만 견준다 |
| 요구 | 설정 | 없음. 켜고 끄는 키를 두지 않는다 |

| 동작 | 계약 |
| --- | --- |
| 되풀이의 정의 | 크기 검사를 통과한 그림의 바이트가 직전에 내준 그림과 모두 같다 |
| 되풀이된 그림 | 다른 그림과 똑같이 내준다. 수만 1 는다 |
| 첫 그림 | `open()` 뒤의 첫 그림은 견줄 것이 없으므로 세지 않는다. 앞선 `open()` 의 그림과는 견주지 않는다 |
| `open()` | 수를 0 으로 되돌린다 |
| 실패한 읽기 | 장치가 그림을 주지 않았거나 크기가 바뀐 읽기는 세지 않는다 |
| 스레드 | 그 채널을 읽는 스레드 하나. 지터 버퍼가 켜져 있으면 버퍼의 스레드다. 락을 두지 않는다 |
| 큐 | 없음. 직전 그림 하나를 쥔다 (그림과 메모리를 나눠 쓰므로 복사하지 않는다) |

| 시간 | 계약 값 | 출처 | 측정 |
| --- | --- | --- | --- |
| 읽기 한 번에 더하는 시간의 평균 | 눈금 간격 (33.3 ms) 의 1 % 아래 | 구현이 정한 값. 평균으로 본다 (사용자 결정 2026-12-13) | 평균 0.087 ms (0.3 %). 가장 긴 한 번은 0.51 ms 로 이 값의 대상이 아니다 (`docs/experiments` 23 절) |

| 시험 | 항목 |
| --- | --- |
| 단위 (가짜 장치) | 같은 그림이 두 번 더 오면 둘 다 내주고 2 를 센다. 다른 그림이 오면 늘지 않는다. 다시 열면 0 에서 시작하고 첫 그림은 세지 않는다. 크기 검사에 걸린 그림은 세지 않는다. 되풀이가 잇달아 와도 경고는 한 줄이고, 닫을 때의 줄에 합계가 있다. 되풀이가 없으면 경고가 없다 |
| 현장 확인 | 실제 카메라에서 되풀이가 생기는 조건. 노출이 길 때 생기는 것까지 확인했다 (`docs/experiments` 18.4 절) |

### 4.15 단계 사이의 큐는 설정으로 고른다

단계 사이의 큐는 두 가지 구현이 있고 `queue.backend` 로 고른다 (사용자 결정 2026-12-27). 기본값은 `mutex` 다. 과제 3.2 가 `std::mutex` 와 `std::condition_variable` 로 만든 큐를 요구하므로 그 구현이 기본이고, `lock_free` 는 같은 조건에서 견주려고 더한 것이다.

두 구현은 `IStageQueue<T>` 하나를 따른다. `CapturePipeline` 은 이 인터페이스만 알고, 어느 구현을 만들지는 `makeStageQueue` 가 설정을 보고 정한다. 프레임 큐와 패킷 큐가 같은 구현을 쓴다. 제어 명령 큐는 `mutex` 구현 그대로다.

`LockFreeStageQueue<T>` 의 명세:

| 항목 | 내용 |
| --- | --- |
| 책임 | 여러 생산자와 여러 소비자 사이에서 항목을 들어온 순서로 넘긴다. 상한이 있다 |
| 자료구조 | Michael 과 Scott 의 연결 리스트 큐. 노드는 만들 때 한 번 잡은 배열에서 꺼내 쓰고 돌려준다. 머리, 꼬리, 다음 노드, 빈 노드 목록은 번호와 세대 수를 한 64 비트 값에 담아 `compare_exchange` 로 바꾼다. 세대 수가 다시 쓰인 노드를 같은 노드로 잘못 보는 것 (ABA) 을 막는다 |
| 진행 보장 | lock-free. 어느 스레드가 멈춰 있어도 다른 스레드 가운데 하나는 유한한 걸음 안에 넣기나 꺼내기를 끝낸다. 스레드 하나하나가 유한한 걸음 안에 끝난다는 보장 (wait-free) 은 없다 |
| 락 | 없다. `std::mutex` 와 `std::condition_variable` 을 쓰지 않는다. 항목을 담는 메모리의 할당과 해제는 표준 할당자를 거친다 |
| 상한과 넘침 | `mutex` 구현과 같다. `drop_oldest` 는 가장 오래된 항목을 꺼내 호출자에게 돌려주고 새 항목을 넣는다. `reject` 는 새 항목을 받지 않는다. 생산자가 동시에 넣는 순간에는 항목 수가 상한을 생산자 수만큼까지 넘을 수 있다. 노드는 상한보다 16 개 더 잡는다 (구현이 정한 값). 그것도 모자라면 새 항목을 받지 않고 거절로 센다 |
| 빈 큐에서 기다리기 | 1 ms 씩 잠들며 다시 본다 (사용자 결정 2026-12-27). 항목 하나가 많아야 그만큼 늦게 꺼내진다. `waitForRoom` 도 같은 간격으로 본다 |
| 닫기 | 닫은 뒤의 넣기는 거절한다. 남은 항목은 모두 꺼낼 수 있고, 그 뒤에 `popWait` 가 빈 값을 돌려준다. 닫는 순간에 넣는 중이던 항목은 잃지 않는다: 넣는 중인 생산자의 수를 세고, 그 수가 0 이고 큐가 빈 것을 본 뒤에만 끝을 알린다 |
| 통계 | 넣은 수, 꺼낸 수, 버린 수, 거절한 수, 지금 크기, 가장 컸던 크기. 모두 원자 변수 |
| 스레드 | 어느 스레드에서나 부를 수 있다. 자기 스레드는 없다 |
| 실패 | 상한 0 은 1 로 고친다. 노드가 모자라면 거절한다. 예외를 내지 않는다 (항목의 이동이 예외를 내지 않는다는 전제) |
| 설정 키 | `queue.backend`: `mutex` (기본), `lock_free` |

4K 입력으로 두 구현을 견준 결과는 같았다. Linux PC 의 32 개 조건에서 통과한 조건과 통과하지 못한 조건이 같고, CPU 사용도 같다 (`docs/experiments` 27 절). 그래서 기본값을 바꾸지 않았다. wait-free 구현은 만들지 않는다 (사용자 결정 2026-12-27).

### 4.16 쓰기가 실패한 채널은 다음 키프레임부터 다시 저장한다

쓰기가 실패해도 그 채널을 빼지 않고 수집도 멈추지 않는다 (사용자 결정 2026-12-27). 실패한 동안의 패킷은 버리고 세며, 다시 쓸 수 있게 되면 그 채널은 저절로 돌아온다. 근거는 셋이다.

- 실패의 격리. 채널마다 파일이 따로이므로 한 채널의 쓰기 실패가 다른 채널의 저장을 막을 이유가 없다.
- 일시적인 실패와 영구적인 실패의 구분. 디스크가 가득 찬 것 (`ENOSPC`) 이나 잠깐의 입출력 오류는 자리가 나거나 장치가 돌아오면 사라진다. 이런 실패에 프로세스를 멈추면 사람이 다시 켜기 전까지 복구되지 않는다. 다시 시도하는 쪽이 가용성이 높다.
- 스트림의 복호 가능성. H.264 의 그림은 앞의 그림을 참조하므로, 중간부터 쓴 파일은 다음 키프레임 (IDR) 까지 풀 수 없다. 그래서 새 파일은 키프레임에서만 시작한다.

고치기 전에는 쓰기가 한 번 실패하면 그 구간이 끝날 때 (기본 180 초) 까지 그 채널의 모든 쓰기가 실패했다. `std::ofstream` 은 실패한 뒤 오류 상태로 남고, 그 상태를 푸는 코드가 없었기 때문이다.

`SegmentWriter` 의 실패 처리 명세:

| 항목 | 내용 |
| --- | --- |
| 실패의 감지 | 파일을 열지 못함, 쓰기가 요청한 바이트를 다 쓰지 못함 |
| 실패한 파일 | 마지막으로 온전히 쓴 패킷의 끝으로 길이를 줄이고 닫는다. 쓴 패킷이 하나라도 있으면 색인에 남기고, 하나도 없으면 파일을 지운다 |
| 실패한 뒤 | 키프레임이 아닌 패킷은 파일을 열지 않고 버린다. 키프레임이 오면 새 파일을 열어 다시 쓴다. 분할 방식 (`cut_mode`) 과 관계없이 키프레임에서만 다시 시작한다 |
| 다시 열지 못하면 | 그 키프레임도 버리고 다음 키프레임을 기다린다. 횟수 제한은 없다 |
| 키프레임 요청 | 저장 단계가 그 채널의 인코더에 키프레임을 요청한다. 요청은 실패한 직후 한 번, 그 뒤로는 눈금 `fps` 개 (1 초) 마다 한 번이다. 요청이 없으면 다음 키프레임은 x264 의 기본 간격 (최대 250 장, 30 fps 에서 8.3 초) 뒤에야 온다 |
| 파일 이름 | 다시 연 파일도 시작 눈금의 시각으로 짓는다. 같은 구간 번호의 줄이 색인에 둘 이상 생길 수 있다 |
| 세는 것 | 채널마다 저장하지 못한 패킷 수 (`write_failures`), 지금 저장 중인지 (`storing`). 상태 JSON 의 `channel_status[]` 와 `STAT` 로그에 싣는다 |
| 로그 | 실패가 시작될 때 `ERROR` 한 줄, 돌아올 때 그동안 버린 수와 함께 `INFO` 한 줄. 버리는 패킷마다 남기지 않는다 (초당 30 줄이 된다) |
| 파일 계층 | `ISegmentFile` (열기, 쓰기, 길이 줄이기, 닫기). 실제 구현은 운영체제의 파일 핸들을 직접 쓰는 `NativeSegmentFile`. 시험은 실패를 흉내 내는 가짜를 넣는다 |
| 스레드 | 저장 스레드 하나. 락을 두지 않는다. 키프레임 요청은 채널마다의 `std::atomic<bool>` 하나로 인코딩 스레드에 건넨다 |
| 큐 | 없음 |

| 시간 | 계약 값 | 출처 |
| --- | --- | --- |
| 다시 쓸 수 있게 된 뒤 저장이 돌아오기까지 | 키프레임 요청 간격 1 초에 큐에 머무는 시간을 더한 것 | 구현의 가정. 사용자에게 "다음 키프레임부터, 길어도 1 초쯤" 으로 설명하고 승인받은 동작 (2026-12-27) 에 맞춘 값 |

센서 파일도 같은 원칙을 따른다 (사용자 결정 2026-12-28). 고치기 전의 `SensorFileWriter` 는 `std::ofstream` 에 행을 넣고 스트림의 상태만 봤다. 스트림은 받은 바이트를 자기 버퍼에 모았다가 버퍼가 차거나 닫을 때 운영체제에 넘기므로 (buffered I/O), 행을 넣는 호출은 디스크가 가득 차 있어도 성공한다. 실패는 버퍼를 넘기는 때에 나는데 그때는 보지 않았다. 실제로 가득 찬 디스크에서 753 행을 읽어 752 행을 썼다고 보고했으나 파일에는 639 행이 남았다 (`docs/experiments` 32.4 절). 성공을 보고한 쓰기가 실제로는 실패한 것이므로, 쓰기의 결과를 그 호출 안에서 알 수 있어야 한다. 그래서 버퍼를 두지 않고 행마다 운영체제의 쓰기 호출을 한다. 초당 10 행이라 호출의 비용은 문제가 되지 않는다.

`SensorFileWriter` 의 실패 처리 명세:

| 항목 | 내용 |
| --- | --- |
| 파일 계층 | 비디오와 같은 `ISegmentFile`. 실제 구현은 `NativeSegmentFile` 이고 버퍼가 없다. 시험은 실패를 흉내 내는 가짜를 넣는다 |
| 실패의 감지 | 파일을 열지 못함, 머리 행이나 행을 다 쓰지 못함 |
| 실패한 행 | 파일을 마지막으로 온전히 쓴 행의 끝으로 줄인다. 파일에 잘린 행이 남지 않는다. 그 행은 버리고 쓰기 실패로 센다 (`write_failures`) |
| 머리 행을 쓰지 못한 파일 | 닫고 지운다. 다음 행에서 다시 연다 |
| 실패한 뒤 | 다음 행에서 다시 쓴다. 횟수 제한은 없다. 센서 행은 서로 기대지 않으므로 키프레임 같은 재개 지점이 필요 없다 |
| 행 번호 | 쓴 행만 센다. 버린 행의 번호는 건너뛰지 않는다 (지금까지와 같다) |
| 로그 | 실패가 시작될 때 `ERROR` 한 줄, 돌아올 때 그동안 버린 수와 함께 `INFO` 한 줄. 버리는 행마다 남기지 않는다 (초당 10 줄이 된다) |
| 닫을 때 | 버퍼가 없으므로 닫을 때 잃는 행이 없다. 디스크로 내리는 것 (`sync`) 은 하지 않는다. 4.17 절의 보장은 비디오 구간과 색인의 것이다 |
| 스레드 | 센서 스레드 하나. 락을 두지 않는다 |

모든 채널이 한 디스크에 쓰므로 디스크가 가득 차면 네 채널이 함께 실패한다. 그때도 수집은 계속 돌고 (사용자 결정 2026-12-27), 상태의 `storing` 이 모두 false 가 된다. 인코딩은 그동안 헛돈다.

### 4.17 닫는 구간 파일은 디스크에 내린 뒤에 색인에 적는다

구간 파일을 닫을 때 한 번, 운영체제가 쥐고 있는 내용을 디스크에 내린다 (사용자 결정 2026-12-27). Linux 는 `fsync`, Windows 는 `FlushFileBuffers` 다.

`write` 가 성공했다는 것은 데이터가 운영체제의 페이지 캐시에 들어갔다는 뜻이지 디스크에 있다는 뜻이 아니다. 캐시는 운영체제가 나중에 (Linux 의 기본은 30 초 안팎) 내리므로, 그 전에 전원이 끊기면 성공한 쓰기도 사라진다. 디스크까지 내리라고 요구하는 호출이 `fsync` 다. 고치기 전에는 이 호출이 없어, 닫은 지 얼마 안 된 구간 파일도 전원 차단에 잃을 수 있었다.

| 항목 | 내용 |
| --- | --- |
| 내리는 때 | 구간 파일을 닫기 직전. 경계에서 닫을 때, 종료할 때, 쓰기 실패로 닫을 때 (온전한 부분이 남는 경우) 모두 |
| 패킷마다 하지 않는 이유 | `fsync` 는 디스크가 받았다고 답할 때까지 스레드를 막는다. 패킷은 초당 120 개이고 한 번에 수 ms 에서 수십 ms 가 걸릴 수 있어, 패킷마다 하면 저장 스레드가 따라가지 못한다. 구간마다 하면 기본 설정에서 180 초에 채널당 한 번이다 |
| 순서 | 구간 파일을 내리고 닫은 뒤에 색인 줄을 쓰고, 색인도 내린다. 색인이 가리키는 파일은 항상 디스크에 있다 (가리키는 대상을 먼저 내구화) |
| 폴더 | Linux 에서는 파일을 처음 내릴 때 그 폴더도 내린다. 새 파일의 이름은 폴더의 내용이라 파일만 내려서는 이름이 남는다는 보장이 없다. Windows 는 파일 핸들을 내리면 그 파일의 메타데이터도 함께 내려간다 |
| 내리지 못하면 | `ERROR` 로 남기고 파일은 닫아 색인에 적는다. 내용은 운영체제의 캐시에 남아 있으므로 버리지 않는다 |
| 보장하는 것 | 닫힌 구간 파일과 그 색인 줄은 전원이 끊겨도 남는다 |
| 보장하지 않는 것 | 쓰고 있던 구간은 운영체제가 아직 내리지 않은 뒷부분을 잃을 수 있다. 디스크 장치가 자체 캐시를 두고 내렸다고 거짓으로 답하는 경우는 막지 못한다 |
| 스레드 | 저장 스레드. 블로킹 호출이고 저장 스레드가 그 전용 스레드다 (P2) |
| 로그 | `segment closed` 줄에 내리는 데 걸린 시간 `sync_us` 를 싣는다 |

| 시간 | 계약 값 | 출처 | 측정 |
| --- | --- | --- | --- |
| 한 경계에서 네 채널을 내리는 시간의 합 | 패킷 큐가 차는 시간보다 짧을 것. 큐는 64 개이고 패킷은 초당 120 개이므로 0.53 초 | 큐의 상한 `queue.packets` 와 과제의 프레임 속도에서 계산 | 과제 조건의 1 시간 실행, 경계 20 개: Windows 46 ~ 233 ms (평균 131 ms), Linux PC 99 ~ 157 ms (평균 136 ms). 패킷 큐는 최대 32 까지 찼고 버림은 없다 (`docs/experiments` 32.1 절) |

### 4.18 그림 버퍼를 다시 쓴다

파일과 스트림을 읽는 `FfmpegReader` 는 그림마다 새 버퍼를 잡지 않고, 다 쓴 버퍼를 돌려받아 다시 쓴다 (`BufferPool`). 먼저 재고 효과가 있을 때만 넣기로 했고 (사용자 결정 2026-12-27), 잰 결과가 아래다 (`docs/experiments` 29 절).

그림 하나는 1920x1080 에서 3.1 MB, 3840x2160 에서 12.4 MB 다. 그림마다 새 버퍼를 잡으면 두 가지 비용이 든다.

| 비용 | 내용 | 잰 것 |
| --- | --- | --- |
| 페이지 폴트 | 운영체제에서 새로 받은 주소 범위의 페이지는 처음 쓸 때 커널에 들어가 0 으로 채운 물리 페이지를 받는다. 4 KiB 페이지로 3.1 MB 는 760 쪽, 12.4 MB 는 3,038 쪽이다. 다 쓴 범위를 운영체제에 돌려주면 다음 그림에서 되풀이한다 | Windows: 그림마다 761 번과 3,043 번. 쪽마다 한 번씩이다. Linux: 실행에 따라 0~45 번과 40~496 번. glibc 가 해제한 범위를 대부분 쥐고 있었다 |
| 두 번 쓰기 | `std::vector` 는 만들 때 전체를 0 으로 채운다. 그 위에 그림을 복사하므로 같은 메모리를 두 번 쓴다 | Linux 에서 폴트가 0 번인 실행도 새 버퍼가 1.76 ms, 다시 쓴 버퍼가 1.11 ms 였다 (1920x1080) |

버퍼를 다시 쓰면 페이지가 붙은 채로 남고 0 으로 채우는 일도 없다.

| 그림 하나를 버퍼에 담는 시간 (평균) | 새 버퍼 | `BufferPool` |
| --- | --- | --- |
| Windows PC, 1920x1080 | 0.78~0.86 ms | 0.29~0.31 ms |
| Windows PC, 3840x2160 | 2.98~3.05 ms | 1.19~1.30 ms |
| Linux PC, 1920x1080 | 1.76~2.12 ms | 1.30~1.31 ms |
| Linux PC, 3840x2160 | 8.83~12.20 ms | 4.21~4.22 ms |

네 스레드가 1/30 초마다 그림 하나씩을 담는 조건이다. 수집 프로그램 전체에서의 효과 (탈락, CPU) 는 이 표가 아니라 1 시간 실행과 4K 측정에서 본다.

| 항목 | 내용 |
| --- | --- |
| 책임 | 같은 크기의 바이트 버퍼를 빌려주고, 마지막 참조가 사라지면 돌려받는다 |
| 제공 | `acquire(byteCount)`: 그 크기의 버퍼. 내용은 정해져 있지 않으며 받은 쪽이 전부 덮어쓴다. `get_stats()`: 새로 잡은 수, 다시 쓴 수, 돌려받지 않고 놓은 수, 쉬는 버퍼 수 |
| 돌려받는 방법 | 버퍼는 `shared_ptr` 로 나간다. 참조가 0 이 되면 삭제자가 버퍼를 풀에 넣는다. 그림은 읽는 스레드에서 나가 캡처, 인코딩 스레드를 거치므로 마지막 참조가 어느 스레드에서 사라질지 정해져 있지 않다 |
| 겹쳐 쓰지 않는 근거 | 풀에 들어오는 것은 참조가 0 이 된 버퍼뿐이다. 누군가 쥐고 있는 그림은 다시 나가지 않는다 |
| 스레드 | 여러 스레드에서 부른다. 쉬는 버퍼 목록을 뮤텍스 하나로 지킨다. 잠근 동안 하는 일은 목록에서 포인터 하나를 넣거나 빼는 것이고, 채널마다 초당 30 번이다. 할당과 해제는 잠금 밖에서 한다 |
| 상한 (P5) | 쉬는 버퍼는 `idleLimit` 개까지 둔다. 넘으면 돌려받지 않고 메모리를 놓는다. 데이터를 버리는 것이 아니므로 로그는 남기지 않고 수만 센다 |
| 상한의 값 | 채널마다 `queue.frame_sets` + 미리 읽는 그림 수 (파일은 `capture.read_ahead_frames`, 스트림은 `capture.jitter_buffer_frames`) + 3. 한 채널에서 동시에 살아 있을 수 있는 그림 수다. 3 은 읽는 중, 캡처가 쥔 것, 인코딩 중인 것이다 (구현 가정). 기본 설정의 파일 채널은 15 개, 1920x1080 에서 47 MB 다 |
| 크기가 다른 요청 | 쉬는 버퍼의 크기가 다르면 그 버퍼를 놓고 새로 잡는다 |
| 풀보다 오래 사는 버퍼 | 삭제자는 풀을 약한 참조로 본다. 풀이 먼저 사라졌으면 버퍼는 그냥 해제된다 |
| 실패 | 메모리를 잡지 못하면 `std::bad_alloc`. 고치기 전의 `make_shared` 와 같다 |
| 적용하지 않은 곳 | 카메라 (`OpenCvCameraDevice`, `CcapCameraDevice`). 색 변환이 함께 있는 경로이고 그 경로에서는 재지 않았다 |
| 설정 키 | 없음. 상한은 위의 기존 키에서 계산한다 |

### 4.19 한 묶음의 채널들은 함께 인코딩한다

인코딩 단계는 검증을 통과한 묶음 하나의 그림들을 채널마다의 스레드에서 동시에 인코딩하고, 모두 끝난 뒤에 다음 묶음으로 간다 (`EncoderGroup`. 사용자 결정 2026-12-27: 함께 끝내기, 새 큐 없음). 고치기 전에는 인코딩 스레드 하나가 채널 0 부터 차례로 인코딩했다.

채널들의 인코더는 서로 상태를 나누지 않는다. 채널마다 인코더가 하나이고 입력 그림도 따로다. 순서대로 해야 할 이유가 없는 일을 한 스레드가 차례로 하면 묶음 하나에 드는 시간이 채널 수만큼 더해진다. 나눠서 동시에 하고 한 곳에서 모으는 구조 (fork-join) 로 바꾸면 묶음 하나의 시간은 가장 오래 걸린 채널의 시간이 된다.

| 항목 | 내용 |
| --- | --- |
| 책임 | 채널마다 인코더 하나와 스레드 하나를 쥐고, 한 묶음의 그림을 각자의 스레드에서 인코딩한 뒤 모두 끝나면 돌아온다 |
| 제공 | `encodeSet(jobs, outputs)`: 채널별 패킷. 하나라도 실패하면 false. `stop()`: 스레드를 끝냄. `flush(channel, output)`, `closeAll()`: 스레드를 끝낸 뒤 부르는 쪽 스레드에서 |
| 스레드 | 채널마다 1 개. 인코더는 그 스레드에서만 쓰인다. `IEncoder` 의 "한 스레드에서만" 이라는 조건을 스레드를 고정해 지킨다. 락을 쥔 채 인코딩하지 않는다 |
| 일을 넘기는 방법 | 큐가 없다. 채널마다 자리 하나에 이번 묶음의 일을 놓고 조건 변수로 깨운다. 부른 쪽은 남은 일이 0 이 될 때까지 기다린다. 자리가 하나뿐이라 쌓이지 않는다 (P5) |
| 순서 | 묶음은 한 번에 하나다. 채널 안에서 그림의 순서가 바뀌지 않는다. 패킷은 모두 끝난 뒤 채널 번호 순으로 패킷 큐에 넣는다. 고치기 전과 같은 순서다 |
| 밀릴 때 | 인코딩이 느리면 프레임 큐가 차고 가장 오래된 프레임을 버린다. 고치기 전과 같다 (4.4 절). 새 큐를 두지 않았으므로 지연이 숨을 곳이 늘지 않는다 |
| 실패 | 인코더가 false 를 돌려주거나 예외를 던지면 그 묶음의 `encodeSet` 이 false 다. 다른 채널의 일은 끝까지 기다린다. 인코딩 단계는 고치기 전처럼 예외로 끝난다. 스레드 밖으로 예외를 내보내지 않는다 |
| P3 | 일에 적힌 채널 번호가 범위 밖이거나 한 묶음에 두 번 나오면 아무것도 인코딩하지 않고 false |
| 설정 키 | 없음. `encoder.threads` (인코더 하나가 안에서 쓰는 스레드 수) 의 기본값은 그대로다. 0, 1, 2 를 재서 권장값을 `docs/experiments` 30 절에 적는다 (사용자 결정 2026-12-27) |

기다리는 스레드가 일하는 스레드보다 많아질 수 있다. `encoder.threads` 가 0 이면 x264 가 인코더마다 스레드를 여러 개 만들고, 채널 넷이 동시에 돌면 그 수가 코어 수를 넘는다. 스레드가 코어보다 많으면 문맥 전환이 늘 뿐 일은 빨라지지 않으므로 값을 재서 정한다.

잰 결과 (`docs/experiments` 30 절, 조건마다 60 초 한 번):

| 조건 | 차례로 | 함께 |
| --- | --- | --- |
| 1920x1080 넷, `encoder.threads` 1, Windows PC | 프레임 2,639 장 버림 | 버림 없음, 메모리 780 MB |
| 1920x1080 넷, `encoder.threads` 1, Linux PC | 프레임 4,144 장 버림 | 버림 없음, 메모리 845 MB |
| 1920x1080 넷, `encoder.threads` 0 | 버림 없음, 1,691 MB 와 2,338 MB | 버림 없음, 1,699 MB 와 2,338 MB |
| 4K 넷, `encoder.threads` 1, Windows PC | 프레임 3,729 장 버림 | 버림 없음, 메모리 1,498 MB |
| 4K 넷, `encoder.threads` 0, Linux PC (코어를 다 씀) | 묶음 306 개 저장, 놓친 눈금 783 | 묶음 516 개 저장, 놓친 눈금 1,426 |

- 인코더가 이미 여러 스레드를 쓰고 코어가 남으면 (`encoder.threads` 0 이나 2) 함께 인코딩해서 얻는 것이 없다. 얻는 것은 인코더마다 스레드 하나만 줄 수 있게 된 것이다. 그때 메모리가 절반 아래로 준다.
- 코어를 다 쓰는 장비에서는 잃는 자리가 프레임 큐에서 캡처 스레드로 옮겨 간다. 인코딩 스레드가 코어를 다 쓰면 캡처 스레드가 눈금에 깨어나지 못한다. 저장한 묶음은 같거나 많았지만, 이 구조가 부족한 CPU 를 메우지는 않는다.
- 채널 하나의 인코딩 시간은 줄지 않는다. Linux PC 에서 4K 하나에 스레드 하나는 함께 인코딩해도 따라가지 못했다.
- 권장: 1920x1080 넷은 `encoder.threads` 1. 기본값은 0 그대로다 (사용자 결정 2026-12-27).

### 4.20 눈금을 기다리는 방법은 설정으로 고른다

캡처 스레드가 눈금을 기다리는 방법은 두 가지이고 `capture.tick_wait` 로 고른다 (사용자 결정 2026-12-27). 기본값은 지금까지의 방법인 `spin` 이다. 스레드의 우선순위는 설정으로 바꾸지 않는다 (같은 결정).

기다리는 방법은 둘 중 하나를 치르는 선택이다. 잠들어 기다리면 (blocking) 그동안 코어를 쓰지 않지만, 깨어날 때 스케줄러가 스레드를 다시 코어에 올려야 한다. 그 시간은 타이머의 해상도와 그 순간 코어를 쓰고 있던 스레드에 달려 있고, 스레드마다 다르다. 코어를 쥔 채 기다리면 (busy waiting) 깨어나는 일이 없으므로 신호를 본 즉시 움직이지만, 기다리는 동안 그 코어는 다른 일을 하지 못한다. 기다리는 시간이 문맥 전환 한 번보다 짧을 때에만 쥐고 기다리는 쪽이 이득이라는 것이 스핀 락의 기준이다. 이 프로그램은 둘을 섞어 쓴다. 눈금 2 ms 전까지는 잠들고, 마지막 2 ms 만 쥐고 기다린다 (4.11 절).

| 값 | 캡처 스레드 | 신호 스레드 | 치르는 것 |
| --- | --- | --- | --- |
| `spin` (기본) | 눈금 2 ms 전에 깨어나 풀릴 때까지 코어를 쥐고 기다린다 | 눈금 2 ms 전에 캡처 스레드를 깨우고, 눈금까지 코어를 쥐고 기다렸다가 값 하나를 써서 푼다 | 눈금마다 스레드 (채널 수 + 1) 개가 2 ms 씩 코어를 쓴다. 30 fps 에서 스레드마다 코어의 6 % |
| `sleep` | 풀릴 때까지 조건 변수에서 잠든다 | 눈금 시각까지 잠들었다가 조건 변수로 모두를 깨운다 | 깨어나는 시간이 스레드마다 다르다. 그 차이가 채널 간 타임스탬프 차이에 그대로 들어간다 |

| 항목 | 내용 |
| --- | --- |
| 같은 것 | 눈금 하나에 한 번 풀림, 지나간 눈금은 내주지 않음, 준비되지 않은 채널을 `capture.release_wait_ms` 까지 기다림, 한도를 넘으면 빼고 풀고 셈, 정지하면 기다리던 스레드가 모두 깨어남 |
| 설정 키 | `capture.tick_wait`: `spin` (기본), `sleep`. 다른 값은 시작을 거절한다 |
| 락 | `sleep` 은 푸는 값을 락을 쥐고 바꾼 뒤 알린다. 락 없이 바꾸면 조건을 확인하고 잠들기 직전의 스레드가 알림을 놓친다 (lost wakeup) |
| 측정 | 두 값을 두 장비에서 쟀다 (`docs/experiments` 31 절). 아래 표 |
| 앞선 결정 | 2026-12-07 의 "스핀 실험은 하지 않는다" 는 결정을 이 결정 (2026-12-27) 이 바꿨다 |

잰 값은 다음과 같다. 1920x1080 넷, 240 초, 값마다 두 번이고 범위로 적었다.

| 장비 | `tick_wait` | 탈락 | 채널 간 최악 (us) | 눈금보다 늦은 최악 (us) | 평균 코어 |
| --- | --- | --- | --- | --- | --- |
| Windows PC | `spin` | 0 | 99~216 | 218~281 | 2.42 |
| Windows PC | `sleep` | 0 | 200~316 | 2,115~2,494 | 2.26~2.27 |
| Linux PC | `spin` | 0 | 8~12 | 14~20 | 7.11~7.13 |
| Linux PC | `sleep` | 0 | 127~131 | 247~254 | 6.84~6.85 |

- 이론이 말한 대로 나왔다. `sleep` 은 0.15~0.28 코어를 덜 쓰고, 그 값으로 깨어나는 시간을 치른다. 눈금보다 늦는 정도가 Linux PC 에서 열 배, Windows 에서 여덟 배 넘게 늘었다.
- 판정이 보는 채널 간 차이도 늘었지만 (Linux PC 12 us 에서 131 us) 허용값 2,000 us 안이다. 잰 범위에서는 `sleep` 도 탈락이 없다.
- 기본값은 `spin` 으로 둔다. 허용값까지의 여유가 더 크고, 드는 코어는 두 장비 모두 남는다. 코어가 모자라 인코딩이 밀리는 장비에서는 `sleep` 을 권한다. 부하가 큰 조건과 1 시간 실행으로는 `sleep` 을 재지 않았다.

### 4.21 탈락한 묶음을 버릴지 저장할지는 설정으로 고른다

판정에서 탈락한 묶음을 어떻게 할지는 `sync.rejected_set` 으로 고른다 (사용자 결정 2026-12-27). 기본값은 지금까지와 같은 `drop` 이다. 과제 3.3 의 "타임스탬프 검증 후 인코딩" 을 그대로 따른다.

`drop` 은 채널 하나의 문제를 모든 채널의 손실로 키운다. 채널 하나가 눈금을 놓치면 멀쩡한 나머지 채널의 그림도 버린다. 채널이 N 개이고 채널마다 눈금을 놓칠 확률이 p 이면 묶음을 잃을 확률은 1 - (1 - p)^N 이고, p 가 작을 때 N p 에 가깝다. 채널이 넷이면 한 채널일 때의 네 배다. 버릴지 말지는 데이터를 쓰는 쪽의 사정이다. 판정 (기준) 과 그 뒤의 처리 (정책) 를 나누어, 판정은 그대로 두고 처리만 고르게 한다.

`store` 는 검증되지 않은 데이터를 검증된 데이터와 같은 파일에 넣는다. 그래서 어느 눈금이 탈락했는지와 어느 채널이 저장되었는지를 반드시 함께 남긴다. 기록이 없으면 통과한 묶음과 구별할 수 없고, 채널이 빠진 눈금에서는 "모든 채널 파일의 k 번째 그림은 같은 눈금" 이라는 성질이 깨진 것을 알 수 없다.

| 항목 | 내용 |
| --- | --- |
| 설정 키 | `sync.rejected_set`: `drop` (기본), `store`. 다른 값은 시작을 거절한다 |
| `drop` | 탈락한 묶음은 인코딩하지 않는다. `unlocked.csv` 를 만들지 않는다 |
| `store` | 탈락한 묶음에 있는 채널의 그림을 인코딩해 저장하고, 묶음마다 `unlocked.csv` 에 한 줄을 쓴다 |
| `unlocked.csv` | 세션 폴더에 둔다. 열은 `tick, verdict, max_offset_us, stored_channels` (사용자 결정 2026-12-27) |
| `verdict` 의 값 | `offset_exceeded` (채널은 다 있으나 2 ms 를 넘음), `incomplete_set` (채널이 빠짐). 구현이 정한 이름이다 |
| `stored_channels` 의 값 | 인코딩한 채널 번호를 작은 것부터 `;` 로 이은 것. 예: `0;1;3`. 구분자는 구현이 정했다 |
| 저장하지 않는 것 | 채널 번호가 범위 밖이거나 겹치는 묶음, 눈금이 섞인 묶음 (`tick_mismatch`). 인코더에 넘길 수 없다 (P3). 줄도 쓰지 않는다 |
| 집계 | 판정의 집계 (`verified`, `locked`, `rejected`) 는 두 값에서 같다. 탈락했지만 저장한 묶음의 수는 `pipeline_status.unlockedStoredTotal` 과 인코딩 단계의 종료 로그에 있다. 상태 JSON 은 바뀌지 않는다 |
| 키프레임 | 구간의 첫 그림을 키프레임으로 만드는 일을 채널마다 따로 센다. 구간의 첫 눈금에 빠진 채널은 그 구간에서 처음 인코딩되는 그림이 키프레임이 된다 |
| 기록이 가는 길 | 인코딩 스레드가 판정 결과를 패킷 큐에 그 묶음의 패킷보다 먼저 넣고, 저장 스레드가 파일에 쓴다. 파일 쓰기는 저장 스레드에서만 한다 (P2). 새 큐는 없다. 패킷 큐가 넘치면 기록도 패킷처럼 버려지고 큐가 센다 (P5) |
| 디스크에 내리는 때 | 구간 파일을 닫을 때와 끝날 때 (4.17 절과 같은 때). 줄마다 내리면 채널 하나가 죽은 동안 초당 30 번 내리게 되어 저장 스레드가 밀린다 |
| 파일의 크기 | 모든 눈금이 탈락해도 한 줄이 40 바이트 안팎이라 한 시간에 4 MB 안팎이다. 상한은 두지 않았다 |

### 4.22 채널 수는 도는 채로 바꾼다

수집 중에 `set_channels` 를 받으면 파이프라인을 멈추지 않고 네 번째 채널 하나만 넣거나 뺀다 (사용자 결정 2026-12-27). 고치기 전에는 파이프라인 전체를 멈췄다가 다시 시작해서, 바뀌지 않는 세 채널도 정지와 시작 사이의 그림을 잃고 새 세션 폴더로 갈렸다. 수집기는 3 채널이나 4 채널만 받으므로 바뀌는 것은 언제나 마지막 채널 (번호 3) 하나다.

한 부분을 바꾸는 일이 그와 무관한 부분의 가용성을 해쳐서는 안 된다. 그러려면 바뀌는 시점을 모든 스레드가 같은 값으로 알아야 한다. 스레드마다 "지금부터" 를 따로 읽으면 어떤 눈금은 캡처 스레드가 세 채널로, 판정이 네 채널로 본다. 그래서 바꾸는 시각이 아니라 바꾸는 **눈금 번호**를 하나 정하고, 캡처, 신호, 묶음 조립, 판정, 인코딩이 모두 눈금 번호로 채널 수를 묻는다 (`ChannelPlan`). 눈금 번호는 프레임에 실려 단계를 따라가므로, 큐에 얼마나 밀려 있든 같은 눈금은 어디서나 같은 채널 수로 처리된다. 분산 시스템에서 설정을 바꿀 때 시각이 아니라 순번 (epoch) 으로 경계를 정하는 것과 같은 방법이다.

| 항목 | 내용 |
| --- | --- |
| 책임 (`ChannelPlan`) | 눈금 번호마다의 채널 수를 답한다. 바뀜은 "이 눈금부터 N 개" 로 적는다 |
| 경계 눈금 | 신호 스레드의 락 안에서 정한다: 지금 깨워 둔 눈금의 다음 눈금 (`TickTrigger::scheduleChannelCount`). 눈금 번호를 내주는 것은 신호 스레드 하나뿐이므로, 아직 누구에게도 내주지 않은 눈금을 틀림없이 고를 수 있는 곳도 그곳뿐이다. 신호 스레드는 눈금을 깨울 때 같은 락 안에서 그 눈금의 채널 수를 읽는다. 그래서 여유 눈금 같은 어림값이 없다. 앞의 바뀜과 같은 눈금이 되면 한 눈금 뒤로 민다 |
| 경계의 판정 | 경계 눈금의 묶음부터 새 채널 수로 판정한다 (사용자 결정 2026-12-27) |
| 뺄 때 | 채널 3 의 캡처 스레드는 경계 눈금을 기다리다가 "이 눈금에는 네 채널이 없다" 는 답을 받고 입력을 닫고 끝난다. 준비된 스레드로 세지 않으므로 신호 스레드는 경계부터 세 스레드만 기다린다. 인코딩 스레드는 경계 묶음을 만나면 채널 3 의 인코더 스레드를 끝내고 인코더가 쥔 패킷을 내보낸 뒤 인코더를 닫고 (`EncoderGroup::detach`), 저장 스레드에 "채널 3 의 파일을 닫아라" 를 패킷 큐로 보낸다 (`queued_packet::endOfChannel`). 저장 스레드는 그 파일을 닫고 색인에 적는다. 이 표시는 큐에 자리가 날 때까지 기다렸다가 넣는다 |
| 넣을 때 | 채널 3 의 입력을 새 캡처 스레드에서 열고 첫 그림을 쥔다 (웹캠은 몇 초 걸린다). 그동안 세 채널은 그대로 돈다. 첫 그림을 쥔 뒤에 경계 눈금을 정한다. 그 전에는 신호 스레드가 이 채널을 기다리지 않는다. 인코딩 스레드는 경계 묶음을 만나면 채널 3 의 인코더를 새로 열고 스레드를 붙인다 (`EncoderGroup::attach`). 첫 그림은 새 파일의 첫 키프레임이 된다. 앞서 빠졌던 채널이 다시 들어오면 인코더도 파일도 새것이다 |
| 넣기가 실패하면 | 입력이 열리지 않거나, 그림 크기나 첫 그림이 없거나, 입력이 예외를 던지면 경계를 정하지 않는다. 세 채널은 그대로 돈다. 실패를 기록하고 (P4), 주 스레드가 다음 순찰에서 알아채 (`takeChannelChangeFailure`) 제어 상태의 채널 수를 3 으로 되돌린다 (`channel_change_failed` 액션). 들어온 뒤의 실패는 다른 채널의 실패와 같이 수집을 끝낸다 |
| 바뀌지 않는 것 | 세션 폴더, 채널 0~2 의 파일과 인코더, 눈금 번호, 누적 집계. 명령과 상태 JSON 의 형식 |
| 바뀌는 것 | 수집 중의 `set_channels` 는 정지와 시작을 하지 않는다. 상태 JSON 의 `channels` 는 요청한 순간부터 새 채널 수다. 프레임 큐의 상한은 설정한 채널 수 (`capture.channels` 의 길이) 로 센다: `queue.frame_sets` × 설정한 채널 수 |
| 스레드와 락 | `ChannelPlan` 은 짧은 락 하나로 지킨다. 락을 쥔 채 기다리거나 입출력을 하지 않는다. 바뀜은 신호 스레드의 락을 쥔 채로만 적는다. 락의 순서는 신호 스레드의 락, 그 다음 `ChannelPlan` 의 락이고 반대 순서는 없다. 적는 스레드는 주 스레드 (뺄 때) 와 들어오는 채널의 캡처 스레드 (넣을 때) 다 |
| 상한 (P5) | 기억하는 바뀜은 8 개. 넘으면 가장 오래된 것을 잊는다. 그 눈금은 이미 처리가 끝났다 |
| P3 | 채널 수는 3 또는 4, 설정한 채널 수 이하. 그 밖은 거절한다. 같은 수는 할 일이 없다. 큐를 건너온 채널 번호는 쓰기 전에 그 눈금의 채널 수와 견준다: 빠진 채널의 그림이 든 묶음은 탈락시키고 저장하지도 않으며, 없는 채널의 닫기 표시는 거절하고 센다 |
| 한 번에 하나 | 넣은 채널이 첫 그림을 쥘 때까지는 다음 변경을 거절하고 기록한다 (`reason=change_in_progress`). 제어 상태는 수집기가 가진 채널 수로 되돌아간다 |
| 시작하는 중 | 입력을 여는 중이라 눈금이 아직 없으면, 주 스레드는 눈금이 시작될 때까지 기다렸다가 바꾼다. 시작이 실패했거나 정지 중이면 기다리지 않고 거절한다. 주 스레드는 `stop` 에서도 이렇게 기다린다 (4.10 절) |
| 빠진 채널의 스레드 | 빠진 채널의 캡처 스레드는 경계 눈금에서 끝난다. 그 자리에 다시 채널을 넣을 때 주 스레드가 그 스레드의 끝을 기다린다. 스레드 자리는 설정한 채널 수만큼만 있고 늘지 않는다 (P5) |
| 큐에 남은 것 | 바꾸는 순간 프레임 큐와 패킷 큐에 남아 있던 것은 그대로 처리된다. 묶음은 자기 눈금의 채널 수로 판정되므로, 경계 앞의 네 채널 묶음과 경계 뒤의 세 채널 묶음이 큐에 섞여 있어도 각각 온전한 묶음이다 |
| 멈춰 있을 때 | 고치기 전과 같다. 다음 시작이 그 채널 수로 시작한다 |

확인한 것과 하지 않은 것은 다음과 같다.

- 가짜 입력 넷으로 도는 중에 하나를 빼고 40 묶음을 더 저장했다. 탈락이 늘지 않았고, 세션 폴더는 하나였고, 채널 0~2 의 패킷 수는 고정된 묶음 수와 같았다. 빠진 채널의 파일은 실행이 끝나기 전에 닫혀 색인에 올랐고 온전히 해독됐다.
- 가짜 입력 셋으로 도는 중에 여는 데 400 ms 걸리는 입력을 넣었다. 여는 동안 세 채널이 묶음을 6 개 넘게 더 저장했고, 들어온 채널의 첫 파일은 키프레임으로 시작했다.
- 열리지 않는 입력과 첫 읽기에서 예외를 던지는 입력을 넣었다. 세 채널은 그대로 돌았고, 실패가 한 번 보고됐고, 그 뒤에 넣은 정상 입력은 들어왔다.
- 빼자마자 다시 넣기를 `spin` 과 `sleep` 두 값으로 했다. 거절 조건 여섯 가지 (시작 전, 3 미만, 자리 없음, 입력 없음, 넣는 중, 정지 뒤), 시작하는 중의 변경, 넣는 중의 정지를 시험했다.
- 실제 파일 입력으로 `CollectorController` 를 4, 3, 4 로 바꿨다. 세션 폴더는 하나였다.
- 서버와 브로커를 거친 `set_channels` 명령으로, 네 번째 채널을 파일, 웹캠, RTSP 스트림으로 바꿔 가며 3, 4, 3, 4 로 바꿨다 (Linux PC, `docs/experiments` 32.3 절). 세 번 모두 세션 폴더는 하나였고 나머지 세 채널은 묶음을 잃지 않았다. Windows 에서도 웹캠과 RTSP 스트림으로 같은 것을 했다. 웹캠 실행의 탈락 1 개는 카메라가 그림을 늦게 준 것이다.

### 4.23 디스크 사용률이 한도에 이르면 저장을 멈춘다

디스크가 가득 차기 전에 저장을 멈춘다 (사용자 결정 2026-12-28). 한도는 사용률 90 % 이고 `storage.disk_usage_stop_percent` 로 바꾼다. 멈추는 것은 저장뿐이고 수집, 판정, 상태 보고는 계속한다 (같은 결정, 4.16 절의 "저장만 멈춤" 과 같은 방향).

가득 찬 디스크는 이 프로그램만의 문제가 아니다. 같은 디스크를 쓰는 다른 프로세스와 운영체제도 쓰지 못하게 되고, 파일 시스템은 빈 자리가 적을수록 조각이 늘어 느려진다. 공유 자원은 바닥나기 전에 쓰는 쪽이 스스로 물러서야 하고 (admission control), 그 기준은 자원이 바닥난 때 (`ENOSPC`) 가 아니라 그 앞의 수위 (high watermark) 여야 한다. 4.16 절의 실패 처리는 그대로 남는다. 한도는 디스크가 차는 것을 막고, 실패 처리는 그 밖의 이유로 쓰기가 실패할 때를 맡는다.

| 항목 | 내용 |
| --- | --- |
| 책임 (`DiskGuard`) | 새 파일을 열어도 되는지 답한다. 사용률이 한도 이상인 것을 한 번 보면 그 뒤로는 계속 안 된다고 답한다 |
| 사용률 | (전체 크기 - 이 프로세스가 쓸 수 있는 빈 자리) / 전체 크기 를 퍼센트로 내고 소수는 버린다. 저장 폴더가 있는 디스크의 값이다. `df` 의 `Use%` 는 올림이라 1 이 클 수 있다. 구현이 정한 식이다 |
| 설정 키 | `storage.disk_usage_stop_percent`: 0~100, 기본 90. 0 은 한도를 끈다. 그 밖의 값은 시작을 거절한다 (사용자 결정 2026-12-28) |
| 확인하는 때 | 구간 파일을 열기 직전 (사용자 결정 2026-12-28). 비디오는 채널마다, 센서 파일도 같다. 쓰고 있던 구간은 끝까지 쓴다. 그래서 한도를 넘어 쓰는 양은 구간 하나의 크기까지다 |
| 멈춘 뒤 | 새 파일을 열지 않는다. 패킷과 센서 행은 버리고 센다 (`write_failures`). 상태 JSON 의 `storing` 이 false 가 된다. 키프레임을 요청하지 않는다. 다시 저장하지 않을 것이기 때문이다 |
| 다시 저장 | 저절로는 하지 않는다 (사용자 결정 2026-12-28). `stop` 뒤의 `start` 가 사용률을 다시 본다. 한도 근처에서 저장이 켜졌다 꺼졌다 하는 것 (thrashing) 을 이것으로 없앤다 |
| 시작할 때 이미 한도 이상이면 | 수집은 시작하고 저장은 처음부터 하지 않는다. 세션 폴더와 색인 파일은 만들어진다 |
| 사용률을 읽지 못하면 | 저장을 막지 않는다. 경고를 한 번 남긴다. 읽지 못한다는 이유로 멈추면 한도가 가용성을 해친다. 구현이 정한 것이다 |
| 로그 | 멈출 때 `ERROR` 한 줄 (`storing stopped reason=disk_usage`, 사용률과 한도). 채널마다와 센서에서 한 줄씩이다 |
| 스레드와 락 | 저장 스레드와 센서 스레드가 함께 쓴다. 상태는 `std::atomic<bool>` 하나이고 한 번 켜지면 꺼지지 않으므로 락이 필요 없다. 사용률을 읽는 호출은 블로킹이고 두 스레드 모두 파일 입출력의 전용 스레드다 (P2) |
| 큐 | 없음 |
| 수명 | `start` 마다 새로 만든다. 파이프라인과 센서 수집이 함께 쥔다 |

확인한 것 (Linux PC, 2026-12-28, `docs/experiments` 33.2 절): 메모리 디스크를 89 % 까지 채우고 한도 90 으로 돌렸다. 세 번째 구간을 열 때 네 채널과 센서가 모두 `storing stopped reason=disk_usage usage_percent=90 limit_percent=90` 을 남기고 멈췄다. 그 뒤 50 초 동안 빈 자리는 789 MB 에서 줄지 않았고, 수집은 묶음 2,100 개까지 놓친 눈금 없이 이어졌다. 자리를 비우고 `stop`, `start` 를 보내자 새 세션은 처음부터 저장했다. Windows 에서는 1 GB NTFS 가상 디스크로 같은 실행을 했다 (2026-12-29, 33.3 절): 세 번째 구간을 열 때 `usage_percent=91` 로 멈췄고, 빈 자리는 89 MB 에서 줄지 않았고, 수집은 묶음 2,114 개까지 놓친 눈금 없이 이어졌고, `stop`, `start` 뒤에 새 세션이 처음부터 저장했다.

## 5. Safety and Security Design

- 기구를 움직이는 출력이 없으므로 안전 상태 기계는 해당 없음.
- 제어 명령은 `video/control` 로만 받는다. 모르는 명령과 범위를 벗어난 값은 거절하고 이유를 기록한다.
- 브로커와 서버에 계정을 쓰지 않으므로 설정 파일에 비밀 값이 없다 (사용자 확인 2026-11-29).
- 서버와 브로커의 연결에는 TLS 를 쓸 수 있다 (사용자 결정 2026-11-28, 범위는 2026-11-30). 주소가 `https://` 또는 `ssl://` 이면 TLS, `http://` 또는 `tcp://` 이면 평문이다. 평문 경로를 먼저 완성하고 TLS 를 그 위에 얹었다.
- 검증은 서버 쪽 인증이다. 수집기와 서버는 상대의 인증서를 CA 파일 (`tls.ca_file`, `--tls-ca`) 로 확인하고, 인증서의 이름을 주소의 호스트와 맞춰 본다. 어느 하나라도 틀리면 연결하지 않고 전송 실패로 기록한다. 수집기 쪽 인증서와 계정은 쓰지 않는다.
- 인증서는 `tools/make_test_certs.sh` 가 만드는 시험용 자체 서명 CA 의 것이다. 개인 키는 저장소에 넣지 않는다 (`certs/` 는 `.gitignore`). 단위 시험은 인증서를 실행 중에 임시 폴더에 만들어 쓴다.
- 서버가 인증서나 키를 읽지 못하면 시작하지 않는다. 인증서만 있거나 키만 있는 실행 인자는 거절한다.

## 6. Communication Protocols

| Protocol | Layout | Used by | 상태 |
| --- | --- | --- | --- |
| 상태 JSON | 아래 표. 과제 3.4 의 예시에 필드를 더한 것 (사용자 결정 2026-11-29) | HTTP POST `/status`, MQTT `video/status` | HTTP 구현됨 |
| 제어 JSON | `{"command":"start"}`, `{"command":"stop"}`, `{"command":"set_channels","count":3}` | HTTP POST `/control`, MQTT `video/control` | 구현됨 |
| 서버 API | `docs/openapi.yaml` | `status_server` | 구현됨 |
| 센서 CSV | 한 행에 `no,time,temperature,humidity,acceleration` (사용자 결정 2026-11-28, 2026-11-29). 입력에서는 `no` 가 숫자인지와 `time` 이 1~32 자인지만 보고 `time` 은 쓰지 않는다. 재생은 읽는 주기를 따른다. `#` 주석과 머리 행은 건너뜀. 행 길이 상한 256. 저장할 때는 `no` 가 세션 동안 이어지고 `time` 은 현지 시각, 값은 소수 둘째 자리 | `CsvSensorSource`, `SensorFileWriter` | 구현됨 |

상태 JSON 의 필드는 다음과 같다. 받는 쪽은 모든 필드의 형과 범위를 검사하고, 맞지 않으면 이유와 함께 거절한다 (`parseStatusJson`).

| 필드 | 형 | 정의 | 받을 때의 검사 |
| --- | --- | --- | --- |
| `collector_id` | 문자열 | 설정 파일의 수집기 이름 | 영문자, 숫자, `_`, `-` 로 1~64 자 |
| `timestamp` | 문자열 | 상태를 만든 현지 시각 | `YYYY-MM-DD HH:MM:SS.mmm` |
| `state` | 문자열 | `running` 또는 `stopped` | 두 값 중 하나 |
| `target_fps` | 정수 | 설정한 공통 프레임 속도 | 20~30 |
| `channel_status[]` | 배열 | 채널마다 하나 | 3~4 개 |
| `channel_status[].id` | 정수 | 채널 번호. 0 부터 | 0~3 |
| `channel_status[].fps` | 소수 1 자리 | 직전 상태 뒤에 캡처한 프레임 수를 경과 시간으로 나눈 값 | 0~1000 |
| `channel_status[].queue_length` | 정수 | 그 채널의 인코딩 대기 프레임 수 | 음이 아닌 정수 |
| `channel_status[].storing` | 불 | 그 채널이 지금 파일에 쓰이고 있으면 true. 쓰기가 실패한 뒤 다시 저장될 때까지 false (4.16 절, 사용자 결정 2026-12-27) | 불. 없으면 true 로 읽는다 |
| `channel_status[].write_failures` | 정수 | 시작한 뒤 그 채널에서 저장하지 못한 패킷 수 (사용자 결정 2026-12-27) | 음이 아닌 정수. 없으면 0 으로 읽는다 |
| `sync_status.max_offset_ms` | 소수 2 자리 | 직전 상태 뒤의 채널 간 시각 차이 최악값 | 0 이상 |
| `sync_status.locked` | 불 | 직전 상태 뒤에 검증한 묶음이 있고 탈락이 없으면 true | 불 |
| `sensor_status` | 객체 또는 null | 가장 최근 센서 표본. 소수 2 자리. 없으면 null | 숫자 셋 또는 null |
| `stored_files` | 문자열 배열 | 최근에 닫은 파일. `세션 폴더/파일` 형태이고 오래된 것부터. 많아야 16 개 (과제 3.6, 사용자 결정 2026-11-29). 쓰는 중인 파일은 들어가지 않는다 | 16 개 이하, 각 1~255 자 |
| `rejected_sets` | 정수 | 시작 이후 인코딩하지 않은 묶음 수. 2 ms 초과와 불완전한 묶음을 합침 | 음이 아닌 정수 |
| `dropped_frames` | 정수 | 시작 이후 프레임 큐가 가득 차 버린 프레임 수 | 음이 아닌 정수 |
| `dropped_packets` | 정수 | 시작 이후 패킷 큐가 가득 차 버린 패킷 수 | 음이 아닌 정수 |

소수는 그 자리에서 반올림한 수다. JSON 의 숫자이므로 끝의 0 은 쓰지 않는다. 24.50 은 `24.5` 로 나간다.

서버의 응답은 다음과 같다 (사용자 결정 2026-11-29).

| 요청 | 응답 |
| --- | --- |
| `POST /status` | 200 `{"result":"ok"}`. 형식 오류는 400 `{"error":"..."}`. 이력에 쓰지 못하면 500 `{"error":"history write failed"}` |
| `GET /status` | 200 과 마지막으로 받은 상태에 `received_at` 을 더한 것. 받은 적이 없으면 404 |
| `GET /status/history?limit=N` | 200 `{"count":n,"statuses":[...]}`. 최신순이고 항목은 `GET /status` 의 형식과 같다. 받은 적이 없으면 빈 목록. `limit` 는 1~1000, 없으면 20 이고 벗어나면 400. `--db` 없이 시작한 서버는 503. 읽지 못하면 500 |
| `POST /control` | 200 `{"result":"published"}`. 형식 오류는 400. 브로커에 발행하지 못하면 503 |

상태 이력은 사용자 결정 2026-12-06 이다. 받은 상태를 모두 남기고, `GET /status` 는 그대로 두고, 조회는 새 경로로 내준다. 이력을 켜는 것은 서버의 실행 인자 `--db <file>` 이고, 없으면 지금까지처럼 마지막 상태만 메모리에 둔다. `limit` 의 기본값 20 과 최대 1000, 행의 상한 100,000 은 구현이 정한 값이다.

## 7. Failure Detection and Recovery

| Peer | Detection | Recovery | 상태 |
| --- | --- | --- | --- |
| 네트워크 스트림 | 열기 5 초, 읽기 3 초, 프레임 정지 3 초 (사용자 결정 2026-11-11). 스트림의 끝도 끊김으로 본다 | 연결을 닫고 2 초 뒤 재접속. 그동안 `read()` 는 `retry` 로 답하고 실행은 계속된다. 그 채널이 빠진 묶음은 `incomplete_set` 으로 탈락. 처음 열 때의 실패는 설정 오류로 보고 실행을 끝낸다. 돌아온 스트림의 크기가 처음과 다르면 받지 않고 다시 시도한다 | 구현됨 |
| 상태 서버 | 연결 3 초, 응답 3 초 안에 200 이 오지 않음 (사용자 결정 2026-11-28) | 10 초 뒤에 최신 상태로 한 번 재시도. 그 뒤에는 정상 주기. 전송마다 새 연결을 열므로 서버가 돌아오면 다음 전송부터 닿음 | 구현됨 |
| 상태 이력의 파일 (서버) | 시작할 때 열지 못함. 실행 중에 쓰기나 읽기가 실패함. 다른 프로세스가 잠근 파일은 2 초까지 기다린다 (구현이 정한 값) | 열지 못하면 서버가 시작하지 않는다. 쓰지 못한 상태는 마지막 상태로는 보관하고 보낸 쪽에 500 으로 답한다. 수집기는 실패로 세고 10 초 뒤에 최신 상태로 다시 보낸다. 읽지 못한 조회는 500 | 구현됨 |
| 수집기 (서버 쪽에서) | 읽을 수 없는 상태나 명령 | 400 으로 거절하고 이유를 기록. 가지고 있던 상태는 유지 | 구현됨 |
| MQTT 브로커 | 연결 시도가 3 초 안에 끝나지 않음, keepalive 20 초 (사용자 결정 2026-11-29) | 다시 연결한다. 기다림은 2 초에서 시작해 실패할 때마다 두 배, 최대 30 초. 연결되면 2 초로 돌아간다. 연결될 때마다 구독을 다시 건다. 끊긴 동안의 발행은 바로 실패한다 | 구현됨 |
| 브로커의 응답 | 발행 뒤 3 초 안에 확인이 오지 않음 (구현의 가정. HTTP 응답 제한과 같은 값) | 수집기는 10 초 뒤 재시도 한 번, 서버는 503 응답 | 구현됨 |
| 센서 CSV | 행 해석 실패 | 그 행을 건너뛰고 누적 수를 기록 | 구현됨 |
| 영상 파일 쓰기 | 열기 실패, 쓰기가 다 쓰지 못함 (`SegmentWriter`, 4.16 절) | 그 파일을 닫고, 다음 키프레임부터 새 파일로 다시 쓴다. 채널을 빼거나 수집을 멈추지 않는다. 그동안의 패킷은 버리고 채널별로 센다 | 구현됨 |
| 센서 파일 쓰기 | 열기 실패, 머리 행이나 행을 다 쓰지 못함 (`SensorFileWriter`, 4.16 절) | 쓰다 만 행은 잘라 내고 그 행을 버리고 센다. 다음 행에서 다시 쓴다. 센서 읽기와 상태 보고는 계속한다 | 구현됨 |
| 디스크 사용률 | 구간 파일을 열기 직전에 읽은 사용률이 `storage.disk_usage_stop_percent` 이상 (`DiskGuard`, 4.23 절) | 새 파일을 열지 않는다. 패킷과 센서 행은 버리고 센다. 수집은 계속한다. `stop` 뒤의 `start` 까지 다시 저장하지 않는다 | 구현됨 |
| 웹캠의 되풀이된 그림 | 직전 그림과 바이트가 모두 같음 (`WebcamVideoSource`, 4.14 절) | 그대로 내주고 수를 센다. 묶음은 통과한다 (사용자 결정 2026-12-12: 세어서 로그에만 남긴다). 상태 JSON 에는 넣지 않는다. 로그 `repeated picture` 에 누적 수를 1 초에 한 번까지 남기고 닫을 때 합계를 남긴다 (사용자 결정 2026-12-13) | 구현됨 |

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

- 장치 태그: `app config bus loop capture sync encode store sensor status mqtt server test`. `status` 는 상태 전송 스레드의 줄이고 HTTP 와 MQTT 어느 쪽으로 보내든 같다. 어느 쪽인지는 본문의 `sender=` 가 말한다
- 분류 태그: `LIFE CFG NET TX RX CMD STAT HW PROT SYS TEST`
- 콘솔과 파일에 함께 쓴다. 파일은 실행한 곳의 `logs/collector.log`, `logs/status_server.log` 이고 줄마다 날짜가 붙는다.
- 파일은 크기로 돌려 쓴다. 5 MiB 가 차면 다음 파일로 넘기고 3 개까지 둔다 (사용자 결정 2026-11-30). 로그가 디스크를 15 MiB 넘게 쓰지 않는다. 처음에 정했던 시간별 파일 방식을 이것으로 바꿨다.
- 파일을 열 수 없으면 콘솔만으로 계속하고 그 사실을 한 줄로 남긴다. 컨테이너 안의 서버가 그렇다.
- 기록마다 파일에 바로 내보낸다. 분당 몇 줄이라 비용이 없고, 비정상 종료 때 잃는 줄이 없다.

## 9. Configuration

설정은 JSON 파일 하나다 (사용자 결정 2026-11-29). `collector --config <file>` 로 읽는다. 없는 키는 기본값을 쓰고, 모르는 키가 있으면 그 이름 (`unknown key capture.decoder_thread`) 을 적고 시작을 거절한다 (사용자 결정 2026-12-27). 모르는 키를 무시하면 철자가 틀린 키가 기본값으로 돌아가는데 아무 표시가 없다. 잘못된 입력은 가장 이른 경계에서 드러내야 하고 (fail-fast), 측정 도구에서는 의도한 설정으로 돌았는지가 결과의 전제다. 검사는 최상위, 절, 채널 항목, 센서 범위의 네 단계에 모두 적용하고 대소문자를 구분한다. 모든 값은 범위를 검사한 뒤에 받아들인다. 예시는 `config/collector.example.json` 이다.

| 키 | 기본값 | 허용 범위 |
| --- | --- | --- |
| `collector_id` | `collector01` | 영문자, 숫자, `_`, `-` 로 1~64 자 |
| `capture.fps` | 30 | 20~30 (과제 개요) |
| `capture.decoder_threads` | 1 | 1~64. 측정으로 정함 (`docs/experiments` 16.3 절): 1 개로 1080p 를 초당 440 프레임 해독하고, 더 늘려도 CPU 와 탈락은 같고 메모리만 는다 |
| `capture.release_wait_ms` | 8 | 0~16. 눈금 시각에 준비되지 않은 채널을 기다리는 한도. 0 은 기다리지 않음 |
| `capture.tick_wait` | `spin` | `spin`, `sleep`. 캡처 스레드가 눈금을 기다리는 방법 (4.20 절) |
| `capture.read_ahead_frames` | 4 | 0~8. 파일 채널이 눈금보다 앞서 해독해 두는 프레임 수. 0 은 미리 읽지 않음. 기본값은 사용자 결정 2026-12-01. 상한 8 은 사용자 결정 2026-12-06 이다. 처음에는 16 이었다. 메모리는 쟀다: 1080p 네 채널에서 한 장 늘릴 때마다 11.9 MB, 8 장이면 94 MB, 16 장이면 190 MB 가 는다 (`docs/experiments` 10 절). 파일 읽기에서 본 가장 긴 지연은 0.05 초로 두 장이 안 된다. 8 장 (0.27 초분) 을 넘겨야 할 측정이 없어서 내렸다 |
| `capture.jitter_buffer_frames` | 3 | 0~8. 웹캠과 스트림 채널이 내주기 전에 쥐고 있는 프레임 수. 0 은 쥐지 않음. 기본값과 키는 사용자 결정 2026-12-06. 상한 8 은 미리 읽기의 상한과 맞춘 값이다. 한 장마다 그 채널의 영상이 한 눈금 늦게 저장된다 (4.13 절, `docs/experiments` 13 절) |
| `capture.channels[]` | 없음. 필수 | 3~4 개 (과제 개요). `type` 은 `file`, `webcam`, `network`. `path` 필수. 웹캠의 `path` 는 장치 번호 0~63. Linux 에서 번호 N 은 두 라이브러리 모두 장치 파일 `/dev/videoN` 을 가리킨다 (사용자 결정 2026-12-22). 네트워크의 `path` 는 `rtsp://` 또는 `http://` 주소, 1024 자 이하. `loop` 는 파일 전용. `backend` 는 웹캠 전용이고 `opencv` (기본값) 또는 `ccap`: 카메라를 읽는 라이브러리를 고른다. 두 시스템의 측정 뒤에도 기본값은 `opencv` 로 둔다 (사용자 결정 2026-12-24, 과제 3.1 이 OpenCV `VideoCapture` 를 지정). 다른 값과 웹캠이 아닌 채널의 `backend` 는 거절. 사용자 결정 2026-12-06. 측정은 `docs/experiments` 18 절 |
| `encoder.backend` | `x264` | `x264` (libx264 를 직접 부름) 또는 `ffmpeg` (같은 libx264 를 libavcodec 을 거쳐 부름). 다른 값은 거절. 두 구현의 계약 (Annex B, IDR 마다 SPS 와 PPS, 눈금을 pts 로, 요청한 그림을 IDR 로) 은 같다. 사용자 결정 2026-12-06. 측정은 `docs/experiments` 19 절 |
| `encoder.preset` | `veryfast` | x264 의 preset 이름 |
| `encoder.zerolatency` | false | |
| `encoder.threads` | 0 (인코더가 정함) | 0~64 |
| `storage.output_dir` | `output` | |
| `storage.segment_seconds` | 180 | 1~86400 |
| `storage.cut_mode` | `force_keyframe` | `force_keyframe`, `plain_cut` |
| `storage.disk_usage_stop_percent` | 90 | 0~100. 디스크 사용률이 이 값 이상이면 새 파일을 열지 않는다. 0 은 끔 (4.23 절) |
| `queue.frame_sets` | 8 | 1~1024 |
| `queue.packets` | 64 | 1~65536 |
| `queue.backend` | `mutex` | `mutex`, `lock_free`. 프레임 큐와 패킷 큐의 구현 (4.15 절) |
| `sync.rejected_set` | `drop` | `drop`, `store`. 판정에서 탈락한 묶음을 버릴지 저장할지 (4.21 절) |
| `shutdown.drain_limit_ms` | 30000 | 0~600000. 0 은 제한 없음 |
| `status.server_url` | 비어 있음. 상태를 보내지 않음 | `http://host[:port]` 또는 `https://host[:port]`. 경로와 다른 스킴은 거절 |
| `status.http_client` | `curl` | `httplib` (cpp-httplib) 또는 `curl` (libcurl). 다른 값은 거절. 상태를 HTTP 로 보내는 구현을 고른다. 두 구현의 계약 (전송마다 새 연결, 200 만 성공, 연결 한도 + 응답 한도 안에 끝남, `https` 는 `tls.ca_file` 과 호스트 이름으로 검증) 은 같다. 사용자 결정 2026-12-06. 기본값은 2026-12-24 에 `httplib` 에서 `curl` 로 바꿨다 (사용자 결정): 전송 한 번이 Windows 에서 10.86 ms 대 0.348 ms, Linux 에서 0.101 ms 대 0.113 ms 이고 수집 결과는 같다 (`docs/experiments` 21.3, 22, 24.1, 24.4 절) |
| `status.period_s` | 20 | 20~30 (과제 3.4) |
| `status.connect_timeout_ms` | 3000 | 1~60000 |
| `status.read_timeout_ms` | 3000 | 1~60000 |
| `status.retry_delay_s` | 10 | 1 이상, `status.period_s` 미만 |
| `mqtt.broker_url` | 비어 있음. MQTT 를 쓰지 않음 | `tcp://host[:port]` (기본 1883) 또는 `ssl://host[:port]` (기본 8883) |
| `mqtt.client_id` | `collector_id` 와 같음 | 영문자, 숫자, `_`, `-` 로 1~64 자 |
| `mqtt.status_topic` | `video/status` (과제 3.5) | 1~128 자. 와일드카드와 공백은 거절 |
| `mqtt.control_topic` | `video/control` (과제 3.5) | 1~128 자. 와일드카드와 공백은 거절. 상태 토픽과 달라야 함 |
| `tls.ca_file` | 비어 있음 | `status.server_url` 이 `https` 이거나 `mqtt.broker_url` 이 `ssl` 이면 필수 |
| `sensor.type` | `simulated` | `simulated`, `csv` |
| `sensor.path` | 비어 있음 | `csv` 일 때 필수 |
| `sensor.loop` | true | `csv` 전용. 파일 끝에서 처음으로 |
| `sensor.period_ms` | 100 | 10~60000 |
| `sensor.seed` | 1 | `simulated` 전용. 음이 아닌 정수 |
| `sensor.temperature.min`, `.max` | -40, 85 | `simulated` 전용. min <= max, 크기 1e6 이하 |
| `sensor.humidity.min`, `.max` | 0, 100 | 위와 같음 |
| `sensor.acceleration.min`, `.max` | -19.6, 19.6 | 위와 같음 |
 벤치마크 뒤에 다시 정한다 (사용자 결정 2026-11-29). 허용 범위의 상한은 오타가 수천 개의 스레드나 큐가 되는 것을 막으려고 구현이 정한 값이다. `--duration <초>` 는 그 시간이 지나면 정지를 요청한다. 측정과 시연에 쓴다.
 출처는 다음과 같다.

| 항목 | 기본값 | 출처 |
| --- | --- | --- |
| 센서를 읽는 주기 | 100 ms | 사용자 결정 2026-11-28 |
| 모의 센서의 온도 범위 | -40 ~ 85 °C | 사용자 결정 2026-11-28 |
| 모의 센서의 습도 범위 | 0 ~ 100 %RH | 사용자 결정 2026-11-28 |
| 모의 센서의 가속도 범위 | -19.6 ~ 19.6 m/s² | 사용자 결정 2026-11-28 |
| 센서 값의 표기 | 소수점 둘째 자리까지 | 사용자 결정 2026-11-28 |
| 네트워크 입력의 열기, 읽기, 재접속, 프레임 정체 제한 시간 | 5000, 3000, 2000, 3000 ms | 사용자 결정 2026-11-11 |
| 기본 채널 수, fps | 4, 30 | 사용자 결정 2026-11-28 |
| 파일 분할 간격 | 180 초 | 사용자 결정 2026-11-28 |
| 상태 전송 주기 | 20 초 | 사용자 결정 2026-11-28 |
| HTTP 연결, 응답 제한 시간 | 각 3 초 | 사용자 결정 2026-11-28 |
| 상태 전송 실패 뒤의 재시도 | 10 초 뒤에 한 번. 그 뒤에는 정상 주기로 돌아감 | 사용자 결정 2026-11-28 |
| 정지할 때 남은 항목을 저장하는 데 허용할 시간 | 30 초 | 사용자 결정 2026-11-28 |
| 수집기 식별자의 필드 이름 | `collector_id` | 사용자 결정 2026-11-28 |
| 채널 수 변경 명령 | `{"command":"set_channels","count":3}` | 사용자 결정 2026-11-28 |
| 저장 폴더와 파일 이름 | `{collector_id}_{YYYYMMDD_HHMMSS}/ch{N}_{YYYYMMDD_HHMMSS}.h264`, `sensor_{YYYYMMDD_HHMMSS}.csv`, `index.csv`. 현지 시각, 채널별 폴더 없음 | 사용자 결정 2026-11-28 |
| TLS 인증서 | 시험용 자체 서명 인증서 | 사용자 결정 2026-11-28 |
| 상태 전송의 설정 키 (`status.*`) | 위의 표 | 사용자 결정 2026-11-29 |
| 상태 JSON 의 필드와 기준 | 6 절의 표 | 사용자 결정 2026-11-29 |
| 묶음이 없던 주기의 `sync_status` | 0.00 과 false | 사용자 결정 2026-11-29 |
| 시각 문자열 (`timestamp`, `received_at`, 센서 CSV 의 시각) | 현지 시각 `YYYY-MM-DD HH:MM:SS.mmm` | 사용자 결정 2026-11-29 |
| 상태 서버의 포트와 실행 인자 | 8080, `status_server --port <port>` | 사용자 결정 2026-11-29 |
| 상태 이력의 파일 | 서버의 실행 인자 `--db <file>`. 없으면 이력 없음. `compose.yaml` 은 볼륨 `server-data` 의 `/data/status_history.db` | 사용자 결정 2026-12-06 |
| 서버의 응답 코드와 본문 | 6 절의 표 | 사용자 결정 2026-11-29 |
| MQTT 설정 키 (`mqtt.*`). 토픽도 설정으로 | 위의 표 | 사용자 결정 2026-11-29 |
| MQTT 상태 발행 | HTTP 와 같은 주기에 같은 상태, QoS 1 | 사용자 결정 2026-11-29 |
| 브로커 연결 | 연결 제한 3 초, 재접속 2~30 초 증가, keepalive 20 초 | 사용자 결정 2026-11-29 |
| `start`, `stop` 의 동작 | 프로세스는 유지, 파이프라인만 | 사용자 결정 2026-11-29 |
| 상태에 싣는 저장 파일 목록 | `stored_files`, 최근 16 개 | 사용자 결정 2026-11-29 |
| MQTT 브로커 | Eclipse Mosquitto 2.0.22 컨테이너 | 사용자 결정 2026-11-29 |
| 센서 설정 키 (`sensor.*`). 값 범위도 설정으로 | 위의 표 | 사용자 결정 2026-11-29 |
| 저장하는 센서 CSV 의 `no` | 세션 동안 이어짐 | 사용자 결정 2026-11-29 |
| 제어 명령 큐의 상한 | 10 | 사용자 결정 2026-11-29 |
| 상태 서버의 작업 스레드, 대기 연결, keep-alive 시간 | 4, 10, 2 초 | 실험 `docs/experiments` 1 절. keep-alive 유지는 사용자 결정 2026-11-29 |
| 눈금을 푸는 신호가 채널을 기다리는 한도 | 8 ms | 실험 `docs/experiments` 2 절 |
| 설정 키 `capture.release_wait_ms` | 유지 | 사용자 결정 2026-11-30 |
| 쓰지 않는 `src/core` 의 이벤트 루프 클래스와 libuv | 코드와 라이브러리를 빼고 경과를 `docs/experiments` 28 절에 남김 | 사용자 결정 2026-12-27. 그 전에는 그대로 두었다 (사용자 결정 2026-11-30) |
| 로그 파일 | 5 MiB 파일 3 개를 돌려 씀. 설정 키 없음 | 사용자 결정 2026-11-30 |
| TLS 의 범위와 키 | HTTP 와 MQTT 모두. `tls.ca_file`, 서버의 `--tls-cert`, `--tls-key`, `--tls-ca`, 브로커의 8883 | 사용자 결정 2026-11-30 |
| clang-tidy 의 범위 | 제품 코드만 | 사용자 결정 2026-11-30 |
| README 의 저작권 문구 | 넣지 않음 | 사용자 결정 2026-11-30 |

## 10. Build

```bat
build_project_window.bat            REM configure, build, run the tests
build_project_window.bat rebuild    REM wipe build\ first
```

`build_project_window.bat` 은 구성과 빌드를 코드 페이지 65001 에서 하고 끝나면 콘솔을 원래대로 돌려놓는다. 컴파일러는 "포함 파일" 안내 문구를 콘솔의 코드 페이지로 쓰고, Ninja 는 그 문구로만 소스가 어느 헤더에 의존하는지 안다. 구성할 때와 다른 코드 페이지에서 빌드하면 문구를 알아보지 못해 헤더를 하나도 기록하지 못하고, 그 뒤로 헤더만 고친 변경을 놓친다. 파일 두 개짜리 프로젝트로 확인했다 (2026-12-27): 구성과 빌드가 949 와 65001 로 엇갈린 두 경우에만 헤더 수정 뒤에 `no work to do` 가 나왔다. 스크립트가 구성한 `build\` 에는 표시 파일 (`.configured_under_code_page_65001`) 을 두고, 표시가 없는 폴더는 한 번 새로 만든다. 스크립트를 거치지 않고 `cmake --build build` 를 직접 돌릴 때는 같은 코드 페이지의 콘솔이어야 한다.

| Library | Version | Purpose | 상태 |
| --- | --- | --- | --- |
| spdlog | 1.16.0 | 로그 (헤더만) | 사용 중 |
| nlohmann/json | 3.12.0 | JSON (헤더만) | 사용 중 |
| Catch2 | 3.11.0 | 단위 시험. 프로젝트와 함께 소스에서 빌드, 배포물에 넣지 않음 | 사용 중 |
| x264 | stable b35605ac | H.264 인코딩 (과제가 지정). `build_3rdparty` 스크립트로 빌드 | 사용 중 |
| FFmpeg | 8.0.1 | 파일과 네트워크 영상의 디먹싱, 디코딩. 인코더는 libx264 하나 (`FfmpegEncoder`), 그래서 GPL 로 빌드한다. `build_3rdparty` 스크립트로 빌드 | 사용 중 |
| OpenCV | 4.14.0 | 웹캠 (과제가 지정). `core`, `imgproc`, `videoio` 만. 코덱과 화면 기능은 뺌. `build_3rdparty` 스크립트로 빌드 | 사용 중 |
| ccap | 1.7.4 | 웹캠을 읽는 두 번째 라이브러리 (`CcapCameraDevice`). 카메라 읽기만 켜고 (파일 재생, 파일 쓰기, 도구, 시험은 뺌) 정적 링크. 아카이브를 빌드 폴더에 풀어 프로젝트와 함께 빌드한다 | 사용 중 |
| OpenSSL | 3.5.9 | TLS. Windows 에서는 `build_3rdparty_window.bat` 이 압축 파일에서 빌드 (Windows 용 Perl 필요). Linux 에서는 시스템의 것 (`libssl-dev`) | 사용 중 |
| cpp-httplib | 0.67.0 | HTTP 클라이언트와 서버 (헤더만) | 사용 중 |
| libcurl | 8.23.0 | 두 번째 HTTP 클라이언트 (`CurlStatusSender`). HTTP 와 HTTPS 만 켜고, TLS 는 위의 OpenSSL, 정적 링크. 아카이브를 빌드 폴더에 풀어 프로젝트와 함께 빌드한다 | 사용 중 |
| SQLite | 3.54.1 | 상태 서버의 상태 이력. amalgamation 의 소스 두 파일을 빌드 폴더에 풀어 정적으로 포함 | 사용 중 |
| Eclipse Paho MQTT C | 1.3.16 | MQTT 클라이언트. 압축 파일을 빌드 폴더에 풀어 프로젝트와 함께 빌드 | 사용 중 |

상태 서버는 영상 라이브러리 없이 빌드된다. CMake 옵션 `BUILD_COLLECTOR=OFF` 가 수집기와 시험을 빼고 `status_server` 만 남긴다. Docker 이미지는 둘이다. 빌드 환경을 담은 base 와, 그 위에서 빌드한 서버다. 이미지의 버전은 `docker/versions.env` 한 곳에만 적는다. 서버의 Dockerfile 은 `VERSION` 의 기본값을 두지 않아서, 인자를 빠뜨린 빌드는 옛 base 를 집는 대신 멈춘다. 서버는 SQLite 를 정적으로 포함한다 (`3rdparty/sqlite` 의 amalgamation 3.54.1, 소스 두 파일). 이미지의 `/data` 는 서버 사용자가 쓸 수 있는 폴더이고 `compose.yaml` 이 볼륨을 붙여 이력이 컨테이너를 새로 만들어도 남는다. 브로커와 서버는 `compose.yaml` 로 함께 띄우고 내린다. Docker 는 전부 명령으로 쓴다.

```bat
build_docker_window.bat                                      REM base image, then the server image
docker compose --env-file docker/versions.env up -d         REM broker and server
docker compose --env-file docker/versions.env down
```

Ubuntu 24.04 의 GCC 에서 `-Wall -Wextra -Wpedantic -Werror` 로 서버가 빌드되는 것을 이 이미지로 확인했다. 컨테이너의 시간대는 `compose.yaml` 에 `TZ: Asia/Seoul` 로 고정했다 (사용자 결정 2026-11-30). 이미지에는 시간대 자료만 들어 있고, 어느 시간대를 쓸지는 띄울 때 정한다.

## 11. Test Strategy

단위 시험은 장치 없이 돌 수 있는 것을 대상으로 한다. 현재 448 개 시험 중 444 개, 54,417 개 단언이 통과한다 (Windows x64, `Release`, 2026-12-28). Ubuntu 24.04 의 GCC 13.3 에서도 같은 448 개 중 444 개, 54,722 개 단언이 통과한다 (2026-12-28). 실제 브로커가 필요한 시험 4 개는 환경 변수가 없으면 건너뛴다. 평문 2 개는 `MQTT_TEST_BROKER`, TLS 2 개는 `MQTT_TEST_TLS_BROKER` 와 `MQTT_TEST_CA_FILE` 이다.

| 대상 | 확인하는 것 |
| --- | --- |
| `BufferPool` | 요청한 크기, 돌려받은 버퍼를 다시 내줌, 누가 쥐고 있는 버퍼는 내주지 않음, 마지막 소유자가 놓을 때까지 돌려받지 않음, 쉬는 버퍼의 상한과 넘친 수, 상한 0, 크기가 다른 요청, 풀보다 오래 사는 버퍼, 다른 스레드에서 돌려주는 2,000 번의 내용과 집계 |
| `FileVideoSource` 의 버퍼 | 놓은 그림의 버퍼에 다음 그림을 읽음 (풀의 집계로 확인), 쥐고 있는 여섯 장은 뒤의 그림을 읽는 동안 내용과 주소가 그대로임, 소스를 닫고 없앤 뒤에도 그림을 읽을 수 있음 |
| 그림을 받은 시각 (4.1 절) | `FileVideoSource` 와 `WebcamVideoSource` 가 읽기 전후의 시각 사이로 찍음, `ReadAheadVideoSource` 와 `JitterBufferVideoSource` 가 값을 바꾸지 않고 넘김, `CapturePipeline` 이 채널마다 그림의 나이를 냄 (소스가 말한 나이 이상, 앞선 시각은 0, 찍지 않는 소스는 세지 않음) |
| `BoundedQueue` | 상한까지 수락, 상한에서 가장 오래된 것 버림과 누적 수, 거절 정책, 상한 0 보정 |
| `StageQueue` | 밀려난 항목 반환, 닫은 뒤 남은 항목 배출, 빈 큐에서 기다리던 소비자가 닫힘에 깨어남, 생산자 4 + 소비자 1 에서 무손실, 넘칠 때 모든 항목의 행방이 계수와 일치 |
| `LockFreeStageQueue` | 들어온 순서, 밀려난 항목 반환, 거절 정책, 상한 0 보정, 노드 재사용, 이동만 되는 항목, 소멸할 때와 거절, 밀어낼 때의 해제, 닫은 뒤 남은 항목 배출, 닫힘과 늦게 온 항목이 기다리던 소비자를 끝냄, 자리 기다리기의 네 경우, 생산자 4 + 소비자 1 에서 무손실과 생산자별 순서, 넘칠 때 모든 항목이 한 곳에만 감, 소비자 3 에서 중복 없음, 넣는 중에 닫아도 받은 항목을 잃지 않음, 넣는 중인 항목이 있으면 끝을 알리지 않음, 생산자 32 에서 계수 일치 |
| `makeStageQueue` | 설정대로 두 구현을 만듦, 넘침 정책 전달, 모르는 값은 `mutex` 큐 |
| `SyncVerifier` | 2 ms 이내 잠김, 정확히 2 ms 는 잠김, 2 ms + 1 µs 는 거절, 채널 누락, 채널 중복, 다른 눈금의 프레임, 누적 통계 |
| `FrameClock` | 눈금 시각, 30 fps 에서 한 시간 뒤에도 오차 없음, 다음 눈금 계산의 경계, 20~30 fps 전 범위 |
| `SimulatedSensorSource` | 범위 준수, 같은 시드의 재현, 잘못된 범위 거절 |
| `CsvSensorSource` | 행 해석의 경계와 실패, 없는 파일, 머리 행과 주석과 깨진 행, 반복 재생, 유효한 행이 없는 파일에서 멈춤 |
| `StatusJson`, `ControlCommand`, `ServerUrl` | 과제 형식대로의 출력과 반올림, 쓴 것을 다시 읽기, 형이 틀리거나 범위를 벗어난 필드의 거절, 믿을 수 없는 채널 목록, 모르는 명령, 범위 밖의 채널 수와 포트 |
| `SegmentWriter` | 경계 뒤의 키프레임에서 새 파일, `plain_cut` 의 경계 분할, 파일 이름, 같은 초의 두 파일, 빈 패킷의 거절. 실패 주입 (가짜 파일): 실패한 파일을 온전한 패킷 끝에서 닫고 색인에 남김, 다음 키프레임까지 버리고 새 파일로 재개, `plain_cut` 에서도 키프레임을 기다림, 첫 쓰기가 실패한 파일은 남기지 않음, 열기가 계속 실패하면 키프레임마다 다시 시도, 디스크가 계속 가득 찬 경우, 거절된 패킷의 집계. 실제 파일: 폴더가 생긴 뒤 다시 저장. 디스크에 내리기: 경계와 종료에서 닫기 전에 한 번 (패킷마다 아님), 실패한 파일의 남는 부분은 내리고 지우는 파일은 내리지 않음, 내리지 못해도 닫고 색인에 남김. 디스크 한도: 쓰던 파일은 끝까지 쓰고 다음 파일을 열지 않음, 키프레임을 요청하지 않음, 처음부터 한도면 파일 없음, 파일마다 한 번만 물음, 한 채널이 멈추면 다른 채널도 다음 파일에서 멈춤, 쓰기 실패 뒤에 한도에 이른 경우 |
| `NativeSegmentFile` | 쓴 순서대로의 바이트, 길이를 줄인 뒤 이어 쓰기, 같은 이름의 교체, 닫힌 상태의 모든 호출 거절, 빈 버퍼, 열린 파일을 디스크에 내림 (빈 파일, 연달아 두 번) |
| `StatusBuilder` | 직전 상태 뒤의 fps, 탈락이 있던 주기와 회복한 주기의 `locked`, 묶음이 없던 주기의 0.00 과 false, 누적값이 다시 시작한 경우 |
| `StatusReporter` | 주기마다 새 상태 하나, 실패 뒤 재시도 한 번과 그 시각, 재시도도 실패하면 다음 주기까지 보내지 않음, 던지는 전송기에서 생존, 주기를 기다리지 않는 정지 |
| `CurlStatusSender` (통합) | 보낸 상태가 `GET /status` 로 나옴, 0 바이트가 든 본문과 `Content-Type`, 400 의 사유, 200 이 아닌 여섯 응답과 따라가지 않는 리다이렉트, 없는 서버, 제때 답하지 않는 서버에서 한도 안에 포기, 4 MiB 응답. TLS: 검증되는 서버, 다른 CA 와 없는 CA 파일, 다른 호스트의 인증서, 평문과 TLS 의 엇갈림 |
| `HttpStatusSender` + `StatusServer` (통합) | 실제 소켓으로 보낸 상태가 `GET /status` 로 나옴, 받기 전의 404, 읽을 수 없는 상태의 400 과 기존 상태 유지, 크기 초과 본문, 없는 서버, 명령의 200, 400, 503 과 발행된 내용 |
| `AppConfig` | 없는 키의 기본값, 값마다의 범위 거절, 모르는 키의 거절과 그 이름 (없는 절, 절 여덟 개의 틀린 키, 채널 항목, 센서 범위, 대소문자만 다른 키), 아는 키를 모두 적은 문서의 수락 |
| `MqttClient` | 잘못된 설정의 거절, 브로커가 없을 때의 재시도와 발행 실패, 재접속 대기를 기다리지 않는 정지. 실제 브로커로: 발행한 것이 구독자에게 도착, 크기 초과 메시지는 넘기지 않음 |
| `reduceControl`, `ControlDispatcher` | 액션마다의 다음 상태와 할 일, 실행 중 시작의 거절, 채널 수의 변경과 같은 값과 범위 밖, 스스로 끝남과 프로그램의 끝, 끝난 뒤의 액션 거절. 디스패처: 할 일의 순서, 거절된 액션은 대상을 건드리지 않음, 실패한 시작과 실패한 재시작 뒤의 정지 상태, 정지한 실행의 결과 보관 |
| `CollectorController` (통합) | 시작 전의 정지 상태 보고, 정지 뒤 새 세션 폴더로 재시작, 채널 수 변경과 범위 밖의 거절, 스스로 끝난 파이프라인의 감지, 열 수 없는 소스 |
| `TickTrigger` | 기다리던 스레드 넷이 같은 눈금에 풀림, 눈금보다 먼저 풀리지 않음, 공통 눈금의 9 할 이상이 2 ms 안, 늦게 온 스레드는 지나간 눈금이 아니라 다음 눈금을 받음, 정지가 기다리던 스레드를 깨움, 눈금을 내기 전에는 늦은 눈금 수가 0, 스레드가 다 오지 않은 눈금을 셈 |
| 도는 중의 채널 수 변경 (4.22 절) | `ChannelPlan`: 경계 눈금부터 새 수, 앞선 바뀜보다 이르면 거절, 가장 이른 눈금으로 밀기, 오래된 바뀜을 잊음, 여러 스레드에서 물음. `FrameSetAssembler`: 눈금마다의 수로 묶음을 완성하고 셈. `TickTrigger`: 경계부터 세 스레드만 기다림, 빠진 채널의 스레드에게 떠나라고 답함, 새 스레드를 경계 눈금부터 들임, 계획이 없거나 정지 뒤에는 바꾸지 않음, 첫 눈금 전의 변경. `EncoderGroup`: 빈 자리와 그 채널의 작업 거절, 받기와 내주기, 다시 받기, 내줄 때의 실패. `EncodeStage`: 경계 묶음에서 인코더를 닫고 닫기 표시를 보냄, 경계 묶음에서 인코더를 엶, 다시 들어온 채널의 새 인코더, 여는 데 실패하면 끝남, 빠진 채널의 그림이 든 묶음의 탈락, 경계가 오지 않은 끝. `StoreStage`: 닫기 표시에서 그 채널의 파일만 닫음, 다시 온 채널의 새 파일, 없는 채널의 표시 거절. `CapturePipeline`: 빼기, 넣기, 넣기 실패 둘, 빼고 다시 넣기 (`spin`, `sleep`), 거절 조건 여섯, 시작하는 중의 변경, 넣는 중의 정지. `reduceControl`, `ControlDispatcher`: 실행 중에도 할 일 하나, 실패한 변경의 되돌림과 범위 검사. `CollectorController` (통합): 4, 3, 4 로 바꿔도 세션 폴더 하나, 열리지 않는 네 번째 채널 |
| `SqliteStatusHistory`, `StatusServer` 의 이력 (통합) | 최신순, 빈 이력, 재시작 뒤에도 남음, 상한을 넘은 행의 삭제와 개수, 따옴표와 줄바꿈이 든 문자열, 열 수 없는 파일. 서버: 이력 없는 서버의 503, 받은 상태가 모두 기록됨, 거절된 상태는 기록되지 않음, `limit` 의 경계와 잘못된 값 7 가지, 쓰기와 읽기 실패의 500 |
| `StatusServer` 의 부하 (통합) | 명령이 브로커를 기다리는 동안의 상태 수신, 스레드가 모두 바쁠 때 기다렸다 처리됨, 스레드와 대기 자리가 모두 찼을 때 즉시 끊김, 쉬는 keep-alive 클라이언트가 스레드를 쥐는 시간. 값을 정한 실험은 `[experiment]` 태그로 따로 돌린다 |
| TLS (통합) | 시험 안에서 만든 CA 와 인증서로: HTTPS 로 보낸 상태가 저장됨, 다른 CA 의 인증서를 가진 서버에는 보내지 않음, 다른 호스트 이름의 인증서를 가진 서버에는 보내지 않음, 평문과 TLS 를 섞으면 실패, 읽을 수 없는 인증서나 맞지 않는 키로는 서버가 시작하지 않음 |
| `EncodeStage` (단독) | 가짜 인코더와 손으로 넣은 프레임으로: 시각이 가까운 묶음의 인코딩과 채널별 패킷, 시각이 벌어진 묶음과 채널이 빠진 묶음은 패킷 없음, 키프레임 요청은 그 채널의 인코더에 한 번만, 없는 채널의 요청은 무시, 인코더가 열리지 않으면 예외, 시작하지 못한 실행은 큐만 비움 |
| `EncoderGroup` | 가짜 인코더로: 모든 채널의 패킷을 모두 끝난 뒤에 돌려줌, 네 인코더가 동시에 `encode()` 안에 있음 (서로를 기다리는 가짜 인코더), 인코더마다 늘 같은 스레드이고 부른 쪽과 다른 스레드, 채널 안의 그림 순서, 일부 채널만 있는 묶음과 빈 묶음, 실패한 인코더와 예외는 그 묶음의 실패이고 나머지는 끝까지 기다림, 채널 번호가 겹치거나 범위 밖이면 아무것도 인코딩하지 않음 (P3), 멈춘 뒤에만 부른 쪽 스레드에서 flush 와 close, 인코더가 없는 그룹 |
| 눈금을 기다리는 방법 (4.20 절) | `TickTrigger` 의 모든 시험을 `spin` 과 `sleep` 두 값으로: 눈금마다 한 번 풀림, 늦게 온 스레드는 다음 눈금, 정지에 깨어남, 집계. 늦는 스레드를 기다려 함께 풂 (`delayedTotal`). `sleep` 에서 기다리는 스레드의 CPU 시간이 `spin` 의 절반 아래 (스레드 CPU 시간으로 잼). `CapturePipeline` 이 `sleep` 으로 묶음을 저장. `AppConfig`: 두 값과 기본값, 다른 값의 거절 |
| `StoreStage` (단독) | 손으로 넣은 패킷으로: 채널별 파일과 색인의 줄 수, 없는 채널의 패킷 거절과 나머지의 저장, 쓰기가 실패한 채널만 키프레임 요청, 출력 폴더를 만들지 못하면 예외, 시작하지 못한 실행은 아무것도 쓰지 않음 |
| `UnlockedFile` | 머리줄과 묶음마다 한 줄 (`tick,verdict,max_offset_us,stored_channels`), 채널을 `;` 로 이음, 저장한 채널이 없는 줄, 열지 않았거나 닫은 뒤의 거절, 없는 폴더, 다시 열면 새 목록 |
| 탈락한 묶음의 저장 (4.21 절) | `EncodeStage`: `store` 에서 2 ms 를 넘은 묶음을 인코딩하고 기록을 패킷보다 먼저 넣음, 채널이 빠진 묶음은 있는 채널만 인코딩하고 기록에 적음, 구간의 첫 눈금에 빠진 채널은 처음 오는 그림이 키프레임, `drop` 에서는 기록이 없음, 없는 채널 번호가 든 묶음은 저장하지 않음 (P3), 판정의 집계는 그대로. `StoreStage`: 기록을 `unlocked.csv` 에 쓰고 패킷으로 세지 않음, 탈락이 없어도 머리줄만 있는 파일, `drop` 에서는 파일이 없고 기록을 무시. `CapturePipeline`: 느린 채널 하나로 탈락을 만들어 저장한 패킷 수와 목록의 줄 수를 확인. `AppConfig`: 두 값과 기본값, 다른 값과 모르는 키의 거절 |
| `CapturePipeline` 의 쓰기 실패 | 한 채널의 쓰기가 실패하는 동안 다른 채널은 모두 저장됨, 그 채널은 요청한 키프레임에서 새 파일로 돌아옴 (구간 경계도 인코더의 키프레임도 없는 실행에서 1 초 안팎), 두 파일 모두 단독으로 풀림, 채널별 실패 수의 합이 전체와 같음. 모든 채널이 쓰지 못해도 캡처와 인코딩은 끝까지 돎 |
| `CapturePipeline` 의 정지 | 인코더가 밀린 상태에서 정지: 한도가 없으면 밀린 것을 전부 저장, 한도가 지나면 남은 것을 버리고 수를 기록하며 한도 근처에서 끝남 |
| `SensorFileWriter` | 머리 행과 행의 형식, 소수 둘째 자리, 간격마다 새 파일, 세션 동안 이어지는 번호, 세션 시작 전의 표본, 쓸 수 없는 폴더. 실패 주입 (거절하는 파일): 거절된 행을 세고 반쪽 행을 남기지 않음, 거절이 이어지는 동안 행마다 실패를 알리고 다시 씀, 머리 행을 못 쓴 파일은 지우고 다시 엶, 열기가 실패하는 동안과 그 뒤, 다음 간격을 쓰지 못해도 앞 파일은 남음. 디스크 한도: 쓰던 파일은 끝까지 쓰고 새 파일은 열지 않음, 처음부터 한도면 아무것도 만들지 않음 |
| `DiskGuard` | 한도 아래는 허락, 한도부터 거절, 사용률이 내려가도 거절을 유지하고 디스크를 다시 묻지 않음, 한도 0 은 묻지 않고 허락, 읽지 못하면 허락, 읽는 함수가 없을 때, 한도 100 과 범위를 벗어난 답, 네 스레드가 함께 물을 때 멈춘 뒤의 허락이 없음. `readDiskUsagePercent`: 실제 디스크의 값이 0~100, 없는 폴더는 값 없음 |
| `SensorCollector` | 주기마다 한 번 읽기, 최신 표본 보관, 모든 표본의 기록, 세션 폴더가 생기기 전의 표본, 소스가 끝난 뒤의 마지막 표본, 잘못된 설정과 열 수 없는 소스 |
| `WebcamVideoSource` | 가짜 장치로: 장치가 알린 크기로 전달, 없는 장치와 범위 밖의 번호, 쓸 수 없는 크기의 거절, 장치가 멈추거나 크기를 바꿀 때의 실패, 되풀이된 그림의 수 (4.14 절: 같은 그림을 내주고 셈, 다시 열면 0 에서 시작, 크기 검사에 걸린 그림은 세지 않음). OpenCV 로: BGR 에서 I420 변환, 없는 카메라 열기. ccap 으로: 없는 카메라 열기. 장치 번호를 Linux 의 장치 파일 경로로 바꾸기 (`linuxCameraPath`): 0 과 63, 범위 밖의 번호의 거절. 줄 채움과 아래에서 위로 오는 그림의 정리 (`packBgrRows`): 채움 제거, 뒤집기, 맞지 않는 크기와 길이의 거절 |
| `NetworkStreamVideoSource` (통합) | 루프백의 HTTP 서버가 내주는 HLS 와 MP4 로: 주소 검사, 없는 스트림의 첫 열기 실패와 그 시간, 스트림이 끝난 뒤의 재접속, 서버가 내려간 동안의 `retry` 와 재시도 간격, 서버가 돌아온 뒤의 복구 |

실행 파일 전체의 통합 시험은 `tools/run_integration_test.sh` 다. 샘플 영상 4 채널과 샘플 센서 CSV 로 수집기를 15 초 돌린 뒤 종료 코드, 모든 묶음의 통과, 최악 차이, 간격별 영상 파일과 인덱스, 센서 파일의 머리 행과 이어지는 번호, 큐의 버림을 검사하고, ffprobe 가 있으면 저장된 영상을 디코딩해 인덱스의 수와 맞춰 본다. 검사 17 개가 통과한다 (`docs/experiments/integration_test.txt`).
스레드 새니타이저 빌드 (`-DPROJECT_SANITIZER=thread`) 는 Linux PC 에서 큐와 파이프라인의 시험에만 돌렸다 (2026-12-27). `StageQueue`, `LockFreeStageQueue`, `makeStageQueue` 의 시험 38 개를 세 번, `CapturePipeline` 의 시험 13 개를 한 번 돌려 경고가 없었다. 커널의 주소 무작위화 때문에 그대로는 시작하지 못해 `setarch $(uname -m) -R` 로 돌렸다. 나머지 시험과 `address` 빌드는 아직 하지 않았다.

## 12. Source Layout

```text
collection-system/
├── 3rdparty/                     # pinned third-party libraries
├── config/                       # example configuration
├── docker/                       # base and server images, broker configuration, image versions
├── docs/usage.md                 # build, run, stored files, measurements
├── docs/design.md                # this document
├── docs/openapi.yaml             # API of the status server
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
├── compose.yaml                  # broker and status server
└── CMakeLists.txt
```

## Appendix A. 기존 시스템의 설계 문제

해당 없음. 새로 만드는 시스템이다.

## Appendix B. 현장 확인 항목

| # | Item | How to verify |
| --- | --- | --- |
| B.1 | 센서 값의 단위. 과제의 예시(24.5, 60.2, 0.03)는 단위를 밝히지 않는다. 9 절의 단위는 가정이다 | 출제자 확인 또는 실제 센서 명세 |
| B.2 | 스레드 4 개가 같은 눈금에서 2 ms 안에 깨어나는가 | 대상 장비에서 `Release` 빌드로 측정해 3.7 절 표에 기록 |
| B.5 | Windows 에서 기다리던 캡처 스레드가 신호 뒤 10 ms 안에 실행되지 못하는 이유. 스케줄러 기록으로 본 한 건은 쉬는 코어가 없는 순간에 같은 우선순위의 다른 캡처 스레드 (스트림 해독) 뒤에서 8.8 ms 를 기다린 것이었다 (`docs/experiments` 15 절). 지터 버퍼가 해독을 캡처 스레드 밖으로 옮긴다 (4.13 절). 남은 것: 다른 건도 같은 경우인지, 다른 코어의 낮은 우선순위 스레드를 밀어내지 않은 이유 | 기록을 여러 건 모으고, 문맥 전환의 내용을 풀어 주는 도구 (Windows Performance Analyzer) 로 읽음 |
| B.3 | 웹캠 여러 대를 함께 쓸 때의 동작. Windows 에서 한 대, Linux 에서 두 대를 함께 여는 것까지 확인했다 (`docs/experiments` 5, 8 절). RTSP 는 공개 스트림 네 개로 확인했다 (7 절) | 장치를 연결해 수동 확인 |
| B.4 | Linux 에서 과제 조건 (4 채널, 1920x1080, 30 fps) 의 긴 실행. 빌드, 단위 시험, 통합 시험은 Ubuntu 24.04 에서 통과했다. 확인한 장비 (4 코어 8 스레드 노트북) 는 2026-12-01 에는 동기는 지키지만 인코딩이 따라가지 못했고 (`docs/experiments` 8 절), 2026-12-13 ~ 14 의 1 시간 실행 두 번에서는 탈락과 버림 없이 4.7 코어를 썼다 (24.4 절). 여유가 적다. 6 코어 12 스레드 데스크톱 (i7-8700) 에서도 2026-12-26 의 1 시간 실행 두 번이 탈락과 버림 없이 끝났고 5.8 코어를 썼다 (25.1 절) | 6 코어 장비에서 확인함 (2026-12-26). 4 코어 장비의 여유는 그대로다 |
| B.6 | 수집하는 장비의 실제 저장 장치에서 디스크가 가득 찰 때와 사용률 한도를 넘을 때의 동작. Linux PC 의 메모리 디스크와 Windows 의 1 GB NTFS 가상 디스크에서는 확인했다 (`docs/experiments` 32.4, 33 절) | 대상 장비의 저장 장치를 저장 폴더로 두고 같은 두 실행 |

## Appendix C. 미구현 항목

| Item | Status |
| --- | --- |
| 영상 입력 `IVideoSource` 와 파일 구현 `FileVideoSource` (FFmpeg 8.0.1) | 구현됨 |
| 영상 입력의 웹캠 구현 (`WebcamVideoSource`, OpenCV VideoCapture) | 구현됨. USB 카메라 한 대를 네 채널 중 하나로 두고 확인함 (2026-12-01). 카메라가 25 fps 만 내서 `capture.fps` 를 25 로 맞춰야 탈락이 없다. 여러 대는 시험하지 않음 (B.3) |
| ccap 으로 읽는 웹캠 (`CcapCameraDevice`, `capture.channels[].backend`) | 구현됨. Windows 에서 시험과 60 초 실행. 가진 카메라에서 ccap 은 초당 15 장만 주어 30 fps 에서 묶음의 절반이 탈락한다 (`docs/experiments` 18 절). 이유는 확인하지 못함. Linux 에서는 번호 N 을 경로 `/dev/videoN` 으로 연다. ccap 은 번호를 받으면 카메라의 이름으로 바꾸어 그 이름을 가진 첫 장치 파일을 여는데, Linux 는 카메라마다 그림을 내지 않는 장치 파일을 하나 더 만들고 이름이 같아서, 그 파일이 먼저 잡히면 열리지 않는다 (카메라 두 대를 꽂은 Ubuntu 24.04 에서 번호 0~3 모두 실패, 2026-12-14). 고친 뒤 같은 장비에서 수집기를 8 초씩 돌려 확인했다: 번호 0 과 2 는 열리고, 그림을 내지 않는 장치 파일인 1 과 없는 5 는 `device_not_available` 로 끝난다 (2026-12-22). 두 카메라로 100 회씩 쟀다 (`docs/experiments` 24.5, 24.6 절). 카메라가 한 대뿐인 Linux 장비에서는 번호 0 으로 열어 100 회씩 쟀다 (25.5, 25.6 절). Linux 에서 ccap 은 카메라가 놓여 있는 형식 그대로 연다. 압축하지 않은 형식에 놓인 C920 은 1920x1080 을 초당 5 장만 낸다. 카메라 쪽의 형식을 요청하는 코드는 없다 (25.9 절) |
| 영상 입력의 네트워크 구현 (`NetworkStreamVideoSource`, RTSP 와 HTTP 위의 HLS) | 구현됨. HLS 는 자동 시험, RTSP 는 공개 스트림 네 개를 네 채널로 받아 확인함 (`docs/experiments` 7 절). https 는 받지 않음. FFmpeg 를 TLS 없이 빌드했다 |
| libx264 인코더 `X264Encoder` (`IEncoder`) | 구현됨 |
| 락 없는 단계 큐 (`LockFreeStageQueue`, `queue.backend`) | 구현됨. 기본값은 `mutex` 큐 그대로다 (4.15 절). Windows 와 Linux 에서 단위 시험 통과 |
| libavcodec 을 거치는 libx264 인코더 (`FfmpegEncoder`, `encoder.backend`) | 구현됨. Windows 에서 시험과 60 초 실행 (`docs/experiments` 19 절). Linux 에서 인코더만 100 회, 수집기 30 초 100 회 (24.2, 24.3 절) |
| 캡처, 인코딩, 저장 단계 스레드와 `std::future` 종료 전파 (`CapturePipeline`) | 구현됨 |
| 간격별 영상 파일 분할 (`SegmentWriter`), 인덱스 파일 (`IndexFile`) | 구현됨 |
| 센서 읽기와 간격별 파일 저장 (`SensorCollector`, `SensorFileWriter`) | 구현됨 |
| 디스크 사용률 한도에서 저장을 멈춤 (`DiskGuard`, `storage.disk_usage_stop_percent`) | 구현됨. Linux PC 의 메모리 디스크에서 한도를 넘기는 실행으로 확인함 (`docs/experiments` 33.2 절). Windows 에서는 1 GB NTFS 가상 디스크로 확인함 (33.3 절) |
| 실행 파일 `collector` 와 설정 파일 (`AppConfig`) | 구현됨. 입력은 설정의 `type` 으로 파일, 웹캠, 네트워크 중에서 고른다 |
| HTTP 상태 전송 (`StatusBuilder`, `StatusReporter`, `HttpStatusSender`) | 구현됨. `sensor_status` 는 센서 값이 없으면 null |
| libcurl 로 보내는 HTTP 상태 전송 (`CurlStatusSender`, `status.http_client`) | 구현됨. Windows 에서 시험과 45 초 실행, 1 시간 실행 (22 절). Linux 에서 100 회 반복과 1 시간 실행 (24.1, 24.4 절) |
| MQTT 상태 발행과 제어 (`MqttClient`, `MqttStatusSender`, `MqttControlPublisher`, `CollectorController`) | 구현됨 |
| 상태 서버 (`status_server`), OpenAPI 스펙 (`docs/openapi.yaml`), Dockerfile (base, server) | 구현됨. `--mqtt-broker` 가 없으면 `POST /control` 은 503 |
| 상태 이력 (`--db`, `GET /status/history`) | 구현됨. Windows 와 컨테이너에서 확인. 이력을 지우거나 기간으로 고르는 조회는 없음 |
| compose (브로커와 서버), Docker 빌드 스크립트 | 구현됨. 수집기의 Dockerfile 은 없음. 과제 3.6 의 대상은 서버다 |
| 프로세스를 다시 띄우지 않는 채널 수 변경 | 구현됨. 파이프라인도 멈추지 않는다: 네 번째 채널만 넣거나 뺀다 (4.22 절) |
| 로그 파일 | 구현됨. 크기로 돌려 쓰는 파일 3 개 (8 절) |
| 통합 시험 스크립트, README (시스템 설계 문서), 사용 안내 (`docs/usage.md`), 클래스와 시퀀스 다이어그램 | 구현됨 |
| 수집기의 Linux 빌드 | 구현됨. `build_project_linux.sh`. Ubuntu 24.04, GCC 13.3 에서 빌드, 단위 시험, 통합 시험, Docker 이미지 빌드가 통과함. 캡처 스레드는 실시간 스케줄링 (`SCHED_FIFO` 의 가장 낮은 우선순위) 을 요청하고, 권한이 없으면 경고를 남기고 그대로 돈다. V4L2 카메라는 `opencv` 로 열 때 Motion-JPEG 로 읽는다 |
| 파일 채널의 미리 읽기 (`ReadAheadVideoSource`) | 구현됨. 해독을 전용 스레드로 옮기고 상한 있는 큐로 넘긴다. 파일 채널의 읽기 최악값이 약 30 ms 에서 0.02 ms 로 내려감 |
| 첫 프레임을 쥔 뒤에 눈금 시작, 대기 중 실시간 입력 계속 읽기 | 구현됨 (4.12 절). 가짜 입력으로 시험: 느린 첫 읽기, 느린 열기, `retry`, 첫 프레임 실패, 대기 중 정지 |
| 실시간 입력의 지터 버퍼 (`JitterBufferVideoSource`) | 구현됨 (4.13 절). 가짜 입력으로 시험: 채우기 전에는 내주지 않음, 늦은 프레임을 덮음, 가득 차면 읽지 않음, 빈 뒤 다시 채움, 실패와 `retry` 의 전달, 닫고 다시 열기. 웹캠과 RTSP 스트림 셋으로 1 시간 실행 |
| 놓친 눈금의 기록 (`tick missed`) | 구현됨. 직전 프레임 이후의 시간을 구간별로 남긴다. 긴 읽기와 늦은 깨우기를 구분한다 (4.11 절과 `docs/experiments` 6 절) |
| TLS (HTTPS, MQTT over TLS) | 구현됨. 서버 쪽 인증. HTTPS 와 MQTT 모두 자동 시험과 실제 실행으로 확인. MQTT 의 TLS 시험은 TLS 브로커가 떠 있을 때만 돈다 |
| clang-tidy | 제품 코드의 지적은 고침. 시험 코드의 지적 (이름 없는 숫자, 확인 뒤의 optional 접근) 은 남김 (사용자 결정 2026-11-30) |

## Appendix D. 원칙 예외

| ID | Principle | Location | Reason | Mitigation | Approved by | Review when | Status |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 없음 | | | | | | | |

## 미결 항목

사용자 확인을 기다리는 결정은 없다. 첫 번째 표는 확인을 받아 확정한 결정이다. 두 번째 표는 구현하면서 정한 것이고, 남은 사실인 A4, A7, A11 을 빼면 모두 확정했다.

| # | 항목 | 확정 |
| --- | --- | --- |
| 1 | 묶음 큐와 패킷 큐의 상한, preset | 8, 64, `veryfast` 로 확정. preset 다섯 개를 쟀고 (`docs/experiments` 3.1 절) 모두 버림이 없었다. `medium` 에서 패킷 큐가 64 중 56 까지 찼는데, 이것은 종료할 때 인코더가 쥐고 있던 패킷이 한꺼번에 나온 것이고 실행 중에는 4 였다 (`docs/experiments` 20 절). 종료할 때는 자리를 기다리도록 고쳤다 |
| 3 | 재시도에서 보내는 내용 | 재시도 시점의 최신 상태 (사용자 확인 2026-11-30) |
| 6 | 서버의 요청 본문 상한 64 KiB | 구현된 값 그대로 (사용자 확인 2026-11-30) |
| 7 | MQTT 수신 메시지의 상한 1024 바이트 | 구현된 값 그대로 (사용자 확인 2026-11-30) |
| 8 | 브로커의 발행 확인을 기다리는 시간. HTTP 응답 제한과 같은 3 초로 두었다 | 구현된 값 그대로 (사용자 확인 2026-11-30) |
| 9 | 서버의 `--control-topic` 인자. 수집기의 토픽을 설정으로 바꿀 수 있게 하면서 서버에도 넣었다 | 구현된 값 그대로 (사용자 확인 2026-11-30) |
| 10 | MQTT 재시도. 실패한 수신처에만 10 초 뒤 한 번. HTTP 의 재시도 결정을 MQTT 에도 적용했다 | 구현된 값 그대로 (사용자 확인 2026-11-30) |
| 4 | 브로커와 서버의 계정 | 쓰지 않음 (사용자 확인 2026-11-29). 상호 인증도 쓰지 않는다 |
| 11 | 되풀이된 그림의 로그 문구와 주기 (4.14 절) | 지터 버퍼의 로그와 같은 방식: 경고에 누적 수, 1 초에 한 번까지, 닫을 때 합계 (사용자 결정 2026-12-13) |

아래는 구현하면서 정한 것이다. A4, A7, A11 을 뺀 열 개는 사용자가 그대로 확정했다 (사용자 결정 2026-12-27). A4, A7, A11 은 결정이 아니라 남은 사실이다. A14 는 2026-12-28 의 시험에서 찾아 같은 날 고쳤다 (사용자 결정 2026-12-28). A15 는 디스크 한도와 센서 파일의 실패 처리에서 구현이 정한 것이고, 사용자가 그대로 확정했다 (사용자 결정 2026-12-29).

| # | 항목 | 정한 것 | 절 | 확정 |
| --- | --- | --- | --- | --- |
| A1 | 쓰기가 실패한 채널의 키프레임 요청 간격 | 실패한 직후 한 번, 그 뒤로 1 초마다 | 4.16 | 사용자 결정 2026-12-27 |
| A2 | 그림 버퍼 풀의 상한을 세는 식과 그 안의 수 (`PICTURES_IN_FLIGHT` 3) | 구현이 정한 식 | 4.18 | 사용자 결정 2026-12-27 |
| A3 | 카메라 경로의 그림 버퍼 | 풀을 쓰지 않는다. 재지 않았다 | 4.18 | 사용자 결정 2026-12-27 |
| A4 | 디스크가 실제로 가득 찬 경우 | 메모리 디스크를 채워 확인했다. 비디오 경로는 4.16 절대로 움직였다 (`docs/experiments` 32.4 절) | 4.16 | 확인함 2026-12-28 |
| A5 | 통계 로그의 키 이름 `picture_age_us`, `worst_picture_age_us` | 구현이 정한 이름 | 4.1 | 사용자 결정 2026-12-27 |
| A6 | `unlocked.csv` 의 `verdict` 값 이름 (`offset_exceeded`, `incomplete_set`), 채널을 잇는 `;`, 구간을 닫을 때 디스크로 내림 | 구현이 정한 것 | 4.21 | 사용자 결정 2026-12-27 |
| A7 | Windows 에서 드물게 나오는 놓친 눈금 1 개와 탈락 1 개 | 원인을 찾지 않았다. 다른 프로그램이 코어를 쓰는 동안의 15 초 실행 열 번 중 세 번에서 났다. 다른 프로그램을 닫은 240 초 실행 네 번과 1 시간 실행에서는 없었다 (`docs/experiments` 30.3, 31, 32.1 절, Appendix B 의 B.5) | 4.2 | 남은 사실 |
| A8 | `ChannelPlan` 이 기억하는 바뀜의 수 | 8 | 4.22 | 사용자 결정 2026-12-27 |
| A9 | 넣는 중인 채널이 있을 때의 다음 변경 | 거절하고 기록한다 | 4.22 | 사용자 결정 2026-12-27 |
| A10 | 넣기가 실패하기 전에 정지한 경우 | 실패를 다음 시작으로 넘기지 않는다. 채널 수는 요청한 값으로 남고, 다음 시작이 그 수로 연다 | 4.22 | 사용자 결정 2026-12-27 |
| A11 | 다시 여는 중인 입력을 가진 채널을 뺄 때 | 마지막 눈금 한두 개의 그림이 없을 수 있다. 그 묶음은 탈락한다 | 4.22 | 남은 사실 |
| A12 | 채널을 넣을 때의 상태 JSON | `channels` 는 요청한 순간부터 새 수이고, 들어오는 중인 채널의 칸은 빈 값으로 채운다 | 4.22 | 사용자 결정 2026-12-27 |
| A13 | 액션 이름 `channel_change_failed`, 로그 문구 (`channel joined`, `channel left`, `reason=change_in_progress`) | 구현이 정한 이름 | 4.10, 4.22 | 사용자 결정 2026-12-27 |
| A14 | 디스크가 가득 찼을 때의 센서 파일 | 고쳤다. 행마다 버퍼 없이 쓰고 그 결과를 그 호출에서 본다. 쓰지 못한 행은 잘라 내고 실패로 센다. 같은 조건의 재확인에서 753 행을 읽어 611 행을 쓰고 141 행을 실패로 셌고, 파일의 행도 611 이었다 (`docs/experiments` 33.1 절) | 4.16 | 사용자 결정 2026-12-28 |
| A15 | 디스크 한도와 센서 파일의 실패 처리에서 구현이 정한 것 | 사용률의 식 (소수 버림), 사용률을 읽지 못하면 저장을 막지 않는 것, 센서 파일도 같은 한도를 따르는 것, 한도로 버린 패킷과 행을 `write_failures` 에 함께 세는 것, 로그 문구 (`storing stopped reason=disk_usage`, `sensor storing stopped`, `sensor storing resumed`), 센서 파일은 닫을 때 `sync` 하지 않는 것 | 4.16, 4.23 | 구현된 값 그대로 (사용자 결정 2026-12-29) |
