# Test ledger: chosen values and results per machine

This is a table that collects what was measured so far, one row each. It has two purposes.

- To see in one place what was measured and what was chosen where there are two or more options.
- To measure again on Linux what was measured on Windows and put the two side by side. An empty cell is something not measured yet.

The detailed tables and interpretation are in the matching sections of [README.md](README.md). The section numbers here are those of that file. When a new test is done, a section is written in README.md and a row is added to this ledger.

## 1. Machines

| Name | Machine | Notes |
| --- | --- | --- |
| Windows | Windows 11, Ryzen 7 7800X3D (8 cores), MSVC, `Release` | Most of the measurements |
| Linux | Ubuntu 24.04.4, GCC 13.3, i7-1165G7 (4 cores 8 threads), 15 GB of memory | Built and run only up to the code of 2026-12-01 (191 tests) |
| Linux PC | Ubuntu 24.04.4, GCC 13.3, i7-8700 (6 cores 12 threads), 15 GB of memory | 2026-12-25 ~ 26. The Linux cells of the tables below are the values of the machine above, and the values of this machine are kept separately in section 25 of the experiment record |

The two machines have different CPUs. If the results of the same configuration differ, these two machines cannot tell whether it is the difference of the operating system or the difference of the number of cores. The Linux machine could not keep up with the encoding of the assignment's condition (section 8).

## 2. Places with two or more options

"The better side" was judged only by measured values.

| Item | Configuration key | What was measured (Windows) | Default | Is the default the better side | Section |
| --- | --- | --- | --- | --- | --- |
| HTTP client | `status.http_client` | One send, repeated 100 times: `httplib` 10.86 ms, `curl` 0.348 ms. Longest single send: 601 ms, 25.6 ms. 1 hour each: both rejected 0, 360 sends with 0 failures | `curl` (changed from `httplib` on 2026-12-24, user decision) | Yes. `curl` is 10 ms faster per send on Windows and has no long sends. On Linux the two implementations are the same (section 24.1). It is one send every 20 seconds on a dedicated thread, so there is no difference in the collection result of 1 hour | 17, 21.3, 22, 24.1, 24.4 |
| Webcam library | `capture.channels[].backend` | Repeated 100 times, exposure -6. Pictures per second: `opencv` 27.26, `ccap` 29.98. Longest gap: 537 ms, 49 ms. Runs that repeated the same picture: 8, 0. Rejected in 30 seconds of the collector: both 0 in 100 runs | `opencv` (left as it is on 2026-12-24, user decision) | No. When only the camera is read, `ccap` is even on both systems (Linux: 27.92 pictures against 30.00 pictures, longest gap 396 ms against 37 ms). The rejected sets in 30 seconds of the collector are the same on Windows, and on Linux `opencv` has 410 sets in one run out of 100 and `ccap` has 0. The reason `opencv` was still kept: section 3.1 of the assignment specifies OpenCV `VideoCapture`, and `ccap` was verified only on one Linux machine with two cameras plugged in and one Windows machine | 18, 21.1, 21.2, 24.5, 24.6 |
| Encoder call | `encoder.backend` | Repeated 100 times. One picture: 1.76 ms, 1.75 ms. 30 seconds of the collector: `x264` rejected 0, `ffmpeg` 8 sets in one run. 120 seconds: both 3,596 sets, 264 MB | `x264` | The same. The cause of the one run of `ffmpeg` could not be told | 19, 21.4, 21.5 |
| preset | `encoder.preset` | `ultrafast` 1.48 cores 13.6 Mbit/s, `veryfast` 2.39 cores 4.4~4.6 Mbit/s, `medium` 3.96 cores 5.1 Mbit/s. Rejected from `slow` on | `veryfast` | Yes. The file is the smallest and nothing is rejected. Based on the synthetic video | 3.1, 16.1 |
| zerolatency | `encoder.zerolatency` | Off at `veryfast`: 2.39 cores, 1,924 MB, 4.4 Mbit/s. On: 2.13 cores, 574 MB, 7.1 Mbit/s | Off | It depends on the criterion. When it is on, the memory is 1/3 and the file is 1.6 times as large | 16.1 |
| Encoder threads | `encoder.threads` | 0 (automatic): 1,924 MB. 2: 1,157 MB, rejected 1. 1: 39 % of the frames dropped | 0 | On this PC, 2 or 4 uses less memory. It was left at 0 because it was not measured with other numbers of cores | 16.2 |
| Decoder threads | `capture.decoder_threads` | 1~16: CPU and rejected sets the same. Memory 1,692~2,128 MB. If there is a 4K channel, 1 is not enough (section 26) | 1 | Yes under the assignment's condition. With 4K input, 2 or more is better | 16.3, 26 |
| Queue between stages | `queue.backend` | 4K input, `ultrafast`: the rejected sets and CPU of the two queues are the same. The same also in the 32 conditions of the Linux PC | `mutex` | The same. The queue that the assignment requires is `mutex` | 27 |
| Wait limit | `capture.release_wait_ms` | Rejected in 300 seconds: 3 at 2 ms, 0 at 8 ms | 8 | Yes | 2.3 |
| How the trigger is waited for | None (code) | Yielding: an offset over 2 ms about once in 120 seconds. Holding the core: none in 600 seconds | Holding the core | Yes | 2.2, 2.3 |
| Read-ahead | `capture.read_ahead_frames` | 0: rejected 1 in 60 seconds, long read 30 ms. 4: rejected 0, +48 MB | 4 | Yes | 6, 10.1 |
| Jitter buffer | `capture.jitter_buffer_frames` | 1 hour: late frames of the webcam from 31 to 2, late wake-ups of the stream from 15 to 0 | 3 | Yes. Other numbers of frames were not measured | 13 |
| Capture thread priority | None (code) | 30 minutes: `HIGHEST` 12 late wake-ups, `TIME_CRITICAL` one event | `TIME_CRITICAL` | Yes | 11.2 |
| Status server threads, waiting slots, keep-alive | None (code) | No failures with 4 threads, 10 slots, 2 seconds | 4, 10, 2 seconds | Yes | 1 |

The places where the default is not the best side by measured values are two: the HTTP client and the webcam library. The defaults of the two are decided after the same tests are done on Linux. For zerolatency and the encoder threads, the answer differs with the memory, the file size and the machine.

## 3. Results per test

A row that does not state its condition separately is under the assignment's condition: 4 file channels, 1920x1080, 30 fps, `veryfast`.

| Section | Test | How to run it again | Windows | Linux |
| --- | --- | --- | --- | --- |
| 1 | Threads and waiting slots of the status server | `collector_tests "[experiment]"` | 12 / 12 with 4 threads, 10 slots, keep-alive 2 seconds | |
| 2.3 | Wait limit 2 ms, 8 ms, 300 seconds each | Collector `--duration 300` | Rejected 3, 0. Worst offset 0.224, 0.627 ms. 2.44 cores, 1,873 MB | |
| 2.4 | 1 hour, without the server and the broker | Collector `--duration 3600` | 107,995 sets, rejected 2, worst 0.434 ms, 2.39 cores, 1,879 MB, dropped from queues 0 | |
| 3.1, 16.1 | preset and zerolatency, 120 seconds each | `tools/benchmark.ps1 -Stage presets` | Nothing rejected or dropped up to `medium` when off and up to `fast` when on | |
| 4 | Following the README as it is | The commands of the README | Passed. Third-party build 615 seconds | 2026-12-01: build, unit tests, image, 17 integration tests passed |
| 5 | One webcam and three files | Collector, webcam configuration | 30 fps: 145 rejected out of 833 (the camera is at 25 fps). 25 fps: 1 rejected out of 1,448 | 2026-12-01: two cameras opened together and stored. The number of sets was not measured |
| 6 | Types of missed ticks, 54 minutes | Collector, `tick missed` log | Every one-channel rejection was a late wake-up | 2026-12-01: without priority, 26 of 28 were late wake-ups |
| 7.1 | smoke | `tools/run_integration_test.sh`, containers, collector 60 seconds | 17 / 17, all 797 sets passed, worst 0.088 ms | 2026-12-01: 17 / 17, worst 0.019 ms. The containers and the commands were not done |
| 7.2 | 1 hour soak, with the server and the broker | Collector 3,600 seconds, a sample every 1 minute | 5 rejected out of 107,995, worst 0.443 ms, memory stopped at 2,076 MB, send failures 0 | The two runs of section 24.4 (2026-12-13 ~ 14) |
| 7.3 | Four RTSP channels, 120 seconds | Collector, RTSP configuration | All 3,525 passed, worst 0.099 ms | |
| 8 | The assignment's condition, 120 seconds | Collector `--duration 120` | 3,596 sets, rejected 0, 2.36 cores (`x264` of section 19.2) | 2026-12-01: without priority rejected 601, worst 13.0 ms. With real-time priority rejected 0, worst 0.004 ms, 1,160 frames dropped |
| 9 | One webcam and three RTSP, right after start | Collector 140 seconds | 6 rejected out of 4,209, worst 0.164 ms | |
| 10.1 | Read-ahead 0~16 frames, 60 seconds each | Collector, `read_ahead_frames` | 11.9 MB per frame, the CPU is the same | |
| 10.2 | Time to open the webcam | Collector, webcam configuration | From 42 seconds to 0.6 seconds (the hardware transform of Media Foundation turned off) | Not applicable (a Windows setting) |
| 11.2 | Two collectors that differ only in priority, 30 minutes | Two collectors | `HIGHEST` 12, `TIME_CRITICAL` one event | Not applicable. The Linux counterpart is the real-time priority of section 8 |
| 12 | Webcam and three 1080p RTSP, 1 hour | Collector 3,600 seconds | 1,575 rejected out of 107,921. 96 % were the stream stopping | |
| 13 | The same input, jitter buffer of 3 frames, 1 hour | Collector 3,600 seconds | Late frames of the webcam from 31 to 2 | |
| 14 | Status history (SQLite) | Status server `--db`, repeated requests | Store 1.86 ms, query of 1,000 records 14 ms, 59 MB at the limit | |
| 15 | Scheduler record of a late wake-up | `tools/trace_late_wakeup.ps1` (administrator) | A ready thread waited 8.8 ms | Not applicable (a Windows tool) |
| 16.2 | Encoder threads 0, 1, 2, 4, 8 | `tools/benchmark.ps1 -Stage encoder_threads` | 1 dropped 39 %. The same from 2 on and only the memory differs | |
| 16.3 | Decoder threads 1~16 | `tools/benchmark.ps1 -Stage decoder_threads` | CPU and rejected sets the same | |
| 16.4 | 20 minutes with a 10 minute video | `tools/benchmark.ps1 -Stage long_video` | 35,995 sets, rejected 0, worst 0.246 ms | |
| 17 | Two HTTP clients, 500 times each | `collector_tests "[experiment][curl]"` | `httplib` 10.3 ms, `curl` 0.31 ms | |
| 21.3 | The same test 100 times | `tools/repeat_comparison.sh http 100` | `httplib` 10.86 ms (longest single send 601 ms), `curl` 0.348 ms (25.6 ms). Failures 0 | Section 24.1: `httplib` 0.101 ms (0.92 ms), `curl` 0.113 ms (6.5 ms). Failures 0 |
| 18 | Two webcam libraries | `collector_tests "[experiment][ccap]"`, collector 60 seconds | `opencv` 26 pictures, rejected 0. `ccap` 15 pictures, rejected 823. When the camera was at a long exposure (section 18.4) | |
| 21.1 | Reading only the camera 100 times, exposure -6 | `tools/repeat_comparison.sh camera 100` | `opencv` 27.26 pictures, longest gap 537 ms, repeats in 8 runs. `ccap` 29.98 pictures, 49 ms, repeats 0 | Section 24.5, C920 exposure 15.6 ms: `opencv` 27.92 pictures, 396 ms, repeats 0. `ccap` 30.00 pictures, 37 ms, repeats 0. Laptop camera (automatic exposure, 1280x720): both 10 pictures |
| 21.2 | Webcam in the collector for 30 seconds, 100 times | `tools/repeat_comparison.sh collector_camera 100 30` | Both rejected 0. Worst offset `opencv` 1.692 ms, `ccap` 0.283 ms | Section 24.6, C920: `ccap` rejected 0, `opencv` 410 sets in one run and 0 in the rest. Worst offset 0.061 ms, 0.052 ms. Laptop camera: both passed only 294 out of 875 (the camera gives only 10 pictures) |
| 19 | Two encoder calls | `collector_tests "[experiment][encoder]"`, collector 120 seconds | The same at 1.8 ms per picture. The collector results are the same | |
| 21.4 | Only the encoder 100 times | `tools/repeat_comparison.sh encoder 100` | 1.76 ms, 1.75 ms. The number of bytes is the same | Section 24.2: 5.08 ms, 5.12 ms. The number of bytes is the same (a machine with a different CPU) |
| 21.5 | Encoder in the collector for 30 seconds, 100 times | `tools/repeat_comparison.sh collector_encoder 100 30` | `x264` rejected 0. `ffmpeg` 8 sets in one run and 0 in the rest | Section 24.3: both rejected 0, dropped 0. Worst offset 0.016 ms, 0.049 ms |
| 21.6 | The packet queue at shutdown, collector 400 times | The runs of the two rows above | Dropped 0. Maximum 26 in 399 runs, 44 in 1 run | Collector 600 times: dropped 0. Maximum 26 in 600 runs |
| 22 | 1 hour for each HTTP client, with the server and the broker | `tools\soak.ps1 -HttpClient curl`, `-HttpClient httplib` | `curl`: 107,995 sets, rejected 0, worst 0.155 ms. `httplib`: 107,997, 0, 0.267 ms. Both 2.29 cores, memory stopped at 1,680 MB, send failures 0 | Section 24.4, `tools/soak.sh`: both 107,994 sets, rejected 0. Worst 0.008 ms, 0.033 ms. 4.7 cores, memory stopped at 1,880 MB, send failures 0 |
| 23 | Cost of counting repeated pictures, 1920x1080 | `collector_tests "[experiment][repeat]"` | 0.00003 ms if the first byte differs, 0.087 ms if the whole picture is compared, longest single one 0.51 ms | |
| 26 | 4K input. 1~4 4K channels among the four channels, 60 seconds each | `tools/step_channels.sh output/video4k 3840x2160 60 [decoder_threads] [preset]` | Configuration of the example file: rejected 7 / 1,791 with one 4K channel. `ultrafast`, 2 decoder threads: rejected and dropped 0 up to three 4K channels (5.56 cores, 2,439 MB). With four 4K channels no configuration passed (the best one has 4 rejected) | Linux PC (section 26.2): rejected 671 / 1,788 with one 4K channel with the configuration of the example file. `ultrafast`, 4 decoder threads: rejected and dropped 0 only with one 4K channel (8.30 cores, 1,975 MB). Not measured on the first machine |
| 27 | The same 4K input with the lock-free queue | `tools/step_channels.sh output/video4k 3840x2160 60 4 ultrafast "" lock_free` | The two conditions of `ultrafast`: the two queues are the same up to three 4K channels. The four channels with 4 decoder threads are the same at 2~4 rejected. The four channels with 2 threads are `mutex` 57, 82 and `lock_free` 2 (once, not repeated) | Linux PC (section 27.1): all 32 conditions. Total rejected 24,196 against 24,901, the conditions that passed and the conditions that did not pass are the same |
| 28 | The course of building and then removing the event loop structure (`UvLoop`, `MessageBus`, `StateSlot`) | No measurement. A record of the design | 8 tests passed, but the executable did not use it, so it was removed together with libuv on 2026-12-27 | The same source |
| 29 | Cost of allocating a new buffer for every picture. Four threads, one picture every 1/30 second, 1,200 pictures twice per condition | `./build/collector_tests "[allocation]"` | Average: for 1920x1080, new buffer 0.78~0.86 ms, pool 0.29~0.31 ms. For 3840x2160, 2.98~3.05 ms, 1.19~1.30 ms. The new buffer has 761 and 3,043 page faults per picture | Linux PC (section 29.2): for 1920x1080, new buffer 1.76~2.12 ms, pool 1.30~1.31 ms. For 3840x2160, 8.83~12.20 ms, 4.21~4.22 ms. The page faults of the new buffer are 0~496. Not measured on the first machine |
| 30 | Encoding the channels of one set together. `encoder.threads` 0, 1, 2 on the executables before and after the fix. 60 seconds once per condition | `STEP_COLLECTOR=... STEP_ENCODER_THREADS=... bash tools/step_channels.sh ...` | Four 1920x1080, at 1: in turn 2,639 frames dropped, together none dropped. Together with 1 drops nothing up to four 4K and uses 1,498 MB of memory (3,180 MB at 0). At 0 and 2 neither way drops anything | Linux PC (section 30.2): four 1920x1080, at 1 in turn 4,144 frames dropped, together none dropped and 845 MB (2,338 MB at 0). From two 4K on no combination keeps up, and the sets stored by together are the same or more (four 4K, 0: 306 against 516). Not measured on the first machine |
| 31 | The ways to wait for a tick, `spin` and `sleep`. Four 1920x1080, 240 seconds, twice per value | `STEP_TICK_WAIT=sleep STEP_ONLY_CHANNELS=4 bash tools/step_channels.sh output/testvideo 1920x1080 240` | Nothing rejected with either value. `spin`: worst between channels 99~216 us, worst lateness behind the tick 218~281 us, 2.42 cores. `sleep`: 200~316 us, 2,115~2,494 us, 2.26~2.27 cores | Linux PC (section 31.2): nothing rejected with either value. `spin`: 8~12 us, 14~20 us, 7.11~7.13 cores. `sleep`: 127~131 us, 247~254 us, 6.84~6.85 cores. Not measured on the first machine |
| 32 | The 1 hour run and 4K after the restructuring. The assignment's condition, `curl`, with the containers running | `tools\soak.ps1 -HttpClient curl -Seconds 3600 -Label curl_restructured`, `bash tools/step_channels.sh output/video4k 3840x2160 60 4 ultrafast` | 1 hour: 107,997 sets, rejected 0, missed ticks 0, dropped 0, worst offset 0.771 ms, 2.31 cores, 1,707 MB. 4K: up to three with the example configuration (rejected 0, 0, 1, 241), nothing rejected up to four with `ultrafast` and 4 decoder threads | Linux PC (section 32): 1 hour 107,995 sets, rejected 0, missed ticks 0, dropped 0, worst offset 0.072 ms, 7.02 cores, 2,353 MB. 4K up to one with `ultrafast` and 4 decoder threads. Changing the number of channels while running was done on the Linux PC with files, webcam and RTSP, and on Windows with webcam and RTSP (section 32.3). The full disk was done only on the Linux PC in this row (Windows is row 33). Not measured on the first machine |
| 33 | Failure handling of the sensor file and the disk usage limit. Memory disk, 4 file channels, interval of 10 seconds | After filling the disk with `fallocate`, `./build/collector --config ... --duration 75` (full disk), `--duration 115` with `stop`, `start` (limit 90) | 1 GB NTFS virtual disk (section 33.3). Full disk: the four channels stopped storing after 19 seconds and stored again 1 second after space was freed, 2,245 sets, rejected 0, missed ticks 0, 752 sensor rows read, 647 rows written and 104 rows counted as failures, the file also has 647 rows. Limit 90: the four channels and the sensor stopped storing at usage 91, the free space did not change from 89 MB, collection continued up to 2,114 sets, storing again after `stop` and `start` | Full disk: 753 sensor rows read, 611 rows written and 141 rows counted as failures, the file also has 611 rows, no file of length 0. Limit 90: the four channels and the sensor stopped storing at usage 90, the free space did not change from 789 MB, collection continued up to 2,100 sets, storing again after `stop` and `start` (section 33) |
| 34 | `tick_wait` with no core left over and for 1 hour. Eight load processes of normal priority, one per logical core | `tools\soak.ps1 -HttpClient curl -Seconds 600 -TickWait spin -LoadProcesses 8 -Label spin_load` (also `-TickWait sleep`), `tools\soak.ps1 -HttpClient curl -Seconds 3600 -TickWait sleep -Label sleep_1h` | `sleep`, 1 hour, no load: 107,995 sets, rejected 0, missed ticks 0, worst offset 0.451 ms, 2.15 cores, 1,707 MB. `sleep`, load, 10 minutes: 17,990 sets, rejected 0, 20 frames dropped at the frame queue. `spin`, load, 10 minutes, two runs: 17,994 of 17,995 rejected in one, 0 of 17,997 in the other. Scheduler record of one missed tick: the ready thread waited 9.36 ms behind threads of its own priority while three cores ran priority 8 | Linux PC, twelve load processes (section 35). `sleep`, 1 hour, no load: 107,996 sets, rejected 0, missed ticks 0, worst offset 0.194 ms, 6.92 cores, 2,353 MB. `sleep`, load, 10 minutes: 168 of 17,993 rejected. `spin`, load, 10 minutes, two runs: 141 of 17,981 and 192 of 17,970 rejected. The missed ticks there are long reads, not late wake-ups |
| 35 | The collector in its container, 60 seconds, four 1920x1080 files at 30 fps | `docker compose --env-file docker/versions.env --profile collector up -d` | Docker Desktop: 1,795 sets, rejected 0, worst offset 0.222 ms, exit code 0 | Linux PC: 1,795 sets, rejected 1, worst offset 2.359 ms, thread priority not raised, exit code 0. With `SYS_NICE` and `rtprio` 20 added: 1,794 sets, rejected 0, worst offset 0.006 ms. With them in `compose.yaml`: 1,794 sets, rejected 0, worst offset 0.001 ms, priority raised |
| | Unit tests | `collector_tests` | 452 of 456 passed, 4 were skipped because there is no broker (2026-12-31) | 452 of 456 passed on the Linux PC, 4 were skipped (2026-12-31) |

## 4. The order to run on Linux

This is the order for filling the empty cells of the table above. The earlier step must pass before going on to the next.

| Order | What to do | Row to fill |
| --- | --- | --- |
| 1 | Run `3rdparty/build_3rdparty.sh` again. FFmpeg must include libx264 and `pkg-config` is needed. SQLite, curl and ccap come in newly | 4 |
| 2 | `build_project_linux.sh`, 278 unit tests | Unit tests |
| 3 | `tools/run_integration_test.sh`, containers, collector 60 seconds, commands | 7.1 |
| 4 | The assignment's condition, 120 seconds. With and without real-time priority | 8 |
| 5 | The five stages of `tools/repeat_comparison.sh`, 100 times each. Done (2026-12-13 ~ 23, section 24) | 21 |
| 6 | preset, encoder threads, decoder threads. `tools/benchmark.ps1` is a PowerShell script, so it does not run as it is on Linux | 3.1, 16 |
| 7 | 1 hour for each HTTP client. The one for Linux is `tools/soak.sh`. Done (2026-12-13 ~ 14, section 24.4) | 7.2, 22 |

## 5. Cautions when comparing

- The Linux machine has 4 cores 8 threads. On 2026-12-01 the frame queue overflowed at `veryfast` (section 8), and in the 1 hour run of 2026-12-13 it used 4.7 cores with nothing dropped (section 24.4). Encoding one picture takes 2.9 times as long as on the Windows machine (section 24.2). The times and the CPU have the difference of the machines mixed in.
- The camera was measured by plugging the same C920 into the two machines. The exposure is the same value, -6 on Windows and 15.6 ms on Linux. The laptop camera of Linux has no counterpart on Windows.
- A public RTSP stream has different circumstances on every run. It cannot be compared by the total of rejected sets and must be divided by cause (section 13.2).
- On the second Linux machine (6 cores 12 threads), the build, the unit tests, the integration tests, two 1 hour runs and the five stages of 100 repetitions were repeated (section 25). Both 1 hour runs had nothing rejected or dropped and used 5.8 cores. The webcam is one C920 and nothing was rejected in all 200 runs of the collector. Only the ccap of run 1 of the camera stage was at 5 pictures per second. This is because ccap opens the camera as it is when the camera is left in an uncompressed format (section 25.9). The number of threads (118) and the number of bytes the encoder produced (189,933) differ from the first machine because of the number of processors: when the processors are reduced to 8, they become the same at 86 and 185,000. When the number of encoder threads is kept the same, the numbers of bytes of Windows and Linux are the same (section 25.8).
- The memory is the maximum of the working set on Windows. On Linux only section 26 was measured with the maximum resident size of `/usr/bin/time`, and the other sections are the samples of `tools/soak.sh`.
