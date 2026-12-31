# Experiment Records

These are the measurements used as the basis when the values were chosen. The machine is Windows 11, Ryzen 7 7800X3D (8 cores), `Release` build, 2026-11-29.

The table that gathers each test into one line, the chosen values, and the results on Windows and Linux are in [comparison.md](comparison.md). When a new test is done, a section is written here and a line is added to that table.

> A note for reading the records. On 2026-11-30 the log tag of the status sending thread was changed from `http` to `status`. In logs taken before that, the same line appears as `[http   ]`. The run logs stored in this folder were run without the server and the broker or contain only the main lines, so they hold no line with that tag, and therefore there is nothing to fix. The run log files are left as they were printed at the time.

## 1. Thread count, waiting slots and keep-alive time of the status server

This is how to run it again. The table is printed to standard output. It takes about 10 minutes.

```bat
build\collector_tests.exe "[experiment]"
```

The server uses one thread per connection. Two things hold a thread. One is a client that idles with the connection kept open (keep-alive), and the other is a command that waits for the acknowledgement of the broker. The collector sends a status and gives up if there is no response within 3 s.

### 1.1 Thread count (`server_threads.csv`)

One status was sent while 0, 1, 2 or 4 idle clients and 0, 1 or 2 waiting commands were held. Each combination gives 12 cases. A command holds a thread for 3 s.

| keep-alive time | 2 threads | 3 | 4 | 6 | 8 |
| --- | --- | --- | --- | --- | --- |
| 5 s (library default) | 5 / 12 | 11 / 12 | 9 / 12 | 12 / 12 | 12 / 12 |
| 2 s | 10 / 12 | 12 / 12 | 12 / 12 | 12 / 12 | 12 / 12 |

It is read as follows.

- If the number of holders is smaller than the thread count, the status is handled within 15 ms. The threads needed are `idle clients + waiting commands + 1`.
- If there are more than that, the status waits until someone lets go of a thread. With a keep-alive of 5 s it exceeds the 3 s of the collector and fails. Even with 4 threads it failed when there were 4 idle clients.
- With a keep-alive of 2 s the status that waited is handled at 1.9 s. With 3 or more threads there was no failure.

### 1.2 Waiting slots (`server_waiting.csv`)

8 statuses were sent at once while 1 or 3 commands held threads. This is far more than the real load of this system (one every 20 s).

| Waiting slots | Number received with 4 threads | Overflowing requests |
| --- | --- | --- |
| 1 | 2 ~ 6 | The connection was closed within 15 ms |
| 4 | 5 ~ 8 | Same as above |
| 10 | All 8 | None |
| 64 | All 8 | None. No difference from 10 |

With 1 thread and 10 or more waiting slots, when 3 commands each held for 3 s, all 8 failed after waiting 3 s. With 1 slot the same 8 were cut off at once. A long line only delays the failure.

### 1.3 Chosen values

| Value | Chosen value | Basis |
| --- | --- | --- |
| keep-alive time | 2 s | It must be shorter than the 3 s response limit of the collector for a status that waited to survive |
| Threads | 4 | 2 idle clients + 1 command + 1 status. Even beyond that it is handled within 2 s |
| Waiting slots | 10 | Computed from the arrival rate it is 3 ~ 4 (3 s x about 1 Hz). A burst of twice that was received in full and 64 gave no gain |

## 2. Synchronization between channels

The condition is the same as the assignment. 4 channels, 1920x1080, 30 fps, preset `veryfast`, sensor period 100 ms. The input is the files made with `tools/make_test_video.sh 4 60 30 output/testvideo`.

### 2.1 Measurements with different structures

| Structure | Time | Sets | Rejected | Worst offset |
| --- | --- | --- | --- | --- |
| Each channel wakes up on its own timer | 215 s | 6,444 | 4 | 5.198 ms |
| One trigger thread releases them together. No waiting | 120 s twice | 7,181 | 8. All incomplete sets | 0.445 ms |
| In addition, it waits for a channel that is not ready. Yields while waiting | 120 s five times | Table 2.2 | 0 ~ 1 per limit | 0.78 ~ 4.69 ms |
| The yield is removed from the above and it waits holding the core | 300 s twice | Table 2.3 | 0 ~ 3 | 0.224 ~ 0.627 ms |

### 2.2 Waiting limit, yielding while waiting (`release_wait_yield.csv`)

| Limit | Rejected | Worst offset | Skipped ticks | Ticks released without a channel after the limit passed |
| --- | --- | --- | --- | --- |
| 0 ms | 9 | 0.80 ms | 42 | 14 |
| 2 ms | 0 | 0.78 ms | 0 | 0 |
| 4 ms | 1 | 2.99 ms | 0 | 0 |
| 8 ms | 1 | 4.69 ms | 0 | 0 |
| 16 ms | 1 | 2.86 ms | 0 | 0 |

Without waiting, incomplete sets appear. With waiting they disappear, but an offset over 2 ms appeared now and then regardless of the limit. It was taken that another thread used the core of a thread that yielded while waiting for the trigger for a few ms.

### 2.3 Waiting limit, waiting while holding the core (`release_wait_spin.csv`)

| Limit | Time | Sets | Rejected | Worst offset | Delayed ticks | Ticks released without a channel | Average CPU | Peak memory |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 2 ms | 300 s | 8,996 | 3 | 0.224 ms | 45 | 3 | 2.45 cores | 1,882 MB |
| 8 ms | 300 s | 8,993 | 0 | 0.627 ms | 43 | 3 | 2.44 cores | 1,873 MB |

After the yield was removed there was no offset over 2 ms during 600 s. With the 2 ms limit, the read of one channel was late and 3 sets appeared without that channel. With the 8 ms limit there was no rejected set.

In the 8 ms run the reads of all four channels stopped at the same time for about 115 ms once. No frame was made for the 3 ticks during that time. It is a gap that is not counted as rejected and it is recorded in `unwaited_ticks`. It is not a length that the limit can cover.

The run logs are `run_spin_wait2_300s.txt` and `run_spin_wait8_300s.txt`.

### 2.4 1 hour run (`long_run.csv`)

It was run for 3,600 s with the same assignment's condition and a limit of 8 ms. Without the server and the broker.

| Time | Sets | Within 2 ms | Rejected | Worst offset | Delayed ticks | Ticks released without a channel | Longest read | Average CPU | Peak memory | Queue drops |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 3,600 s | 107,995 | 107,993 | 2 | 0.434 ms | 381 | 2 | 43.2 ms | 2.39 cores | 1,879 MB | 0 |

- Among the sets where all four channels gathered, none exceeded 2 ms. The worst is 0.434 ms.
- The 2 rejected sets are cases where the read of one channel (number 3) became longer than the 8 ms limit, and the trigger released the other three without that channel. A set of 3 frames was rejected as incomplete, and both times it recovered at the very next tick.
- One (tick 73801) was right after the input file was rewound to the start. The cause of the other (tick 31350) was not established.
- The rejected count was 0 in the 300 s runs not because the 8 ms limit removes such events but because they are rare. 2 in 1 hour, about 2 per 100,000 sets.
- The stored files are 80 (4 channels, 20 intervals of 180 s), 7.9 GB. There was no write failure and no queue drop. The peak memory is at the same level as the 300 s run (1,873 MB), so it did not grow during the hour.

The run log is `run_long_wait8_3600s.txt`.

### 2.5 Chosen values

| Value | Chosen value | Basis |
| --- | --- | --- |
| `capture.release_wait_ms` | 8 | 0 rejected in 300 s, 2 in 3,600 s. 2 ms gave 3 in 300 s |
| How it waits for the trigger | Holds the core without yielding | When yielding it exceeded 2 ms about once per 120 s, and when holding there was none in 600 s |

## 3. CPU and memory

These are the values of table 2.3. Under the assignment's condition the average is 2.44 cores (of 8 cores) and the peak memory is 1,873 MB. No frame or packet was dropped from a queue.

### 3.1 Comparison by preset (`preset_comparison.csv`)

Under the same assignment's condition only the preset of x264 was changed and each was measured for 120 s. Without the server and the broker, waiting limit 8 ms.

| preset | Sets | Rejected | Worst offset | Average CPU | Peak memory | Queue drops | Packet queue maximum (ceiling 64) | Bitrate per channel |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `ultrafast` | 3,597 | 0 | 0.518 ms | 1.43 cores | 955 MB | 0 | 13 | 13.6 Mbit/s |
| `superfast` | 3,596 | 0 | 0.210 ms | 1.97 cores | 1,687 MB | 0 | 19 | 8.9 Mbit/s |
| `veryfast` (default) | 3,595 | 0 | 0.160 ms | 2.36 cores | 1,873 MB | 0 | 26 | 4.6 Mbit/s |
| `faster` | 3,594 | 0 | 0.106 ms | 3.28 cores | 2,140 MB | 0 | 36 | 5.0 Mbit/s |
| `medium` | 3,595 | 0 | 0.194 ms | 4.04 cores | 2,782 MB | 0 | 56 | 5.1 Mbit/s |

- None of the five presets had a rejected set or a queue drop. Synchronization holds regardless of the load of the encoder.
- `veryfast` has the smallest files and its CPU is in the middle. `faster` and `medium` used more CPU and memory and the files still did not shrink. The default is kept as `veryfast`.
- With `medium` the packet queue filled to 56 of the ceiling 64. This maximum arose at shutdown, not during the run (section 20). The frame queue did not exceed one set (4) with any preset.
- The test video is a synthetic pattern (`testsrc2`). With real camera video the size and the order of the bitrates can differ. The order of CPU and memory is expected to be the same because it is the nature of the preset, but it was not measured.

## 4. Record of following the README as written

The repository was fetched into a new folder and the commands of the README were run in the written order (2026-11-30). It was done twice. The build and run sections that were in the README at that time were moved to `docs/usage.md` on 2026-12-30. The section numbers are unchanged.

In the first one the image build (`build_docker_window.bat`) failed. One loop in the server code was caught by a GCC warning (`-Werror=range-loop-construct`), and the compiler on Windows does not give that warning, so it had not shown up until then. The run steps after it passed because an image made earlier remained on the PC. It was done again after the fix.

This is the result of the second one (commit `bd22d0e`).

| README section | Command | Result |
| --- | --- | --- |
| 2 | `build_3rdparty_window.bat` | Passed. 615 s. x264, FFmpeg, OpenCV, OpenSSL |
| 2 | `build_project_window.bat` | Passed. 69 s. Unit tests passed |
| 2 | `build_docker_window.bat` | Passed. 17 s (the base image is cached) |
| 3.1 | `bash tools/run_integration_test.sh` | Passed. 17 checks |
| 3.2, 3.4 | compose start, collector for 45 s, `GET /status` | Passed. 4 statuses delivered, 0 failures |
| 3.5 | `bash tools/make_test_certs.sh`, TLS compose start, collector for 50 s | Passed. HTTPS query 200, refused without the CA, a `stop` sent over HTTPS stopped the collector through TLS MQTT |

The output is `readme_walkthrough.txt`. In the run of 200 s under the assignment's condition during the first one, all 3,970 sets passed and the worst offset was 0.798 ms.

Two things were learned while following it. A `.bat` must be run in a normal command window or PowerShell. When it is started inside Git Bash, its environment variables are passed on to MSYS2 and the extraction fails. The curl that ships with Windows asks the test CA for a revocation list, so `--ssl-no-revoke` is needed. Both were written in the README.

## 5. Real webcam (2026-12-01)

One USB camera was set as channel 0 and the other three channels were test video files. Without the server and the broker, preset `veryfast`, waiting limit 8 ms.

| `capture.fps` | Time | Sets | Within 2 ms | Rejected | Worst offset | fps of the webcam channel | Longest read of the webcam |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 30 | 30 s | 833 | 688 | 145 | 0.197 ms | 24.19 | 497 ms |
| 25 | 60 s | 1,448 | 1,447 | 1 | 0.265 ms | 25.00 | 204 ms |

- The camera opened at 1920x1080, and 30 fps was requested but it reported 25 fps. It also delivered only 25 fps in practice.
- With the 30 fps setting, the webcam has no frame about once in six ticks. The set of that tick is rejected as an incomplete set of 3 frames. It is the result of giving a tick faster than the rate the device delivers, and it is recorded as rejected.
- With the 25 fps setting there is 1 rejected set. At tick 876 one read of the camera took 204 ms.
- The stored file of the webcam channel is 1920x1080, 1,447 frames, and one picture was extracted and checked by eye to be the video of the camera.
- Opening the camera took about 2 s. A file takes 0.02 s.
- There is one camera, so the case of using several webcams together was not verified. Whether this camera has another mode that delivers 30 fps was not checked either.

The run logs are `run_webcam_30fps_30s.txt` and `run_webcam_25fps_60s.txt`.

## 6. Cause of the missed ticks (2026-12-01)

The cause of one of the 2 rejected sets in the 1 hour run (section 2.4) was unknown. A record (`tick missed`) that leaves the time since the previous frame by interval for each missed tick was added and it was run again. The assignment's condition, waiting limit 8 ms, no read-ahead. The run was cut off at 54 minutes (`run_missed_tick_54min.txt`).

| Tick | Channel | Previous read | Time it was ready (relative to the tick) | Type |
| --- | --- | --- | --- | --- |
| 3363 | 0 | 0.9 ms | Waiting since 32.4 ms before | Late wake-up |
| 5116 | 3 | 1.0 ms | Waiting since 32.4 ms before | Late wake-up |
| 74069 | 3 | 1.1 ms | Waiting since 32.3 ms before | Late wake-up |
| 78071 | 3 | 1.3 ms | Waiting since 32.0 ms before | Late wake-up |
| 4591, 5117 | Several channels | 1 ms or less | 8~17 ms after | The trigger of the previous tick itself was 41~49 ms late |

- There are two types. A **long read** is a case where decoding exceeded the tick interval, and 43 ms and 51 ms were observed in the earlier runs. A **late wake-up** is a case where the thread was already waiting and received the trigger 2 ms before the tick but still could not run within 10 ms.
- Every one-channel rejection of this run was a late wake-up. The reads were around 1 ms.
- The long read was removed by the read-ahead of the file channels (`capture.read_ahead_frames`). The worst read of a file channel went down from about 30 ms to 0.02 ms.
- The late wake-up is the work of the scheduler and has nothing to do with the read-ahead. Why the scheduler was late was not established.

## 7. smoke, soak, RTSP (2026-12-01)

It was measured with the code that has the read-ahead. The input is a camera recording (3840x2160, 15 fps) made into four files of 1920x1080, 30 fps, 60 s with `tools/make_test_video.sh`. At 8.6 Mbit/s per channel it is heavier than the test pattern (4.6 Mbit/s).

### 7.1 smoke (Windows, `smoke_windows.txt`)

| Step | Result |
| --- | --- |
| `tools/run_integration_test.sh` | 17 items passed. 447 sets, worst offset 0.164 ms |
| Container start, collector for 60 s | Exit code 0. All 797 sets passed, worst offset 0.088 ms |
| `GET /status` | 200, `state` is `running` |
| `stop` and `start` of `POST /control` | Both 200. The collector stopped and then started again |

### 7.2 1 hour soak (Windows, `soak_windows_samples.csv`, `run_soak_windows_3600s.txt`)

The collector, the status server and the broker were all started and it was run for 3,600 s. Every minute the process was measured and `GET /status` was called.

| Item | Value |
| --- | --- |
| Sets | 107,995 verified, 107,990 passed, 5 rejected |
| Worst offset | 0.443 ms |
| Queue drops, write failures | 0, 0 |
| Stored | 80 videos, 20 sensor files, 16 GB |
| Status sending | HTTP 180, MQTT 180. 0 failures, 0 retries. 0 broker disconnections |
| `GET /status` | All 60 were 200 |
| Memory (working set) | 1,971 MB at 1 minute, 2,060 MB at 14 minutes, 2,075 MB at 29 minutes, 2,076 MB at 59 minutes |
| Handles, threads | Constant at 389, 119 |
| Average CPU | 3.34 cores |

- All 5 rejected sets are late wake-ups with one channel missing (section 6). The reads were 0.002~0.004 ms.
- The rejections were concentrated in the 5 minutes of 06:54~06:59, and there were none for the 47 minutes after that.
- The memory rose by about 90 MB in the first 15 minutes and then stopped. The numbers of handles and threads did not change.

### 7.3 RTSP (`run_rtsp_4ch_120s.txt`)

Four RTSP streams of public traffic CCTV were received as four channels. Two at 640x480, two at 720x480. 120 s.

| Sets | Passed | Rejected | Worst offset | Queue drops |
| --- | --- | --- | --- | --- |
| 3,525 | 3,525 | 0 | 0.099 ms | 0 |

A 40 s run that mixed one stream and three files also passed in full, and one picture was extracted from the stored channel and checked to be the real scene.

## 8. Linux (2026-12-01)

Ubuntu 24.04.4, GCC 13.3, i7-1165G7 (4 cores 8 threads), 15 GB of memory.

| Step | Result |
| --- | --- |
| `3rdparty/build_3rdparty.sh` | Passed. At first it failed at the first step because of the CRLF line ends of x264, and it passed after the fix |
| `build_project_linux.sh` | Passed. No warning with `-Wall -Wextra -Wpedantic -Werror`. Unit tests passed |
| `build_docker_linux.sh` | Two images built |
| `tools/run_integration_test.sh` | 17 items passed. Worst offset 0.019 ms |

The assignment's condition (4 channels, 1920x1080, 30 fps, `veryfast`) for 120 s:

| Configuration | Missed ticks | Rejected | Worst offset | Frame queue drops | Stored sets |
| --- | --- | --- | --- | --- | --- |
| No priority, no read-ahead | 33 | 601 | 13.0 ms | 0 | 2,995 |
| No priority, read-ahead 4 | 28 | 668 | 12.7 ms | 0 | 2,929 |
| Real-time priority, read-ahead 4 | 0 | 0 | 0.004 ms | 1,160 | 3,305 |

- Without a priority almost all missed ticks were late wake-ups (26 of 28). The read-ahead alone did not improve it.
- When the real-time priority (the lowest value of `SCHED_FIFO`) was given, the missed ticks and the rejected sets became 0. The problem of synchronization was scheduling.
- In return the encoding fell behind, the frame queue filled up and 1,160 frames were dropped. The 4 cores of this machine cannot encode four 1080p channels at 30 fps. The drops are recorded as `frame_dropped` of the queue.
- Lighter conditions (number of channels, preset, fps) and long runs were not measured.

Cameras: the laptop camera (`/dev/video0`) and a USB camera (`/dev/video2`) were opened together as two of the four channels. With the default format of V4L2 (YUYV) they opened only at 1280x720 10 fps and 640x480, so Motion-JPEG was requested, and after that they opened at 1280x720 and 1920x1080 25 fps and both were stored. The laptop camera reported 30 fps and delivered only about 10 fps. The cause was not checked.

## 9. One webcam and three RTSP streams, rejections right after the start (2026-12-05)

Windows. Channel 0 is a USB camera (opened at 1920x1080, 30 fps), channels 1~3 are RTSP streams of public traffic CCTV. `capture.fps` 30, waiting limit 8 ms.

| Run | Time the ticks ran | Sets | Passed | Rejected | Worst offset | Distribution of the missed ticks |
| --- | --- | --- | --- | --- | --- | --- |
| Before the fix (`run_webcam_rtsp_before.txt`) | 83 s | 2,478 | 2,420 | 58 | 1.669 ms | All 22 within 45 s after the start |
| After the fix (`run_webcam_rtsp_after.txt`) | 140 s | 4,209 | 4,203 | 6 | 0.164 ms | 7 scattered over the whole run. 0 in the start period |

There were two causes.

- **The ticks started before the first frame.** An input was taken as ready as soon as it was opened, and the clock was started 200 ms later. The first read of the camera took about 600 ms, so the first 13 ticks had no frame of the camera. The same 13 occurred even when it was run with only one webcam and three files.
- **The streams were not read while the camera was opening.** The camera took 35~42 s to open. During that time the three streams were open and not read, and at the 6 s point of the run the reads became as long as 143 ms and 873 ms.

There are two measures (section 4.12 of the design document).

- A channel is taken as ready only after it holds the first frame.
- While waiting for the last channel, a live input keeps reading and drops the earlier frames. In the run after the fix the three streams dropped 972, 1,067 and 1,165 frames each. A file is not kept reading.

What remains:

- The 6 after the fix are cases where one frame of the camera or a stream came 44~74 ms after the previous frame. It exceeds the tick interval of 33 ms and the waiting limit of 8 ms, so that tick is missed. It is the speed of the device and the network, and it cannot be read ahead like a file.
- The run before the fix also had 9 late wake-ups (section 6), and the run after the fix had none. Why they disappeared together with the stall of the streams was not checked.
- Why the camera takes 35~42 s to open was not checked. Another USB camera used earlier took 2 s.
- It is a comparison of one run each. A longer run was not done.

The sizes of 13 public streams were checked. 9 were 640x480, 3 were 720x480, 1 was 1920x1080 and none was 3840x2160.

## 10. Memory of the read-ahead, time to open the webcam (2026-12-05)

### 10.1 Number of frames read ahead and memory (`read_ahead_memory.csv`)

The assignment's condition (4 channels, 1920x1080, 30 fps, `veryfast`), 60 s each.

| `capture.read_ahead_frames` | Peak memory (working set) | Compared with 0 frames | Average CPU | Rejected |
| --- | --- | --- | --- | --- |
| 0 | 1,874 MB | | 2.48 cores | 1 |
| 1 | 1,886 MB | +12 MB | 2.46 cores | 0 |
| 4 (default) | 1,922 MB | +48 MB | 2.49 cores | 0 |
| 8 | 1,968 MB | +94 MB | 2.49 cores | 0 |
| 16 (the limit at the time of measurement) | 2,064 MB | +190 MB | 2.43 cores | 0 |

- Each added frame adds 11.9 MB in total over the four channels. One frame per channel is 2.97 MB, which matches the size of one 1920x1080 I420 frame (3.11 MB).
- The limit of 16 frames is 190 MB, 47.5 MB per channel. The "about 50 MB per channel" written earlier from calculation was confirmed by measurement.
- The CPU does not depend on the number of frames.
- Setting the limit to 16 was itself not a value that came from measurement. The longest delay seen in file reads is 51 ms, which is less than two frames, and there was no rejected set with the default of 4 frames. This measurement shows nothing gained beyond 8 frames, so the limit was lowered to 8 (user decision 2026-12-06). 8 frames are 0.27 s worth and 94 MB.

### 10.2 Time to open the webcam

A USB camera (HD Pro Webcam C920) was set as channel 0 and the collector was run several times in a row.

| Run | Time taken to open |
| --- | --- |
| Before the fix, run 1 | 42.3 s |
| Before the fix, run 2 | 42.1 s |
| Before the fix, run 3 | 43.0 s |
| Environment variable `OPENCV_VIDEOIO_MSMF_ENABLE_HW_TRANSFORMS=0` | 0.5 s |
| After the fix (without the environment variable) | 0.6 s |

- It was not slow only the first time. It took 42 s every time.
- OpenCV turns on hardware transforms by default when it opens a camera with Media Foundation of Windows. With this camera that negotiation used 42 s. With it off it is 0.5 s.
- The collector only converts the color of the frames from the camera on the CPU, so it does not need hardware transforms. It was made to turn that setting off before opening the camera. If the user has set the environment variable directly, it is left as it is.
- Another USB camera used earlier opened in 2 s even before the fix. It differs by camera.
- Reading the first frame takes about 0.6 s even after the fix. The ticks start after that (section 9).

## 11. Attempt to reproduce the late wake-up, thread priority (2026-12-05)

A late wake-up (section 6) is a capture thread that was waiting and could not run within 10 ms after the trigger. Windows, the assignment's condition (4 file channels), without the server and the broker.

### 11.1 Reproduction attempts

| Condition | Time | Sets | Late wake-ups | Rejected | Worst offset |
| --- | --- | --- | --- | --- | --- |
| Two processes (PowerShell, ping) newly started every 2 s | 300 s | 8,994 | 0 | 0 | 0.338 ms |
| Eight RTSP streams received in the background | 300 s | 8,993 | 0 | 0 | 0.214 ms |

What was running at the time the rejections were concentrated in the soak of section 7.2 (process starts, network reception) was imitated, but not one occurred. There is no basis to take these two as the cause.

### 11.2 Two collectors that differ only in priority run together

Two collectors were run with the same input during the same 30 minutes. In one the capture threads and the trigger thread are `THREAD_PRIORITY_HIGHEST`, in the other `THREAD_PRIORITY_TIME_CRITICAL`. If something disturbs the PC, both go through it together.

| Priority | Sets | Late wake-ups | Long reads | Rejected | Worst offset | Worst delay of a tick | Ticks that were waited for | Frame queue drops |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `HIGHEST` | 53,379 | 12 | 2 | 17 | 0.544 ms | 23.0 ms | 1,431 | 2,471 |
| `TIME_CRITICAL` | 53,006 | 3 (three channels at the same one tick) | 3 (the same one tick) | 3 | 0.230 ms | 9.7 ms | 575 | 3,952 |

- When the priority was raised by one step, the late wake-ups went from 12 down to a single event. The collector was changed to `TIME_CRITICAL`. It is the highest value that a thread of a normal process can have and it needs no privilege.
- The PC was overloaded because two collectors ran together. In both the frame queue overflowed and frames were dropped. The absolute counts differ from when only one collector runs.
- Which thread pushed out the capture thread was not seen here. The result of looking at one case with the scheduler record is in section 15.
- It did not become 0. In the 1 hour run of section 12 there were also 15.

## 12. One webcam and three 1080p RTSP streams, 1 hour soak (2026-12-06)

Windows. Channel 0 is a USB camera (HD Pro Webcam C920, 1920x1080, 30 fps), channels 1~3 are RTSP streams of public traffic CCTV (all 1920x1080, 30 fps). The collector, the status server and the broker were all started, 3,600 s. The capture threads are `TIME_CRITICAL`. The records are `run_soak_webcam_rtsp_3600s.txt` and `soak_webcam_rtsp_samples.csv`.

| Item | Value |
| --- | --- |
| Sets | 107,921 verified, 106,346 passed, 1,575 rejected (1.46 %) |
| Worst offset of the sets that passed | 0.954 ms |
| Queue drops, write failures | 0, 0 |
| Stored | 80 videos, 20 sensor files, 2.3 GB |
| Status sending | HTTP 180, MQTT 180. 0 failures, 0 retries. 0 broker disconnections |
| `GET /status` | All 60 were 200 |
| Memory (working set) | 1,854 MB at 1 minute, 1,938 MB at 10 minutes, 1,977 MB at 30 minutes, 1,925 MB at 50 minutes, 1,917 MB at 59 minutes |
| Handles, threads | Constant at about 1,100 and about 142 |
| Average CPU | 2.23 cores |

The 1,575 rejected sets were divided by the record of the missed ticks.

| Cause | Events | Rejected sets | Channel |
| --- | --- | --- | --- |
| A stream stopped for 0.95~5 s | 9 | 1,505 | 505 in 5 events on channel 2, 1,000 in 4 events on channel 3 |
| One frame came late (read 40~219 ms) | 39 | 51 | 36 in 31 events on the webcam, 15 in 8 events on the streams |
| Late wake-up | 15 | 19 | 9 events on channel 1, 6 events on channel 2 |

- 96 % of the rejected sets are public streams that stopped. In four of the stops the connection was lost and it connected again (channel 3 three times at 01:02~01:03, channel 2 once at 01:34). The collector recorded the disconnection and connected again 2 s later, and the run continued.
- One frame came late 39 times in 1 hour. 31 of them are the webcam.
- All 15 late wake-ups occurred on two stream channels (1, 2), and there was not one on the webcam and channel 3. The records all have the same shape: the read ended in about 1 ms and the thread had been waiting since 32 ms before the tick. Why it is only these two channels was not established.
- The memory did not grow. The queues did not overflow even once.
- The stability of the public streams differs from run to run. In the 1 minute check just before, another stream stopped for 3 s and was then disconnected, and 227 of 1,691 sets were rejected.

## 13. Jitter buffer of the live input (2026-12-06)

When one frame of a camera or a stream comes late, that tick is missed (section 12, 39 times in 1 hour). A buffer that holds a few frames was put in front of the live input (`JitterBufferVideoSource`, `capture.jitter_buffer_frames`, default 3). Section 4.13 of the design document.

### 13.1 Dropping when full did not fit

At first the buffer was made to drop the oldest frame when it was full. It was run for 120 s with the same input as section 12.

| Method | Time | Sets | Rejected | Buffer of the stream channels |
| --- | --- | --- | --- | --- |
| Drops the oldest when full | 120 s | 3,520 | 248 | Each channel dropped 133~182 frames and was empty 163~212 times |
| Does not read and waits when full | 180 s | 5,200 | 1 | No drop |

- An RTSP stream sends frames in bursts. After the amount beyond the buffer (4 frames) is dropped, the buffer is empty until the next burst comes.
- With the waiting method the amount beyond it stays on the connection side and is read in turn. It is the same behavior as when there was no buffer.

### 13.2 1 hour soak (`run_soak_webcam_rtsp_jitter_3600s.txt`, `soak_webcam_rtsp_jitter_samples.csv`)

The same input and configuration as section 12, with a jitter buffer of 3 frames.

| Item | No buffer (section 12) | Buffer of 3 frames |
| --- | --- | --- |
| Sets | 107,921 | 107,542 |
| Rejected | 1,575 (1.46 %) | 1,752 (1.63 %) |
| Worst offset of the passed sets | 0.954 ms | 1.167 ms |
| Queue drops, write failures | 0, 0 | 0, 0 |
| Status send failures | 0 | 0 |
| Memory (working set), largest sample | 1,987 MB | 2,018 MB |
| Average CPU | 2.23 cores | 2.21 cores |

The rejected sets were divided by cause.

| Cause | No buffer: events, sets | Buffer of 3 frames: events, sets |
| --- | --- | --- |
| A stream stopped for more than 1 second | 9, 1,505 | 4, 1,693 |
| A shorter delay | 39, 51 | 16, 57 |
| Late wake-up | 15, 19 | 2, 2 |

The short delays divided by channel are as follows.

| Channel | No buffer | Buffer of 3 frames |
| --- | --- | --- |
| Webcam | 31 times, 36 sets. All were cases where one frame came 40~108 ms late | 7 times, 43 sets. Of these, 2 times (2 sets) were the delay of one frame, and 5 times (41 sets) were two periods (02:28, 02:48) in which the camera gave no frame for 0.3~0.6 seconds |
| The three streams | 8 times, 15 sets | 9 times, 14 sets |

- The cases where one frame was late on the webcam fell from 31 times to 2 times. This is what the buffer was meant to handle.
- A period in which the camera stops for more than 0.3 seconds cannot be covered by a buffer of 3 frames (0.1 seconds). There was no such period in the earlier 1 hour (the longest read was 108 ms). It could not be told whether the buffer caused it or whether it was the condition of the camera at that time.
- The short delays of the stream channels did not change.
- Most of the rejected sets in both runs came from the public streams stopping, and that amount differs from run to run. The two runs cannot be compared by the total of rejected sets.
- Late wake-ups on the stream channels went from 15 cases to 0 cases. With the buffer, the decoding of a stream moves from the capture thread to the thread of the buffer. Whether that is the reason was not verified.
- The remaining 2 late wake-ups (webcam, 03:01) and the worst offset of 1.167 ms (03:03) occurred in the last 20 minutes. In the 40 minutes before that, the worst offset was 0.952 ms and there was no late wake-up.
- The two runs are one run each at different times of day. They are not a comparison run side by side at the same time.

### 13.3 Values

- The default of 3 frames is a user decision (2026-12-06). It was sized to cover the late frames (40~108 ms) seen in section 12. Other frame counts were not measured.
- The upper limit of the range 0~8 is a value matched to the limit of the read-ahead. 8 frames is a delay of 0.27 seconds.
- The waits inside the buffer (20 ms waiting for a frame, 5 ms before reading again, a log interval of 1 second) are values chosen by the implementation and were not measured.

## 14. Size and time of the status history (2026-12-06)

When the status server is started with `--db <file>`, it keeps every status it receives in a SQLite file and serves them with `GET /status/history?limit=N` (user decision 2026-12-06). Three values chosen by the implementation were measured. The server was `status_server.exe` on Windows, and the requests were sent one after another over one connection from the same PC. The status was one that the collector actually sent (524 bytes), repeated.

| Rows | File size | Per row | One store (`POST /status`) | `limit=1000` query (median, maximum) | `limit=20` query (median) |
| --- | --- | --- | --- | --- | --- |
| 1,000 | 0.6 MB | 598 bytes | 1.82 ms | 14.0 ms, 14.7 ms | 0.42 ms |
| 20,000 | 11.7 MB | 587 bytes | 1.86 ms | 13.9 ms, 14.5 ms | 0.45 ms |
| 100,000 (limit) | 58.7 MB | 587 bytes | 1.86 ms | 13.9 ms, 14.8 ms | 0.42 ms |
| 500 more past the limit | 58.7 MB | | 3.21 ms | 13.9 ms, 14.4 ms | 0.41 ms |

- The size of the response is 513 KB for `limit=1000` and 10 KB for `limit=20`.
- The limit of 100,000 rows is 23 days at one status per 20 seconds, and the file does not grow beyond 59 MB. Past the limit, each store deletes the oldest row, and the store then takes 3.2 ms. This is small compared with the 3 seconds the collector waits for a response.
- The largest response of one query (1,000 statuses) uses one worker thread for 14 ms. The default of 20 statuses takes 0.4 ms. 1,000 and 20 are not values picked from this measurement. The measurement verified that the values chosen by the implementation are affordable.
- At first the rows to delete were found by counting with `OFFSET`. One store grew with the number of rows, 2.27 ms at 5,000 rows and 5.25 ms at 20,000 rows. After the change to subtracting the limit from the largest id, it does not depend on the number of rows (the table above).
- The store time is a value measured on the NVMe SSD of this PC. It was not measured on a container volume or on Linux.

## 15. Scheduler record of one late wake-up (2026-12-06)

One case was examined in a record to see what the Windows scheduler was doing when a late wake-up (sections 6, 11) occurred.

### 15.1 Method

- `tools/trace_late_wakeup.ps1` is started with administrator rights. With `wpr -start CPU` it keeps context switches, ready state transitions and samples of the execution position at 1 ms intervals in a ring in memory, and writes them to a file when a `tick missed` line with a negative `ready_after_tick_us` appears in the log of the collector.
- The collector was run with the input of section 12 (one webcam, three 1080p RTSP streams) and the jitter buffer turned off (`capture.jitter_buffer_frames` 0). This is because the late wake-ups in section 12 occurred on the stream channels. The log is `run_trace.txt`. The collector was forcibly ended after the record was captured, so there is no final statistics line.
- The record (1.7 GB) was converted to CSV with `tracerpt`, and the 170 ms before and after that time were cut out and examined. `tracerpt` did not decode the content of the context switch events. The record was read from the ready state transitions, the execution position samples and the thread number of the stack attached to each event.

### 15.2 Result

Of the 17 missed ticks in 25 minutes, one was a late wake-up (03:46:23.399, channel 1, thread 25768).

| Time (relative to the log line) | What happened |
| --- | --- |
| -134.9, -101.5, -67.4 ms | The thread became ready at 33.3 ms intervals and ran within 1 ms |
| -33.9 ms | The signal of the missed tick. The thread became ready on time |
| -33.3 ~ -28.1 ms | On the core where that thread would run (core 5), another capture thread (channel 2, the same priority) was decoding a stream |
| -27.2 ~ -25.2 ms | On the same core, a thread of the Windows camera service and another thread of the collector ran |
| -25.1 ms | The thread ran. 8.8 ms after it became ready |
| -0.9 ms | The signal of the next tick. It ran 0.2 ms later |

- The signal went out on time. The thread waited 8.8 ms in the ready state, and after the wait limit of 8 ms passed, that tick was released without this channel.
- During those 8.8 ms all eight cores were working. Cores 4~7 were used by three capture threads of the collector (stream decoding, webcam reading) and the camera service.
- At the preceding normal tick (-67 ms), several threads ran in turn on each core during the same 9 ms, and the capture thread ran within 1 ms.

### 15.3 Interpretation and limits

- A late wake-up is not a late signal. At a moment when no core is idle, the ready thread queued behind another capture thread of the same priority. The capture threads have the highest priority a normal process can have, but they cannot preempt each other.
- With the jitter buffer on, the decoding of a stream moves from the capture thread to the thread of the buffer (normal priority), and the capture thread only picks up a frame that is already there at each tick. This agrees with the late wake-ups of the stream channels going from 15 cases to 0 cases after the buffer was turned on in section 13. For file channels the read-ahead does the same job.
- The reason Windows did not run the ready thread by preempting a lower priority thread on another core was not established from this record. This is because the priority and interrupt level that the threads on the other cores had at that time could not be read (the content of the context switch events was not decoded).
- This is one case. It is not known whether all 15 cases of section 12 are the same.

## 16. Stage-by-stage benchmark: preset, zerolatency, encoder threads, decoder threads (2026-12-06)

`tools/benchmark.ps1` runs the collector for 120 seconds per case and leaves one line (`benchmark.csv`). The assignment's condition (4 file channels, 1920x1080, 30 fps), Windows, 8 cores. The configuration that a stage does not change is that of `config/collector.example.json`, and the decoder threads were 8 at the time of the measurement. The status server and the broker were left on (in section 3.1 they were off).

### 16.1 preset and zerolatency

| preset | zerolatency off: CPU, memory, rejected, queue drops | zerolatency on: CPU, memory, rejected, queue drops |
| --- | --- | --- |
| `ultrafast` | 1.48 cores, 1,005 MB, 0, 0 | 1.31 cores, 510 MB, 0, 0 |
| `superfast` | 1.98, 1,738 MB, 0, 0 | 1.80, 571 MB, 0, 0 |
| `veryfast` (default) | 2.39, 1,924 MB, 0, 0 | 2.13, 574 MB, 0, 0 |
| `faster` | 3.29, 2,190 MB, 0, 0 | 2.82, 615 MB, 0, 0 |
| `fast` | 3.74, 2,454 MB, 0, 0 | 3.61, 627 MB, 0, 0 |
| `medium` | 3.96, 2,833 MB, 0, 0 | 3.86, 762 MB, 1, 333 frames |
| `slow` | 5.64, 3,154 MB, 26, 4 packets | 3.47, 850 MB, 1, 8,303 frames |
| `slower` | 7.55, 3,648 MB, 33, 2,386 frames and 44 packets | 3.42, 983 MB, 1, 10,318 frames |
| `veryslow` | 7.55, 4,459 MB, 12, 7,625 frames and 64 packets | 3.45, 1,337 MB, 0, 11,772 frames |
| `placebo` | 7.29, 6,441 MB, 12, 12,344 frames and 101 packets | 3.68, 1,975 MB, 17, 13,648 frames |

- On this PC, the collector keeps up without rejected sets and queue drops up to `medium` with zerolatency off, and up to `fast` with it on.
- With zerolatency on, the memory falls to between 1/3 and 1/4. In return, the CPU used at the slow presets stops near 3.5 cores and the frame queue overflows. This means the encoder cannot use all the cores, but what inside the encoder causes it was not examined.
- Even in the cases that did not keep up, the worst offset of the passed sets did not exceed 0.41 ms. Overload appears as queue drops, and synchronization is kept.
- The 26 rejected sets of `slow` (zerolatency off) equal the 26 ticks at which a frame did not come within the wait limit. The capture threads were pushed back while 5.6 cores were in use.
- The two rows of `ultrafast` are at the same level as the value of section 3.1 (1.43 cores).
- The CPU of the five presets that overlap with section 3.1 equals the values of section 3.1 within 4 %.

### 16.2 Encoder threads (`veryfast`, zerolatency off)

| `encoder.threads` | CPU | Memory | Sets | Rejected | Frame queue drops | Stored |
| --- | --- | --- | --- | --- | --- | --- |
| 0 (x264 decides, default) | 2.36 cores | 1,924 MB | 3,596 | 0 | 0 | 263 MB |
| 1 | 1.74 | 1,096 MB | 2,204 | 0 | 5,560 | 192 MB |
| 2 | 2.39 | 1,157 MB | 3,595 | 1 | 0 | 260 MB |
| 4 | 2.42 | 1,310 MB | 3,596 | 0 | 0 | 261 MB |
| 8 | 2.40 | 1,618 MB | 3,595 | 0 | 0 | 261 MB |

- One thread does not keep up. 39 % of the frames were dropped.
- From 2 threads on, the CPU and the result are the same and only the memory grows with the number of threads. 2 threads use 767 MB less than 0 (automatic).
- The default stays at 0. 2 is better on this PC and with this video, but it was not measured on a machine with a different number of cores or at slower presets. What was verified goes only as far as this: if memory has to be reduced, the value can be lowered to 2 or 4. The 1 rejected set at 2 is one tick that exceeded the wait limit.

### 16.3 Decoder threads

| `capture.decoder_threads` | 60 second video: CPU, memory, rejected | 10 minute video: CPU, memory, rejected |
| --- | --- | --- |
| 1 | 2.33 cores, 1,692 MB, 0 | 2.31 cores, 1,695 MB, 0 |
| 2 | 2.27, 1,740 MB, 0 | 2.35, 1,740 MB, 0 |
| 4 | 2.40, 1,806 MB, 0 | 2.41, 1,808 MB, 0 |
| 8 | 2.36, 1,924 MB, 0 | 2.42, 1,925 MB, 0 |
| 16 | 2.39, 2,128 MB, 0 | 2.37, 2,131 MB, 0 |

- The number of threads did not change the CPU or the rejected sets. Only the memory grows (a difference of 232 MB between 1 and 8 threads).
- Decoding one test video alone with the `ffmpeg` command gives 440 frames per second with 1 thread and 739 frames with 2. This is 14 times what 30 fps needs.
- Live input (one webcam, three 1080p RTSP streams, a jitter buffer of 3 frames) was run for 180 seconds each. 1 thread: 1 rejected out of 5,316 sets, 0 stream disconnections. 8 threads: 2 rejected out of 5,245 sets, 0 stream disconnections. These are public streams, so the conditions of the two runs are not the same. What was verified is that 1 thread also keeps up.
- The default was changed from 8 to 1. 8 was the starting value before the measurement.
- In the run with the 10 minute video and 1 thread, the packet queue filled to its ceiling of 64 and 13 packets were dropped. In the run with 2 threads it also filled to 51. This happened at shutdown, not during the run, and is unrelated to the decoder threads. The cause and the fix are in section 20.
- 4K input was measured in section 26. With a 4K channel, 1 thread is not enough, and this appears as long reads (`read_us` of `tick missed`). Real camera video with a high bitrate was not measured.

### 16.4 20 minutes with the 10 minute video

| Item | Value |
| --- | --- |
| Input | Four 10 minute test videos (`tools/make_test_video.sh 4 600`), 404 MB per file. They play twice in 20 minutes |
| Sets | 35,995, all within 2 ms. 0 rejected |
| Worst offset of the passed sets | 0.246 ms |
| Ticks that exceeded the wait limit | 0 |
| CPU, memory | 2.41 cores, maximum 1,927 MB |
| Queue drops | 0. Packet queue maximum 26 |
| Stored | 2,632 MB, 4.4 Mbit/s per channel |

This is at the same level as the runs that repeated the 60 second video. The length of the video and the number of rewinds did not change the result.

## 17. Two HTTP clients for sending status (2026-12-06)

There are two implementations that send the status over HTTP. `HttpStatusSender` (cpp-httplib) and `CurlStatusSender` (libcurl 8.23.0). The configuration `status.http_client` selects one (user decision 2026-12-06). One status was sent 500 times each, in two alternating rounds, to the status server on the same PC (`collector_tests "[experiment][curl]"`). Both open a new connection for every send.

| Implementation | Average of one send | Longest single send |
| --- | --- | --- |
| `HttpStatusSender` | 10.3 ms, 10.5 ms | 16.7 ms, 16.7 ms |
| `CurlStatusSender` | 0.31 ms, 0.35 ms | 0.7 ms, 16.1 ms |

- The cpp-httplib side takes 10 ms more per send. Where it is spent is in section 17.1.
- The status is sent once per 20 seconds and the send runs on a dedicated thread, so this difference does not affect collection. The default stays at `httplib`, which was in use until now.
- The collector was run for 45 seconds with `"http_client": "curl"`, and it was verified that four statuses (two HTTP, two MQTT) reached the server container without failure. The 100 repetitions are in section 21.3, and the 1 hour run per client is in section 22.
- The executable includes libcurl statically. It was built with only HTTP and HTTPS enabled.

### 17.1 Where the time of cpp-httplib is spent

`collector_tests "[experiment][httplib]"` sends 300 times each to the same server with the cpp-httplib client. The case of opening a new connection and the case of reusing one connection were measured twice each, with the default timer of Windows and with the 1 ms timer (the one the collector holds during capture).

| Timer | Request | Average of one send | Times over 1 ms (out of 300) | Longest single send |
| --- | --- | --- | --- | --- |
| Default | `POST`, new connection | 4.3 ms, 5.5 ms | 84, 105 | 16.0 ms, 16.6 ms |
| Default | `POST`, same connection | 0.08 ms, 0.18 ms | 0, 2 | 0.3 ms, 15.4 ms |
| Default | `GET`, new connection | 6.1 ms, 5.3 ms | 116, 102 | 20.1 ms, 21.5 ms |
| 1 ms | `POST`, new connection | 3.5 ms, 4.0 ms | 97, 112 | 11.5 ms, 11.1 ms |
| 1 ms | `POST`, same connection | 0.15 ms, 0.08 ms | 2, 0 | 10.6 ms, 0.3 ms |

- The time is spent only on a new connection. The kind of request (`POST`, `GET`) and `TCP_NODELAY` did not change the result.
- About one in three new connections is late, and one late send takes about 15.5 ms with the default timer and about 11 ms with the 1 ms timer. The rest are around 0.2 ms. The average is determined by the share of late sends and differed from run to run, 4~10 ms.
- Time recording was temporarily put inside the library to divide one send into steps (the recording was not kept).

| Step | Time |
| --- | --- |
| Address resolution (`getaddrinfo`) | 0.003 ms |
| Non-blocking `connect` call | 0.1 ms |
| Waiting for the connection to complete (`wait_until_socket_is_ready`, `WSAPoll` inside) | Mostly 0.005 ms. 16.4 ms when late |
| Sending the request and reading the response | 0.14~0.2 ms |

- The late part is the `WSAPoll` that waits for the connection to complete. The connection itself completes within 0.1 ms.
- Connecting directly to the same server with a socket takes 0.08 ms, and 0.23 ms including the request and the response. The server is not slow.
- When only the call to `WSAPoll` after a non-blocking `connect` was done separately 400 times, it was never late (0.002 ms). It could not be told which condition (socket options, a wait divided into 100 ms pieces) makes `WSAPoll` return late only on the path of the library. It is something inside Windows.
- libcurl does this wait in a different way and takes 0.3 ms. The status send of the collector happens once per 20 seconds, on a dedicated thread with a new connection, so it does not affect collection.

## 18. Two libraries for reading the webcam (2026-12-06)

There are two implementations that read the camera of a webcam channel. OpenCV `VideoCapture` and ccap 1.7.4. The configuration `backend` of the channel selects one (user decision 2026-12-06). The default is `opencv`, which was in use until now. Both receive a BGR picture and convert it to I420 with the same function.

The measurements were taken on the same PC with the same USB camera (requesting 1920x1080, 30 fps), a few seconds apart.

### 18.1 Reading the camera only

`collector_tests "[experiment][ccap]"` opens the camera with each library and reads 150 pictures. ccap first, OpenCV next, repeated three times.

| Item | ccap | OpenCV |
| --- | --- | --- |
| Time taken to open | 1,185~1,216 ms (waits until the first picture) | 333~350 ms |
| Values reported by the camera | 1920x1080, 30 fps | 1920x1080, 30 fps |
| Pictures received per second | 15.0 | 26.2~26.5 |
| Interval between pictures, median and maximum | 64 ms, 81 ms | 50 ms, 717 ms (first picture) |

- ccap gave only half of the requested 30 fps. According to the detailed log of ccap, it selected MJPG 1920x1080 30 fps among the formats of the camera, and the value ccap measured itself was also 15 fps. The side that takes the pictures out is not the slow one.
- Why it was 15 pictures was not established at this time. The cause is the exposure of the camera, not ccap (section 18.4). ccap opens the camera with DirectShow on Windows (selected automatically for this camera). When it was made to open with Media Foundation (`CCAP_WINDOWS_BACKEND=msmf`), it opened at 640x480 instead of the requested size and also gave 15 pictures.
- OpenCV did not reach 30 pictures either. The number of pictures this camera gave differed from run to run (on some days it was 25, `docs/usage.md` section 10). What was verified goes only as far as comparing the two libraries within the same few minutes.

### 18.2 60 seconds in the collector

The webcam as channel 0, three files as channels 1~3, `capture.fps` 30, a jitter buffer of 3 frames.

| Item | `backend: ccap` | `backend: opencv` |
| --- | --- | --- |
| Sets | 1,650 | 1,759 |
| Within 2 ms | 827 | 1,759 |
| Rejected | 823 | 0 |
| Worst offset of the passed sets | 0.223 ms | 0.101 ms |
| Ticks missed by the webcam channel | 222 lines (3~4 ticks per line) | 0 |
| Times the jitter buffer was empty | 223 | 0 |

- With ccap, half of the sets were rejected. The camera gives only 15 pictures, so at one of every two ticks the webcam channel has no picture. The time offset of the passed sets is far below 2 ms in both cases.
- To use this camera with ccap, `capture.fps` has to be lowered, but that is below the range of the assignment (20~30). So the default stays at `opencv`.
- Logs: `run_webcam_ccap.txt`, `run_webcam_opencv.txt`.

### 18.3 What was not verified

- The result with other cameras. There was only one camera.
- Build and run on Linux (ccap opens with V4L2).
- The camera being unplugged during a run. The ccap device reports a read failure when there is no picture for 1 second (a value chosen by the implementation). It was not actually unplugged.

### 18.4 The cause of the 15 pictures: the exposure of the camera

It was measured again in the daytime of the same day. The same camera (HD Pro Webcam C920), requesting 1920x1080, 30 fps.

**Resolution and format.** 120 pictures each with ccap.

| Request | Received | Pictures per second | Median interval between pictures |
| --- | --- | --- | --- |
| 1920x1080, BGR | MJPG decoded to BGR | 27.4 | 32.1 ms |
| 1280x720, BGR | Same | 28.3 | 32.1 ms |
| 640x480, BGR | Same | 28.3 | 32.0 ms |
| 1920x1080, NV12 | Uncompressed format (YUY2). The camera produces only 5 fps at this size | 4.9 | 192 ms |

This time ccap also gave close to the requested rate. The 15 pictures of section 18.1 are not a fixed property of ccap. Decoding MJPG 1080p used 0.37 cores of CPU.

**Changing the exposure by hand.** The exposure value of the camera was set with DirectShow of OpenCV, and then 120 pictures were read with ccap. The value is in the unit of DirectShow (seconds as a power of 2).

| Exposure value | ccap: pictures per second, median interval | OpenCV (Media Foundation): pictures per second, median interval |
| --- | --- | --- |
| -7 | 28.3, 32.1 ms | 30.0, 32.2 ms |
| -6 | 28.3, 32.1 ms | 30.0, 32.0 ms |
| -5 | 22.9, 47.1 ms | 30.1, 33.1 ms |
| -4 | 19.1, 48.1 ms | 30.0, 40.4 ms |
| -3 | 14.3, 64.2 ms | 30.0, 51.0 ms |

- As the exposure gets longer, the camera produces fewer pictures. At -3 it is 14.3 pictures per second with an interval of 64 ms, the same as the values of section 18.1 (15.0 pictures, 64 ms).
- Opening ccap with Media Foundation also gave 14.0 pictures at -3 (640x480). It is not a difference in the way the camera is opened.
- OpenCV gave 30 pictures per second at every exposure, but the median interval grew to 51 ms. An average of 33 ms with a median of 51 ms means that some pictures come with almost no interval.

**Are the pictures OpenCV gives new pictures.** In the slow state of the camera (15 pictures with ccap) and at exposure -6, 150 pictures were read and those whose bytes all equaled the previous picture were counted.

| State of the camera | ccap: pictures per second, pictures equal to the previous one | OpenCV: pictures per second, pictures equal to the previous one |
| --- | --- | --- |
| Slow state | 15.0, 0 | 29.9, 74 out of 150 |
| Exposure -6 | 30.0, 0 | 30.0, 0 |

- In the slow state the camera produces 15 pictures per second. OpenCV gives each picture once more to fill up to 30. ccap gives only the pictures it received.
- Therefore the result of section 18.2 has to be read again. The 0 rejected of `opencv` may have been half repeated pictures, and the 823 rejected of `ccap` are ticks at which the camera really produced no picture. Repeats were not counted at the time section 18.2 was measured. What was verified goes only as far as the same pictures per second (15.0, 26.5) and intervals (64 ms, 50 ms) appearing again in the slow state.
- Whether it is OpenCV or the Media Foundation of Windows that repeats the picture on the OpenCV side was not determined.
- The collector at this time did not notice repeated pictures. The set passes and the same picture is stored twice. After that, the webcam source was made to count pictures equal to the previous one and leave them in the log (`repeated picture`, `repeated_total` at close) (user decision 2026-12-12). The set still passes as before.

**What remains.**

- Why the camera had a long exposure on the morning section 18.1 was measured. It is not known whether automatic exposure chose it in a dark room or whether it was a value left by an earlier program.
- The call that sets the exposure was sometimes not applied immediately. When the same sequence was done twice, in one of them the last two values were applied shifted by one step each. The state after returning to automatic exposure also differed between the two.
- The collector has no configuration for setting the exposure (user decision 2026-12-12: it is not added). If 30 fps is needed, the exposure of the camera has to be set to -6 or below, or the scene has to be made brighter.

## 19. Two ways to call the encoder (2026-12-06)

There are two implementations of H.264 encoding. `X264Encoder` calls libx264 directly, and `FfmpegEncoder` calls the same libx264 through the encoder interface of libavcodec. The configuration `encoder.backend` selects one (user decision 2026-12-06). The default is `x264`, which was in use until now.

For `FfmpegEncoder`, FFmpeg was rebuilt with the single libx264 encoder added (`--enable-gpl --enable-libx264 --enable-encoder=libx264`). This FFmpeg build is GPL. The collector links x264 directly, so it was already GPL before.

### 19.1 Encoder only

`collector_tests "[experiment][encoder]"` feeds the same 300 pictures of 1920x1080 to the two encoders with `veryfast`, alternating, twice each. The picture is a simple pattern made by the test.

| Encoder | Time per picture | Bytes produced |
| --- | --- | --- |
| `X264Encoder` | 1.77 ms, 1.80 ms | 185,000 |
| `FfmpegEncoder` | 1.81 ms, 1.79 ms | 185,000 |

The number of bytes produced is the same, and the time is the same within the variation of the measured values. Whether the byte content is the same was not compared. The test verifies that the number, order, tick and keyframe flag of the packets are the same.

### 19.2 In the collector

The assignment's condition (4 file channels, 1920x1080, 30 fps, `veryfast`), 120 seconds each. CPU and memory were measured in separate runs of 60 seconds each.

| Item | `backend: x264` | `backend: ffmpeg` |
| --- | --- | --- |
| Sets | 3,596, all within 2 ms | 3,596, all within 2 ms |
| Worst offset of the passed sets | 0.265 ms | 0.191 ms |
| Queue drops | 0. Packet queue maximum 26 | 0. Packet queue maximum 26 |
| Stored packets, size | 14,384, 264 MB | 14,384, 264 MB |
| CPU, maximum memory (60 seconds) | 2.36 cores, 1,691 MB | 2.31 cores, 1,691 MB |

- There is no difference. This is because the same library is called with the same settings. The cost of going through libavcodec is not visible in this measurement.
- The file of channel 0 stored with `ffmpeg` was read with `ffprobe`: H.264 High, 1920x1080, 3,596 pictures.
- Logs: `run_encoder_x264_120s.txt`, `run_encoder_ffmpeg_120s.txt`.

### 19.3 What was not verified

- Collector runs with other presets and with zerolatency on. The test covers the two cases with `ultrafast`.
- Rebuilding FFmpeg and running on Linux. The build script finds x264 with `pkg-config`.
- A 1 hour run. It was done only with `x264`. The 100 runs of 30 seconds each are in section 21.5.

## 20. Why the packet queue fills at shutdown (2026-12-06)

In section 16.3 there was a run in which the packet queue filled to its ceiling of 64 and 13 packets were dropped. It was taken to be a brief pause of the store stage, but that was wrong.

### 20.1 What the logs showed

The collector records the maximum of the queue every 20 seconds. In that run the maximum was 4 for 100 seconds, and only in the last line (after shutdown) did it become 64 with 13 dropped. Only the file of channel 0 had 13 packets fewer than the other channels (3,582 and 3,595).

In the 37 logs left by `tools/benchmark.ps1`, the maximum during the run and the maximum after shutdown were separated.

| Run | Maximum during the run | Maximum after shutdown | Dropped |
| --- | --- | --- | --- |
| `veryfast`, zerolatency off (14 logs) | 4~7 | 26 in 10 logs, 40, 51, 64 | 13 only in the one run with 64 |
| `veryfast`, zerolatency on | 14 | 14 | 0 |
| `superfast`, `faster`, `fast`, `medium`, zerolatency off | 4 | 19, 36, 46, 56 | 0 |
| `slow` to `placebo`, zerolatency off | 10~38 | 64 | 4~101 |
| zerolatency on, `faster` to `placebo` | 1 | 1 | 0 |

- With zerolatency off, the encoder holds pictures and emits them late (the lookahead amount). When the run ends, the encode thread flushes the encoders of the four channels one after another, and the packets that were held go into the queue all at once.
- The amount held is larger the slower the preset is. This agrees with the maximum after shutdown growing in the order of the presets. With zerolatency on nothing is held, so the two maximums are the same.
- Usually the store thread keeps up while one channel is being flushed, so the maximum is 26. In the run that did not keep up, the amount of three channels (about 78) exceeded 64, and the oldest ones, that is, the last packets of channel 0, which was flushed first, were dropped.
- Therefore the "packet queue maximum" of section 3.1 and section 16 is not the load during the run. During the run it is 4~7 with `veryfast`. The packet drops recorded for the slow presets in section 16.1 also include those from shutdown.

### 20.2 What was fixed

While the encoder is being flushed at shutdown, it waits until the queue has room (`StageQueue::waitForRoom`). No picture waits behind it then, so there is no reason to drop. The wait stops when the shutdown limit (`shutdown.drain_limit_ms`) passes or the store thread ends, and then it drops and counts as before. The behavior while running is unchanged (when full, the oldest is dropped).

The test uses an encoder that emits 50 packets per channel at shutdown and a queue with 8 slots. Before the fix 141 were dropped, and after the fix 0. The result confirmed with collector runs is in section 21.6.

## 21. 100 repetitions of the two implementations (2026-12-06 ~ 07)

Sections 17, 18 and 19 are values measured once or twice. The same comparisons were repeated 100 times each to see the variation. `tools/repeat_comparison.sh` runs each stage 100 times and leaves one CSV line per run. One collector run takes 30 seconds. The camera was set to the exposure -6 of section 18.4.

```bash
bash tools/repeat_comparison.sh camera 100
bash tools/repeat_comparison.sh collector_camera 100 30
bash tools/repeat_comparison.sh http 100
bash tools/repeat_comparison.sh encoder 100
bash tools/repeat_comparison.sh collector_encoder 100 30
```

The values in the tables are the mean of 100 runs, and the parentheses hold the smallest and the largest value.

### 21.1 Reading the camera only

`collector_tests "[experiment][ccap]"`, 150 pictures per library. The results are in `repeat_camera_windows.csv`.

| Item | ccap | OpenCV |
| --- | --- | --- |
| Time to open | 992 ms (981 ~ 1,123) | 313 ms (307 ~ 383) |
| Pictures received per second | 29.98 (29.97 ~ 29.99) | 27.26 (26.97 ~ 27.36) |
| Median gap between pictures | 32.0 ms | 32.1 ms |
| Longest gap | 49 ms (48 ~ 51) | 537 ms (532 ~ 597) |
| Runs with a picture identical to the previous one | 0 | 8 (10 or 12 pictures each) |

- ccap gave the requested 30 pictures in all 100 runs. The 15 pictures of section 18.1 were due to the exposure of that day (section 18.4).
- OpenCV has one gap longer than 0.53 seconds in every run. The 27 pictures per second come from this one gap (5.5 seconds for 150 pictures). The median of the other gaps equals that of ccap. Why this gap occurs was not isolated.
- OpenCV repeated the same picture 10 ~ 12 times in 8 of the 100 runs. ccap never did.
- ccap takes 0.7 seconds longer to open, because it waits for the first picture.

### 21.2 Webcam in the collector for 30 seconds

The webcam as channel 0 and three files as channels 1 ~ 3. The results are in `repeat_collector_camera_windows.csv`.

| Item | `backend: opencv` | `backend: ccap` |
| --- | --- | --- |
| Sets | 864 (863 ~ 865) | 861 (861 ~ 863) |
| Runs with rejected sets | 0 | 0 |
| Worst offset of passed sets, median | 0.098 ms | 0.170 ms |
| Worst offset of passed sets, maximum over 100 runs | 1.692 ms | 0.283 ms |
| Delayed ticks | 3.2 (0 ~ 9) | 2.2 (0 ~ 7) |
| Unwaited ticks, queue drops, store failures | 0 | 0 |

- Neither library has a rejected set in 100 runs. The 823 rejected of section 18.2 are from when the camera produced only 15 pictures per second.
- The worst offset exceeded 1 ms in 3 runs with `opencv` (1.378, 1.481, 1.692 ms) and in none with `ccap`. All are within 2 ms.
- The collector of these runs did not count repeated pictures (section 18.4). Whether the repetition of section 21.1 also occurred in these runs cannot be known from this table.

### 21.3 HTTP client

`collector_tests "[experiment][curl]"`, two rounds of 500 sends per implementation in one run. Each implementation has 200 values. The results are in `repeat_http_windows.csv`.

| Item | `HttpStatusSender` (cpp-httplib) | `CurlStatusSender` (libcurl) |
| --- | --- | --- |
| Mean of one send | 10.86 ms (9.24 ~ 12.75) | 0.348 ms (0.313 ~ 0.436) |
| Longest single send, median | 16.9 ms | 0.84 ms |
| Longest single send, maximum of the 200 | 601 ms | 25.6 ms |
| Longest single send over 100 ms | 21 of 200 | 0 |

- The values of section 17 (10.3 ms, 0.31 ms) are the same over 100 runs. The difference comes from the way of waiting for the connection (section 17.1).
- On the cpp-httplib side, about one in ten had a send longer than 0.5 seconds mixed in. It is within the read limit of the status send (`status.read_timeout_ms`, 3,000 ms) and it is done on a dedicated thread, so collection is not affected. What uses the 0.5 seconds was not isolated.
- No send failed.

**Caution when repeating.** Both implementations open a new connection for every send. One run creates and closes 2,000 connections. Windows does not hand out the port of a closed connection again for some time (TIME_WAIT), and the ports used for new connections number 16,384 by default. Repeating without rest exhausts the ports and new connections fail. So the script waits until the held connections fall below 4,000 (`REPEAT_TIME_WAIT_LIMIT`) before it starts the next run. The 102 minutes that 100 runs took are due to this wait. The collector sends once per 20 seconds, so this does not apply to it.

### 21.4 Encoder only

`collector_tests "[experiment][encoder]"`, 300 pictures of 1920x1080, two rounds in one run. The results are in `repeat_encoder_windows.csv`.

| Item | `X264Encoder` | `FfmpegEncoder` |
| --- | --- | --- |
| Time per picture | 1.76 ms (1.72 ~ 1.99) | 1.75 ms (1.72 ~ 1.88) |
| Bytes produced | 185,000 | 185,000 |

There is no difference across 200 values each.

### 21.5 Encoder in the collector for 30 seconds

The assignment's condition (4 file channels, 1920x1080, 30 fps, `veryfast`). The results are in `repeat_collector_encoder_windows.csv`.

| Item | `backend: x264` | `backend: ffmpeg` |
| --- | --- | --- |
| Sets | 895 (894 ~ 896) | 895 (892 ~ 897) |
| Runs with rejected sets | 0 | 1 (run 24, 8 sets) |
| Worst offset of passed sets, median | 0.117 ms | 0.120 ms |
| Worst offset of passed sets, maximum over 100 runs | 0.268 ms | 0.410 ms |
| Delayed ticks | 2.9 (0 ~ 9) | 3.0 (0 ~ 26) |
| Unwaited ticks | 0 | 10 in run 24 |
| Queue drops, store failures | 0 | 0 |

- In run 24 of `ffmpeg`, once, 10 ticks were unwaited and 8 sets were rejected. The other 199 runs have no rejected set. Being a single occurrence, it cannot be called a difference in how the encoder is called. The log of that run was not kept (the next run overwrote it).
- The other values are the same for the two methods.

### 21.6 Packet queue at shutdown (confirmation of section 20.2)

In the 400 collector runs of sections 21.2 and 21.5, packet drops are 0. The packet queue maximum after shutdown was 26 in 399 runs and 44 in one run. The case that produced drops in section 20.1 (the store not keeping up with one channel's amount of 26) is the one run with 44, and nothing was dropped then either.

### 21.7 What was not established

- The cause of the 0.53 second gap and of the repeated pictures of OpenCV.
- The cause of the sends longer than 0.5 seconds of cpp-httplib.
- The cause of run 24 of `ffmpeg`.

## 22. One hour per HTTP client (2026-12-07)

The one-hour run of section 7.2 was done only with `httplib`. It was run again once with each of the two clients. The assignment's condition, with the server and broker containers up, and only `status.http_client` changed in `config/collector.example.json`. `tools/soak.ps1` runs the collector for 3,600 seconds and leaves a sample of the process and of the server's `/status` every minute.

```powershell
tools\soak.ps1 -HttpClient curl -Seconds 3600
tools\soak.ps1 -HttpClient httplib -Seconds 3600
```

| Item | `curl` | `httplib` |
| --- | --- | --- |
| Sets | 107,995 | 107,997 |
| Rejected | 0 | 0 |
| Worst offset of passed sets | 0.155 ms | 0.267 ms |
| Delayed ticks, unwaited ticks | 401, 0 | 451, 0 |
| Missed ticks (`tick missed`) | 0 | 0 |
| Frame drops, packet drops, store failures | 0 | 0 |
| Packet queue maximum (after shutdown) | 51 | 26 |
| Status sends (HTTP) | 360, 0 failed, 0 retries | 360, 0 failed, 0 retries |
| Status publishes (MQTT) | 180, 0 disconnects | 180, 0 disconnects |
| 59 samples of the server's `/status` | all 200, `running`, `locked` true | all 200, `running`, `locked` true |
| CPU | 2.29 cores | 2.29 cores |
| Memory (working set), first and last sample | 1,654, 1,681 MB | 1,678, 1,680 MB |
| Handles, threads | constant at 294, 87 ~ 89 | constant at 280, 87 ~ 89 |
| Stored | 80 intervals, 7,903 MB | 80 intervals, 7,903 MB |

- Neither client has a rejected set, a drop or a failed send during the hour. The two clients cannot be told apart by the collection results.
- Memory and handles did not grow. The working set of `curl` went from 1,654 MB to 1,680 MB in the first 4 minutes and then stayed at 1,681 MB to the end.
- The packet queue value of 51 in the `curl` run is from shutdown (the last statistics line before shutdown shows 15). There are no drops (section 20.2).
- Both exit codes are 0.
- Logs and samples: `run_soak_curl_3600s.txt`, `run_soak_httplib_3600s.txt`, `soak_curl_samples.csv`, `soak_httplib_samples.csv`.

## 23. Cost of counting repeated pictures (2026-12-13)

The webcam source compares the bytes of every picture with the previous picture (section 18.4). That cost was measured. `collector_tests "[experiment][repeat]"` calls `WebcamVideoSource::read` 600 times with a fake camera that alternates between two prepared 1920x1080 pictures (I420, 3.1 MB). It was repeated ten times. The results are in `repeat_cost_windows.csv`.

| Relation of the two pictures | Mean of one read | Median | Longest single read |
| --- | --- | --- | --- |
| First byte differs | 0.00003 ms | 0 (below the tick of the clock) | 0.0040 ms |
| Only the last byte differs | 0.087 ms (0.085 ~ 0.093) | 0.085 ms | 0.47 ms |
| All identical (counted as a repeat) | 0.087 ms (0.085 ~ 0.091) | 0.085 ms | 0.51 ms |

- The comparison ends at the first differing byte. When the whole picture must be compared (an identical picture, or a picture that differs only at the end), it costs 0.09 ms. That is 0.3 % of the tick spacing of 33.3 ms.
- Even the longest single read is 0.5 ms. The webcam channel is read on the thread of the jitter buffer (default configuration), so this time does not enter the timestamp of the capture thread.
- At which byte a new picture of a real camera differs was not measured. It lies between the two cases above.

## 24. 100 repetitions and one-hour runs on Linux (2026-12-13 ~ 23)

Sections 21 and 22 were repeated on Linux. Ubuntu 24.04.4, GCC 13.3, i7-1165G7 (4 cores 8 threads), memory 15 GB, `Release`. It is the same machine as in section 8. Its CPU differs from that of the Windows machine (Ryzen 7 7800X3D), so the times of the two tables cannot be placed side by side and read as the difference between the operating systems.

```bash
bash tools/repeat_comparison.sh http 100
bash tools/repeat_comparison.sh encoder 100
bash tools/repeat_comparison.sh collector_encoder 100 30
bash tools/soak.sh curl 3600
bash tools/soak.sh httplib 3600
REPEAT_CAMERA_NAME=c920 REPEAT_CAMERA_OPENCV=2 REPEAT_CAMERA_CCAP=2 bash tools/repeat_comparison.sh camera 100
REPEAT_CAMERA_NAME=c920 REPEAT_CAMERA_OPENCV=2 REPEAT_CAMERA_CCAP=2 bash tools/repeat_comparison.sh collector_camera 100 30
REPEAT_CAMERA_NAME=builtin REPEAT_CAMERA_OPENCV=0 REPEAT_CAMERA_CCAP=0 bash tools/repeat_comparison.sh camera 100
REPEAT_CAMERA_NAME=builtin REPEAT_CAMERA_OPENCV=0 REPEAT_CAMERA_CCAP=0 bash tools/repeat_comparison.sh collector_camera 100 30
```

The values in the tables are the mean of 100 runs, and the parentheses hold the smallest and the largest value. No stage has a failed run or a nonzero exit code.

### 24.1 HTTP client (`repeat_http_linux.csv`)

| Item | `HttpStatusSender` (cpp-httplib) | `CurlStatusSender` (libcurl) |
| --- | --- | --- |
| Mean of one send | 0.101 ms (0.077 ~ 0.135) | 0.113 ms (0.106 ~ 0.128) |
| Longest single send, median | 0.24 ms | 0.18 ms |
| Longest single send, maximum of the 200 | 0.92 ms | 6.5 ms |
| Longest single send over 100 ms | 0 | 0 |

- On Linux the two implementations are at the same level. The 10.86 ms that cpp-httplib used on Windows (section 21.3) is absent on Linux. The difference in the way of waiting for the connection seen in section 17.1 shows only on Windows.
- There is no send longer than 0.5 seconds either.
- No send failed. The held connections (TIME_WAIT) numbered 5,974 at the most, and thanks to the wait of the script the ports were not exhausted. 100 runs took 50 minutes.

### 24.2 Encoder only (`repeat_encoder_linux.csv`)

| Item | `X264Encoder` | `FfmpegEncoder` |
| --- | --- | --- |
| Time per picture | 5.08 ms (4.31 ~ 5.21) | 5.12 ms (4.28 ~ 5.25) |
| Bytes produced | 185,000 | 185,000 |

- There is no difference between the two methods. The number of bytes produced equals that on Windows.
- One picture takes 2.9 times as long as on the Windows machine (the 1.76 ms of section 21.4). The machine has a different CPU, so this factor cannot be read as the difference between the operating systems.
- The first three runs are 4.3 ms and the later ones are around 5.1 ms. The reason was not checked.

### 24.3 Encoder in the collector for 30 seconds (`repeat_collector_encoder_linux.csv`)

The assignment's condition (4 file channels, 1920x1080, 30 fps, `veryfast`).

| Item | `backend: x264` | `backend: ffmpeg` |
| --- | --- | --- |
| Sets | 895 (893 ~ 896) | 895 (892 ~ 896) |
| Runs with rejected sets | 0 | 0 |
| Worst offset of passed sets, median | 0.001 ms | 0.001 ms |
| Worst offset of passed sets, maximum over 100 runs | 0.016 ms | 0.049 ms |
| Delayed ticks, unwaited ticks | 0 | 0 |
| Queue drops, store failures | 0 | 0 |
| Packet queue maximum (after shutdown) | 26 | 26 |

- None of the 200 runs has a rejected set or a drop. The frames this machine dropped in section 8 (1,160 in 120 seconds) did not appear again. Which of the changes made after section 8 is the cause was not isolated.
- The worst offset is smaller than on Windows (0.268 ms, 0.410 ms).

### 24.4 One hour per HTTP client

With the server and broker containers up on the same machine. `tools/soak.sh` is the Linux version of `tools/soak.ps1`. It runs the collector for 3,600 seconds and leaves a sample of `/proc` and of the server's `/status` every minute.

| Item | `curl` | `httplib` |
| --- | --- | --- |
| Sets | 107,994 | 107,994 |
| Rejected | 0 | 0 |
| Worst offset of passed sets | 0.008 ms | 0.033 ms |
| Delayed ticks, unwaited ticks | 0, 0 | 0, 0 |
| Missed ticks (`tick missed`) | 0 | 0 |
| Frame drops, packet drops, store failures | 0 | 0 |
| Packet queue maximum (after shutdown) | 26 | 26 |
| Status sends (HTTP) | 360, 0 failed, 0 retries | 360, 0 failed, 0 retries |
| Status publishes (MQTT) | 180, 0 disconnects | 180, 0 disconnects |
| 59 samples of the server's `/status` | all 200, `running`, `locked` true | all 200, `running`, `locked` true |
| CPU | 4.70 cores | 4.73 cores |
| Memory (resident), first and last sample | 1,872, 1,880 MB | 1,876, 1,882 MB |
| Open files, threads | constant at 17, constant at 86 | constant at 17, constant at 86 |
| Stored | 80 intervals | 80 intervals |

- Neither client has a rejected set, a drop or a failed send during the hour. Both exit codes are 0.
- Memory stayed between 1,872 MB and 1,885 MB. The numbers of open files and threads did not change.
- The CPU is 4.7 cores, twice that of the Windows machine (2.29 cores). This is in the same direction as the encoding of one picture taking 2.9 times as long in section 24.2. Even while using 4.7 of the 8 logical cores, there were no drops.
- The stored size was not measured. The script deletes the output folder before the next run.
- Logs and samples: `run_soak_curl_linux_3600s.txt`, `run_soak_httplib_linux_3600s.txt`, `soak_curl_linux_samples.csv`, `soak_httplib_linux_samples.csv`.

### 24.5 Reading the camera only

There are two cameras. The USB camera (HD Pro Webcam C920, `/dev/video2`) had its exposure fixed at 15.6 ms (`v4l2-ctl -c auto_exposure=1 -c exposure_time_absolute=156`, the same value as -6 on Windows). The laptop camera (`/dev/video0`) has a largest size of 1280x720 and was left on automatic exposure. The request is 1920x1080, 30 fps for both. 150 pictures per library.

C920 (`repeat_camera_linux_c920.csv`):

| Item | ccap | OpenCV |
| --- | --- | --- |
| Size received | 1920x1080 | 1920x1080 |
| Time to open | 364 ms (359 ~ 369) | 10 ms (8 ~ 14) |
| Pictures received per second | 30.00 (29.95 ~ 30.04) | 27.92 (27.90 ~ 27.93) |
| Median gap between pictures | 32.1 ms | 32.2 ms |
| Longest gap | 37 ms (36 ~ 40) | 396 ms (394 ~ 406) |
| Runs with a picture identical to the previous one | 0 | 0 |

Laptop camera (`repeat_camera_linux_builtin.csv`):

| Item | ccap | OpenCV |
| --- | --- | --- |
| Size received | 1280x720 | 1280x720 |
| Time to open | 353 ms (348 ~ 358) | 87 ms (83 ~ 89) |
| Pictures received per second | 9.99 | 9.76 |
| Median gap between pictures | 100.0 ms | 100.0 ms |
| Longest gap | 111 ms (111 ~ 112) | 442 ms (439 ~ 449) |
| Runs with a picture identical to the previous one | 0 | 0 |

- The C920 looks the same as on Windows (section 21.1). ccap gives 30 pictures in all 100 runs, and OpenCV has one gap of about 0.4 seconds in every run, which makes it 27.9 pictures. The median of the other gaps is the same.
- The repeated pictures that OpenCV had on Windows (8 of 100 runs) are absent on Linux.
- The laptop camera announced 30 fps and produced only 10 pictures per second with both libraries (the same as seen in section 8). During the measurement the camera was set to Motion-JPEG 1280x720, 30 fps and `exposure_dynamic_framerate` was on. Automatic exposure appears to have reduced the number of pictures, but this was not verified by fixing the exposure.
- ccap could not open the camera by number on this machine. This is the measurement after the fix that makes it open number N as `/dev/videoN` (the Unimplemented Items table of `docs/design.md`).

### 24.6 Webcam in the collector for 30 seconds

The webcam as channel 0 and three files as channels 1 ~ 3.

C920 (`repeat_collector_camera_linux_c920.csv`):

| Item | `backend: opencv` | `backend: ccap` |
| --- | --- | --- |
| Sets | 882 (823 ~ 883) | 882 (881 ~ 884) |
| Runs with rejected sets | 1 (run 72, 410 sets) | 0 |
| Worst offset of passed sets, median | 0.001 ms | 0.001 ms |
| Worst offset of passed sets, maximum over 100 runs | 0.061 ms | 0.052 ms |
| Delayed ticks | 24 in run 72, 0 in the others | 1 in one run, 0 in the others |
| Unwaited ticks | 460 in run 72, 0 in the others | 0 |
| Frame drops | 26 in run 72, 0 in the others | 0 |
| Packet drops, store failures | 0 | 0 |

Laptop camera (`repeat_collector_camera_linux_builtin.csv`):

| Item | `backend: opencv` | `backend: ccap` |
| --- | --- | --- |
| Sets | 875 (874 ~ 876) | 877 (875 ~ 878) |
| Passed sets | 294 (294 ~ 295) | 294 (294 ~ 295) |
| Rejected sets | 581 (580 ~ 582) | 583 (581 ~ 584) |
| Worst offset of passed sets, maximum over 100 runs | 0.055 ms | 0.052 ms |
| Unwaited ticks | 581 (580 ~ 582) | 584 (581 ~ 584) |
| Queue drops, store failures | 0 | 0 |

- On the C920, `ccap` has no rejected set in all 100 runs. With `opencv`, in run 72, once, 460 ticks were unwaited and 410 sets were rejected. The other 99 runs have no rejected set. The log of that run was not kept (the next run overwrote it).
- The laptop camera enters the collector as a channel of a different size (1280x720) and is stored as well. Each channel opens its encoder with its own size. However, since it produces only 10 pictures per second, only one of three ticks becomes a set and the other two are rejected (294 of 875). This is unrelated to the library.
- In the 400 runs, packet drops are 0 and the packet queue maximum after shutdown is 26 in all of them.

### 24.7 What was not established

- The cause of run 72 of C920 `opencv`.
- The cause of the 0.4 second gap of OpenCV (the same place as the 0.53 second gap on Windows).
- Why the laptop camera produces only 10 pictures per second. A measurement with fixed exposure was not made.
- The shares of the CPU and of the operating system in the difference of encoding time.
- ccap on a Linux machine with only one camera.

## 25. The same measurements on a second Linux machine (2026-12-25 ~ 26)

The measurements of section 24 were repeated on a Linux machine with more cores. Ubuntu 24.04.4, GCC 13.3, i7-8700 (6 cores 12 threads), memory 15 GB, `Release`. It is a desktop and its camera is a single USB camera (HD Pro Webcam C920, `/dev/video0`). Its CPU differs from that of the machine of section 24 (i7-1165G7), so the time differences between the two sections are differences between the machines.

First the build and the tests:

| Stage | Result |
| --- | --- |
| `3rdparty/build_3rdparty.sh` | Passed |
| `build_project_linux.sh` | Passed |
| Unit tests | 274 of 278 passed, 4 skipped. 10,889 assertions |
| `tools/run_integration_test.sh` | `RESULT: PASS` |
| `build_docker_linux.sh` | Image built |

```bash
bash tools/soak.sh curl 3600
bash tools/soak.sh httplib 3600
bash tools/repeat_comparison.sh http 100
bash tools/repeat_comparison.sh encoder 100
bash tools/repeat_comparison.sh collector_encoder 100 30
REPEAT_CAMERA_NAME=c920 bash tools/repeat_comparison.sh camera 100
REPEAT_CAMERA_NAME=c920 bash tools/repeat_comparison.sh collector_camera 100 30
```

The names of the result files contain `_linux_pc` to tell them apart from those of section 24. The name the script wrote is `_linux`, and it was changed when the files were moved. The values in the tables are the mean of 100 runs, and the parentheses hold the smallest and the largest value. No stage has a failed run or a nonzero exit code.

### 25.1 One hour per HTTP client

With the server and broker containers up on the same machine. The assignment's condition (4 file channels, 1920x1080, 30 fps).

| Item | `curl` | `httplib` |
| --- | --- | --- |
| Sets | 107,994 | 107,995 |
| Rejected | 0 | 0 |
| Worst offset of passed sets | 0.020 ms | 0.008 ms |
| Delayed ticks, unwaited ticks | 0, 0 | 0, 0 |
| Frame drops, packet drops | 0 | 0 |
| Packet queue maximum (after shutdown) | 32 | 32 |
| Status sends (HTTP) | 360, 0 failed, 0 retries | 360, 0 failed, 0 retries |
| Status publishes (MQTT) | 180, 0 disconnects | 180, 0 disconnects |
| 59 samples of the server's `/status` | all 200, `running`, `locked` true | all 200, `running`, `locked` true |
| CPU | 5.82 cores | 5.84 cores |
| Memory (resident), first and last sample | 2,347, 2,341 MB | 2,341, 2,347 MB |
| Open files, threads | constant at 17, constant at 118 | constant at 17, constant at 118 |
| Stored | 80 intervals | 80 intervals |

- Neither client has a rejected set, a drop or a failed send during the hour. Both exit codes are 0 and there are no warning or error logs.
- Memory stayed between 2,341 MB and 2,353 MB. The numbers of open files and threads did not change.
- The CPU is 5.8 cores, more than the machine of section 24.4 uses (4.7 cores). That is 5.8 of the 12 logical cores. The threads also number 118, more than on that machine (86). The number of threads follows the number of processors available to the process (section 25.8).
- Logs and samples: `run_soak_curl_linux_pc_3600s.txt`, `run_soak_httplib_linux_pc_3600s.txt`, `soak_curl_linux_pc_samples.csv`, `soak_httplib_linux_pc_samples.csv`.

### 25.2 HTTP client (`repeat_http_linux_pc.csv`)

| Item | `HttpStatusSender` (cpp-httplib) | `CurlStatusSender` (libcurl) |
| --- | --- | --- |
| Mean of one send | 0.154 ms (0.106 ~ 0.271) | 0.160 ms (0.133 ~ 0.300) |
| Longest single send, median | 0.32 ms | 0.21 ms |
| Longest single send, maximum of the 200 | 3.4 ms | 5.1 ms |
| Longest single send over 100 ms | 0 | 0 |

- It looks the same as section 24.1. The two implementations are at the same level, and the 10.86 ms that cpp-httplib had on Windows is absent.
- No send failed. The held connections (TIME_WAIT) numbered 5,937 at the most. 100 runs took 51 minutes.

### 25.3 Encoder only (`repeat_encoder_linux_pc.csv`)

| Item | `X264Encoder` | `FfmpegEncoder` |
| --- | --- | --- |
| Time per picture | 4.10 ms (4.04 ~ 4.14) | 4.09 ms (4.02 ~ 4.14) |
| Bytes produced | 189,933 | 189,933 |

- There is no difference between the two methods.
- The number of bytes produced differs from that of the other two machines (185,000). The two methods agree with each other, and all 400 give the same value. This value follows the number of processors available to the process (section 25.8).

### 25.4 Encoder in the collector for 30 seconds (`repeat_collector_encoder_linux_pc.csv`)

| Item | `backend: x264` | `backend: ffmpeg` |
| --- | --- | --- |
| Sets | 894 (893 ~ 895) | 894 (894 ~ 895) |
| Runs with rejected sets | 0 | 0 |
| Worst offset of passed sets, median | 0.001 ms | 0.001 ms |
| Worst offset of passed sets, maximum over 100 runs | 0.012 ms | 0.014 ms |
| Delayed ticks | 0 | 0 |
| Unwaited ticks | 1 in run 11, 0 in the others | 0 |
| Queue drops, store failures | 0 | 0 |
| Packet queue maximum (after shutdown) | 32 | 32 |

- None of the 200 runs has a rejected set or a drop.

### 25.5 Reading the camera only (`repeat_camera_linux_pc_c920.csv`)

The request is 1920x1080, 30 fps. 150 pictures per library. At the start the exposure was set to manual 15.6 ms (`v4l2-ctl -c auto_exposure=1 -c exposure_time_absolute=156`).

| Item | ccap | OpenCV |
| --- | --- | --- |
| Size received | 1920x1080 | 1920x1080 |
| Time to open | 364 ms (362 ~ 374), run 1 was 650 ms | 8 ms (7 ~ 10) |
| Pictures received per second | 30.02 (29.97 ~ 30.13), run 1 was 5.00 | 27.93 (27.90 ~ 27.99), run 1 was 25.39 |
| Median gap between pictures | 32.0 ms | 32.1 ms |
| Longest gap | 45 ms (37 ~ 47), run 1 was 216 ms | 402 ms (393 ~ 434), run 1 was 939 ms |
| Runs with a picture identical to the previous one | 0 | 0 |

- Runs 2 through 100 look the same as the C920 of section 24.5. ccap gives 30 pictures, and OpenCV has one gap of about 0.4 seconds in every run, which makes it 27.9 pictures.
- Only run 1 differs. ccap received 5.00 pictures per second and OpenCV had a gap of 0.94 seconds. This camera produces 1920x1080 in the uncompressed format (YUYV) at 5 pictures per second (`v4l2-ctl --list-formats-ext`). The reason is that ccap opens the camera as it is when the camera is left in that format (section 25.9). In the trial run right after the camera was plugged in, too, the first ccap run was 5.00 pictures and the second was 30.02 pictures.
- ccap opened the camera by number 0 even on a machine with only one camera (what was not established in section 24.7).

### 25.6 The webcam in the collector for 30 seconds (`repeat_collector_camera_linux_pc_c920.csv`)

The webcam as channel 0, three files as channels 1 ~ 3.

| Item | `backend: opencv` | `backend: ccap` |
| --- | --- | --- |
| Sets | 882 (881 ~ 882) | 882 (882 ~ 883) |
| Runs with a rejected set | 0 | 0 |
| Worst offset of the passed sets, median | 0.001 ms | 0.001 ms |
| Worst offset of the passed sets, maximum of 100 runs | 0.055 ms | 0.022 ms |
| Delayed ticks, unwaited ticks | 0 | 0 |
| Dropped frames, dropped packets, store failures | 0 | 0 |

- None of the 200 runs had a rejected set or a drop. A run like run 72 of `opencv` in section 24.6 did not appear.
- The exposure mode stayed manual to the end, but the exposure value did not stay the same. It read 156 (15.6 ms) at the start of section 25.5, 39 (3.9 ms) at the start of this section, and 78 (7.8 ms) at the end. All three values are shorter than the picture interval (33.3 ms). On the machine of section 24 the value of the same camera stayed 156 to the end.

### 25.7 What was not verified

- The reason the exposure value changed in manual mode. After the measurement the value was set to 156 and read once with each of the two libraries, and it did not change. On 2026-12-27 it was read every 3 seconds during three camera-only reads and four 20 second collector runs, and it also stayed 156.
- Which library the added threads belong to (section 25.8), and the reason 5.8 cores of CPU are used.

### 25.8 A second look with fewer processors (2026-12-27)

The thread count of section 25.1 and the byte count of section 25.3 were looked at again on the same machine, with the number of processors the process can use reduced step by step with `taskset`. The server and the broker were not started.

```bash
taskset -c 0-7 ./build/collector_tests "[experiment][encoder]"
taskset -c 0-7 ./build/collector --config config/collector.example.json --duration 25
```

| Usable processors | Bytes produced by `X264Encoder` (300 pictures) | Threads of the collector (15 seconds after start) |
| --- | --- | --- |
| 4 | 180,594 | 54 |
| 6 | 185,920 | not measured |
| 8 | 185,000 | 86 |
| 12 | 189,933 | 118 |

- The thread count grows by 8 per processor. With 8 processors it is 86, the same as on the machine of section 24.4 (8 logical cores).
- In the run log the four encoders open with `threads=0` (the library decides) and the four decoders open with `threads=1`. Every thread except the two of MQTT is named `collector`, so whether the added threads belong to the encoder was not verified by name.
- The byte count also changes with the number of processors, and with 8 it is 185,000, the same as in section 24.2.

The thread count of the encoder was also set directly. The test code was changed for a moment to put a value in `encoder_config::threads`, and the changed code was not put into the repository.

| Encoder threads | This machine (Linux) | Windows machine |
| --- | --- | --- |
| 1 | 133,212 | 133,212 |
| 6 | 180,594 | 180,594 |
| 9 | 185,920 | 185,920 |
| 12 | 185,000 | 185,000 |
| 18 | 189,933 | 189,933 |
| 24 | 188,572 | 188,572 |

- With the same thread count the byte counts of the two operating systems are the same. The thread count sets the value, not the machine or the operating system.
- When the thread count is not set, x264 uses 1.5 times the number of processors. The 4, 6, 8 and 12 processors of the table above match the values of 6, 9, 12 and 18 threads.
- The Windows machine and the machine of section 24.2 have 8 logical processors, so they give 185,000, the value of 12 threads. This machine has 12, so it gives 189,933, the value of 18.

### 25.9 The reason ccap received only 5 pictures per second (2026-12-27)

The camera was set to an uncompressed format and the camera-only read experiment was run. The format of the camera was read before and after each run.

```bash
v4l2-ctl -d /dev/video0 --set-fmt-video=width=1920,height=1080,pixelformat=YUYV
./build/collector_tests "[experiment][ccap]"
v4l2-ctl -d /dev/video0 --get-fmt-video
```

| Run | Camera format before the run | ccap | OpenCV | Camera format after the run |
| --- | --- | --- | --- | --- |
| 1 | YUYV, 5 pictures per second | 5.00 pictures, open 639 ms | 25.40 pictures, longest gap 0.93 seconds | Motion-JPEG, 30 pictures per second |
| 2 | Motion-JPEG (left as it was) | 29.95 pictures, open 358 ms | 27.90 pictures, longest gap 0.43 seconds | Motion-JPEG |
| 3 | Set to YUYV again | 5.00 pictures, open 635 ms | 25.39 pictures, longest gap 0.93 seconds | Motion-JPEG |

- The experiment runs ccap first and OpenCV second. ccap opens the camera without changing the format it is set to, and OpenCV requests Motion-JPEG and changes the format of the camera. The camera stays in that format after it is closed.
- So only ccap in the first run after the camera is plugged in gets 5 pictures, and after OpenCV has opened it once it gets 30. Run 1 of section 25.5 is this case. All three times it repeated with the same values.
- The 25.4 pictures and the 0.93 second gap of the first OpenCV run also appear together in the same run.
- `CcapCameraDevice` requests only the size and the rate and does not request the format on the camera side. To use the camera with ccap on Linux, the camera must first be set to Motion-JPEG (`pixelformat=MJPG` in the `v4l2-ctl` command above). The code was not changed.

## 26. 4K input (2026-12-27)

How far the collector keeps up with 3840x2160 input was measured. The collector accepts only three or four channels, so the channel count was kept at four, and the number of 4K channels among them was raised to 1, 2, 3 and 4. The remaining channels are 1920x1080. All channels are file inputs at 30 fps.

The 4K files were made from a camera recording (3840x2160, 15 fps). They are 3840x2160, 30 fps, 60 seconds, 232 MB per file, 31 Mbit/s. The 1920x1080 files are 60 second files made from a test pattern (`tools/make_test_video.sh 4 60 30 output/testvideo`). The two machines read the same files.

```bash
bash tools/make_test_video.sh 4 60 30 output/video4k <recording> 3840x2160
bash tools/step_channels.sh output/video4k 3840x2160 60                   # the settings of the example file
bash tools/step_channels.sh output/video4k 3840x2160 60 2                 # decoder threads 2
bash tools/step_channels.sh output/video4k 3840x2160 60 2 ultrafast       # decoder threads 2, preset ultrafast
```

`tools/step_channels.sh` runs the collector for 60 seconds for each 4K channel count and leaves one row. The rows of this section are the first 32 rows among the rows of the CSV whose `queue_backend` is `mutex` (section 27). The settings that were not changed are those of `config/collector.example.json` (`veryfast`, decoder threads 1, read-ahead 4 pictures, frame queue 8 sets). The results are in `step_channels_windows.csv` and `step_channels_linux_pc.csv`, 32 rows each. The exit code of every run was 0 and there were no packet queue drops and no write failures. The largest offset between channels of the passed sets was 0.359 ms on Windows and 0.187 ms on Linux.

The values in the tables are the number of rejected sets / the number of all sets, and the number in parentheses is the number of frames dropped from the frame queue. CPU is the CPU time the process used divided by the run time. Memory is the maximum working set on Windows and the maximum resident size reported by `/usr/bin/time` on Linux.

### 26.1 Windows (Ryzen 7 7800X3D, 8 logical processors)

Changing the decoder threads at `veryfast`:

| 4K channels | Threads 1 | 2 | 4 | 8 |
| --- | --- | --- | --- | --- |
| 1 (+1080p 3) | 7 / 1,791 (0) | 1 / 1,792 (0) | 1 / 1,793 (0) | 3 / 1,791 (0) |
| 2 (+1080p 2) | 325 / 1,788 (0) | 93 / 1,793 (0) | 105 / 1,793 (0) | 44 / 1,748 (186) |
| 3 (+1080p 1) | 904 / 1,791 (0) | 812 / 1,777 (55) | 762 / 1,733 (250) | 454 / 1,387 (1,685) |
| 4 | 1,210 / 1,765 (0) | 1,148 / 1,774 (18) | 1,128 / 1,763 (74) | 685 / 1,274 (1,914) |

Changing the preset at decoder threads 2:

| 4K channels | `veryfast` | `superfast` | `ultrafast` |
| --- | --- | --- | --- |
| 1 (+1080p 3) | 1 / 1,792 (0) | 0 / 1,791 (0) | 0 / 1,792 (0) |
| 2 (+1080p 2) | 93 / 1,793 (0) | 4 / 1,792 (0) | 0 / 1,792 (0) |
| 3 (+1080p 1) | 812 / 1,777 (55) | 33 / 1,793 (0) | 0 / 1,792 (0) |
| 4 | 1,148 / 1,774 (18) | 567 / 1,790 (4) | 57 / 1,789 (0) |

CPU, memory and the size stored in 60 seconds for the same runs:

| 4K channels | `veryfast` | `superfast` | `ultrafast` |
| --- | --- | --- | --- |
| 1 (+1080p 3) | 5.01 cores, 2,932 MB, 298 MB | 3.85 cores, 2,634 MB, 433 MB | 2.88 cores, 1,360 MB, 759 MB |
| 2 (+1080p 2) | 7.40 cores, 4,255 MB, 455 MB | 5.56 cores, 3,736 MB, 612 MB | 4.22 cores, 1,902 MB, 1,125 MB |
| 3 (+1080p 1) | 7.48 cores, 5,678 MB, 550 MB | 7.30 cores, 4,901 MB, 788 MB | 5.56 cores, 2,439 MB, 1,492 MB |
| 4 | 7.54 cores, 6,856 MB, 654 MB | 7.54 cores, 6,167 MB, 832 MB | 6.84 cores, 3,092 MB, 1,808 MB |

Changing the decoder threads at `ultrafast`:

| 4K channels | Threads 1 | Threads 2 | Threads 4 |
| --- | --- | --- | --- |
| 1 (+1080p 3) | 0 / 1,791 (0) | 0 / 1,792 (0) | 0 / 1,791 (0) |
| 2 (+1080p 2) | 0 / 1,789 (0) | 0 / 1,792 (0) | 0 / 1,793 (0) |
| 3 (+1080p 1) | 6 / 1,790 (0) | 0 / 1,792 (0) | 0 / 1,792 (0) |
| 4 | 21 / 1,792 (0) | 57 / 1,789 (0) | 4 / 1,791 (0) |

- With the settings of the example file (`veryfast`, decoder threads 1), 7 sets are rejected with one 4K channel. Raising the decoder threads to 2 makes it 1 set.
- From two 4K channels on, more than 7.4 of the 8 CPUs are used at `veryfast`. Adding decoder threads still leaves rejected sets, and at 8 the encoder falls behind by as much as the reading got faster, and frames are dropped from the frame queue.
- Making the preset faster solves it. At `ultrafast`, decoder threads 2, there are no rejected sets and no drops up to three 4K channels (5.56 cores, 2,439 MB).
- With four 4K channels none of the measured settings passed. The best is 4 rejected sets at `ultrafast`, decoder threads 4, and it uses 7.08 cores then.
- The faster the preset, the larger the files. The 60 seconds of one 4K channel and three 1080p channels are 298 MB at `veryfast`, 433 MB at `superfast` and 759 MB at `ultrafast`.
- Memory grows by about 1.3 GB per 4K channel at `veryfast` and by about 0.6 GB at `ultrafast`.

### 26.2 Linux PC (i7-8700, 12 logical processors)

This is the machine of section 25. The kernel is 7.0.0-44, which differs from the one used when section 25 was measured.

Changing the decoder threads at `veryfast`:

| 4K channels | Threads 1 | 2 | 4 | 8 |
| --- | --- | --- | --- | --- |
| 1 (+1080p 3) | 671 / 1,788 (0) | 623 / 1,653 (1,057) | 82 / 952 (3,503) | 0 / 832 (3,836) |
| 2 (+1080p 2) | 1,195 / 1,787 (1) | 910 / 1,443 (1,341) | 475 / 898 (3,558) | 82 / 397 (5,581) |
| 3 (+1080p 1) | 1,448 / 1,781 (15) | 1,309 / 1,620 (511) | 874 / 1,140 (2,061) | 323 / 493 (4,607) |
| 4 | 1,518 / 1,707 (39) | 1,354 / 1,533 (519) | 1,105 / 1,267 (1,332) | 588 / 707 (2,977) |

Changing the preset at decoder threads 2:

| 4K channels | `veryfast` | `superfast` | `ultrafast` |
| --- | --- | --- | --- |
| 1 (+1080p 3) | 623 / 1,653 (1,057) | 551 / 1,777 (308) | 5 / 1,790 (0) |
| 2 (+1080p 2) | 910 / 1,443 (1,341) | 1,050 / 1,748 (210) | 659 / 1,789 (5) |
| 3 (+1080p 1) | 1,309 / 1,620 (511) | 1,363 / 1,774 (77) | 1,092 / 1,785 (9) |
| 4 | 1,354 / 1,533 (519) | 1,486 / 1,728 (62) | 1,367 / 1,777 (11) |

CPU, memory and the size stored in 60 seconds for the same runs:

| 4K channels | `veryfast` | `superfast` | `ultrafast` |
| --- | --- | --- | --- |
| 1 (+1080p 3) | 10.89 cores, 4,016 MB, 237 MB | 10.56 cores, 3,599 MB, 343 MB | 7.65 cores, 1,874 MB, 757 MB |
| 2 (+1080p 2) | 11.25 cores, 5,687 MB, 336 MB | 11.21 cores, 5,098 MB, 397 MB | 9.72 cores, 2,702 MB, 821 MB |
| 3 (+1080p 1) | 11.43 cores, 7,357 MB, 437 MB | 11.19 cores, 6,634 MB, 437 MB | 10.34 cores, 3,460 MB, 844 MB |
| 4 | 11.25 cores, 8,899 MB, 529 MB | 11.22 cores, 8,042 MB, 443 MB | 10.50 cores, 4,180 MB, 807 MB |

Changing the decoder threads at `ultrafast`:

| 4K channels | Threads 2 | Threads 4 | Threads 8 |
| --- | --- | --- | --- |
| 1 (+1080p 3) | 5 / 1,790 (0) | 0 / 1,792 (0) | 0 / 1,788 (0) |
| 2 (+1080p 2) | 659 / 1,789 (5) | 565 / 1,516 (1,996) | 0 / 794 (3,980) |
| 3 (+1080p 1) | 1,092 / 1,785 (9) | 972 / 1,562 (1,046) | 447 / 816 (4,023) |
| 4 | 1,367 / 1,777 (11) | 1,326 / 1,689 (300) | 756 / 1,008 (2,424) |

- At `veryfast` it cannot keep up with even one 4K channel. From 9.6 to 11.7 of the 12 CPUs are used.
- Adding decoder threads reduces the rejected sets and increases the frame queue drops by as much. Threads 8 with one 4K channel has 0 rejected sets but drops 3,836 frames, and only 832 sets remain. The place that blocks moved from the reading to the encoder.
- At `ultrafast`, decoder threads 4, one 4K channel runs with no rejected sets and no drops (8.30 cores, 1,975 MB). On this machine the only settings that passed are this one and one channel at threads 8.
- From two 4K channels on, none of the measured settings passed. Two channels at `ultrafast`, threads 8, had 0 rejected sets but dropped 3,980 frames.
- The memory of the largest run (`veryfast`, threads 8, four 4K channels) is 9,776 MB.

### 26.3 Summary

| Machine | Settings of the example file | Largest condition that ran with no rejected sets and no drops | Its settings |
| --- | --- | --- | --- |
| Windows | 7 / 1,791 rejected with one 4K channel | Three 4K channels + one 1080p channel | `ultrafast`, decoder threads 2 or 4 |
| Linux PC | 671 / 1,788 rejected with one 4K channel | One 4K channel + three 1080p channels | `ultrafast`, decoder threads 4 or 8 |

- The defaults were not changed. `veryfast` and decoder threads 1 are values chosen under the assignment's condition (four 1920x1080 channels) (section 16).
- To receive 4K, set `encoder.preset` to `ultrafast` and `capture.decoder_threads` to 2 or more. When it cannot keep up, this appears as a long `read_us` of `tick missed` (the reading is late) or as `frame_dropped` (the encoder is late).
- The Linux PC, which has more processors, keeps up worse than the Windows machine. Encoding one 1920x1080 picture takes 1.76 ms on the Windows machine (section 21.4) and 4.10 ms on the Linux PC (section 25.3).

### 26.4 What was not verified

- Each run is 60 seconds, once. It was not repeated, so a single-digit difference in rejected sets cannot be called a difference of the settings.
- A 4K camera and a 4K network stream. Only file input was measured.
- A condition with three channels that are all 4K. The remaining channel was kept at 1080p.
- `encoder.threads`, `zerolatency` and the frame queue size were not changed. The change of the queue implementation is in section 27.
- It was not measured on the first Linux machine (i7-1165G7).

## 27. 4K input measured again with a lock-free queue (2026-12-27)

To see whether the rejected sets of section 26 come from the queues between the stages, the queue was changed to a lock-free implementation and the same conditions were measured again. The queue is selected with `queue.backend` (design document section 4.15). `mutex` is the default queue made with `std::mutex` and `std::condition_variable`, and `lock_free` is the linked-list queue of Michael and Scott. Both drop the oldest item on overflow in the same way. `lock_free` looks at an empty queue again every 1 ms.

```bash
bash tools/step_channels.sh output/video4k 3840x2160 60 4 ultrafast "" lock_free
bash tools/step_channels.sh output/video4k 3840x2160 60 4 ultrafast "" mutex
```

The input, the run time and the way to read the tables are the same as in section 26. The values in the tables are the number of rejected sets / the number of all sets, and the number in parentheses is the number of frames dropped from the frame queue. "`mutex` (section 26)" is the value of section 26, and "`mutex` (same build)" is the value measured again at the same time with the same executable as `lock_free`. The results are in the same two CSV files as section 26, as rows separated by the `queue_backend` column. The exit code of every run was 0 and there were no packet queue drops and no write failures.

### 27.1 Linux PC

All 32 conditions of section 26 were measured again with `lock_free`. The sums of the 32 runs:

| Item | `mutex` (section 26) | `lock_free` |
| --- | --- | --- |
| Passed sets | 20,935 | 20,729 |
| Rejected sets | 24,196 | 24,901 |
| Frames dropped from the frame queue | 45,389 | 43,448 |

`ultrafast`, decoder threads 4:

| 4K channels | `mutex` (section 26) | `mutex` (same build) | `lock_free` |
| --- | --- | --- | --- |
| 1 (+1080p 3) | 0 / 1,792 (0), 8.30 cores | 0 / 1,789 (0), 8.65 cores | 0 / 1,789 (0), 8.45 cores |
| 2 (+1080p 2) | 565 / 1,516 (1,996), 10.88 cores | 630 / 1,592 (1,605), 10.92 cores | 622 / 1,574 (1,666), 10.90 cores |
| 3 (+1080p 1) | 972 / 1,562 (1,046), 11.36 cores | 995 / 1,593 (853), 11.36 cores | 968 / 1,548 (1,043), 11.36 cores |
| 4 | 1,326 / 1,689 (300), 11.48 cores | 1,310 / 1,661 (379), 11.48 cores | 1,330 / 1,686 (299), 11.52 cores |

- Changing the queue makes no difference. The rejected sets of four 4K channels are 1,310 and 1,326 against 1,330, and the CPU is the same at 11.5 of 12.
- The conditions that passed in section 26 (one 4K channel, `ultrafast`, decoder threads 4 and 8) also have no rejected sets and no drops with `lock_free`. None of the conditions that did not pass passed with `lock_free`.
- Between the value of `mutex` measured again with the same build and the value of section 26 there is also a difference as large as the difference from `lock_free` (two 4K channels: 565 and 630, `lock_free` 622). The difference between the two queues is smaller than the run-to-run variation.
- On this machine what blocks 4K is not the queue but the CPU that decoding and encoding take.

### 27.2 Windows

Only two conditions of `ultrafast` were measured with the two queues. They are where passed and rejected split in section 26.

Decoder threads 4:

| 4K channels | `mutex` (section 26) | `mutex` (same build) | `lock_free` |
| --- | --- | --- | --- |
| 1 (+1080p 3) | 0 / 1,791 (0), 2.90 cores | 0 / 1,791 (0), 2.90 cores | 0 / 1,792 (0), 2.87 cores |
| 2 (+1080p 2) | 0 / 1,793 (0), 4.24 cores | 0 / 1,792 (0), 4.32 cores | 0 / 1,793 (0), 4.23 cores |
| 3 (+1080p 1) | 0 / 1,792 (0), 5.74 cores | 1 / 1,792 (0), 5.60 cores | 0 / 1,792 (0), 5.49 cores |
| 4 | 4 / 1,791 (0), 7.08 cores | 2 / 1,792 (0), 6.94 cores | 3 / 1,790 (0), 6.82 cores |

Decoder threads 2:

| 4K channels | `mutex` (section 26) | `mutex` (same build) | `lock_free` |
| --- | --- | --- | --- |
| 1 (+1080p 3) | 0 / 1,792 (0), 2.88 cores | 0 / 1,791 (0), 2.97 cores | 0 / 1,792 (0), 2.80 cores |
| 2 (+1080p 2) | 0 / 1,792 (0), 4.22 cores | 1 / 1,792 (0), 4.23 cores | 0 / 1,793 (0), 4.16 cores |
| 3 (+1080p 1) | 0 / 1,792 (0), 5.56 cores | 2 / 1,792 (0), 5.60 cores | 1 / 1,793 (0), 5.43 cores |
| 4 | 57 / 1,789 (0), 6.84 cores | 82 / 1,790 (0), 6.50 cores | 2 / 1,791 (0), 6.75 cores |

- Up to three 4K channels both queues have no rejected sets or at most two sets.
- Decoder threads 4 with four 4K channels is the same at 4, 2 and 3.
- Decoder threads 2 with four 4K channels is 57 and 82 for `mutex` and 2 for `lock_free`. `lock_free` was measured once. The two values of `mutex` differ from each other by 25, so the 2 of a single run cannot be called an effect of the queue. It was not measured repeatedly.

### 27.3 Summary

- The default stays `mutex`. It is the queue the assignment requires, and it was not established that `lock_free` is better under the measured conditions.
- What passes through the queues is 120 frames and 120 packets per second. A push only moves the item, so the time the lock is held is short. The measurement results also show that the queue is not the bottleneck.
- The largest offset between channels of the passed sets with `lock_free` was 0.435 ms on Windows and 0.201 ms on Linux.

### 27.4 What was not verified

- Whether the fewer rejected sets of `lock_free` at decoder threads 2 with four 4K channels on Windows repeat.
- On Windows `veryfast` and `superfast` were not measured with `lock_free`.
- The time spent waiting for the lock of the queue was not measured directly. It was judged only by whether changing the queue changes the result.
- The 1 hour run of the assignment's condition (four 1920x1080 channels) was not done with `lock_free`. It was checked only as far as all 297 sets passing in a 10 second run.
- A queue in which every single thread finishes within a finite number of steps (wait-free) was not built (user decision 2026-12-27).

## 28. How the event loop structure was built and then removed (2026-11-28 ~ 2026-12-27)

This is a record of design, not of measurement. For a structure that was not adopted, the reason is also kept (user decision 2026-12-27).

### 28.1 What was built

On 2026-11-28 the skeleton of a structure that puts the components on one event loop was built first (commit `0fc3cea`, issue 9).

| Class | What it was meant to do | Implementation |
| --- | --- | --- |
| `UvLoop` | Runs the libuv event loop on one thread and lets other threads hand work to it | `post()` puts the work in a list with a ceiling and wakes the loop with `uv_async_send`. Over the ceiling it refuses and counts |
| `MessageBus` | Components exchange messages by type | A subscriber list and a pending queue with a ceiling. On overflow it drops the oldest and counts |
| `StateSlot` | One writer and several readers share state | Swaps in an immutable snapshot as a `shared_ptr` |

There were eight tests and all passed (`tests/UvLoopTest.cpp`).

| Target | What was checked |
| --- | --- |
| `UvLoop` | Posted work runs on the loop thread, refusal of a `post` over the ceiling and the cumulative count, keeps running after work that throws an exception, all work runs when several threads post at the same time |
| `MessageBus` | Delivery to all subscribers of the same type, no delivery after unsubscribing, drops the oldest message at the ceiling and counts |
| `StateSlot` | A snapshot a reader received is not changed by a later write |

### 28.2 Why it went unused

- Section 3.2 of the assignment requires a capture thread, an encode thread, a store thread and the queues between them. The structure is fixed from the start as a thread per stage.
- An event loop fits work that waits long and processes briefly. Video decoding (a few ms per frame), encoding (a few ms to tens of ms per frame) and file writing hold a thread for a long time. If such work is put on the loop, all other work of the loop falls behind in the meantime.
- Of the work the loop was meant to take, what remained was "one thread makes the decisions to bring the pipeline up and down". The main thread does this by running a command queue with a ceiling of 10 (design document section 4.10). There was no reason to keep a separate loop and bus.
- So the two executables never used these classes. On 2026-11-30 it was decided to leave them as they were and state it in the documents (user decision 2026-11-30).

### 28.3 What was removed

On 2026-12-27 the following were removed (issue 83). The code remains in the git history, and the commit just before the removal is `c474a85`.

| Removed | Size |
| --- | --- |
| `src/core/UvLoop.h`, `UvLoop.cpp`, `MessageBus.h`, `StateSlot.h` | 4 files |
| `tests/UvLoopTest.cpp` | 8 tests |
| `3rdparty/libuv` (1.51.0) and its build wiring | 465 files |

`IComponent` was kept because `StatusReporter` implements it. `BoundedQueue` was kept because the queues between the stages use it.

### 28.4 What was not verified

- There is no measurement that compares a real pipeline run on the event loop structure. The reasons above are judgments drawn from the structure and were not measured in numbers.

## 29. The cost of allocating a new buffer for every picture (2026-12-27)

The reading side allocated a new buffer for every picture and copied the picture of the decoder into it. It was decided to measure first how much reusing buffers saves, and to add a pool only if there was an effect (user decision 2026-12-27).

```bash
./build/collector_tests "[allocation]"
```

This is `tests/FrameBufferExperimentTest.cpp`. Four threads each put one picture into a buffer every 1/30 second. This is the same number as four channels. It is 300 pictures (10 seconds) per channel, 1,200 pictures per condition, and each condition was run twice. What was measured is the time to get a buffer and copy as many bytes as the picture size, and decoding is not included.

| Method | What it does |
| --- | --- |
| `new_buffer` | The method before the fix. `std::make_shared<std::vector<uint8_t>>(size)` followed by a copy. A buffer lives until the next 8 pictures have been made (the default of `queue.frame_sets`) |
| `reused_buffer` | Copies into 8 buffers made in advance, in rotation. This is the lower bound of reuse |
| `pooled_buffer` | The `BufferPool` of the program (design document section 4.18). When the last owner releases it, the deleter returns it to the pool. The ceiling of idle buffers is 15 |

The page faults are the count of the whole process while that condition ran, divided by the number of pictures. On Windows it is `PageFaultCount` of `GetProcessMemoryInfo`, and on Linux it is `ru_minflt + ru_majflt` of `getrusage`. The two reusing methods include the faults of filling the buffers for the first time.

### 29.1 Windows PC

| Picture size | Method | Mean (us) | Median (us) | 99 % (us) | Worst (us) | Page faults per picture |
| --- | --- | --- | --- | --- | --- | --- |
| 1920x1080 | `new_buffer` | 855, 781 | 872, 776 | 1,175, 1,052 | 1,355, 1,558 | 761, 761 |
| 1920x1080 | `reused_buffer` | 293, 270 | 292, 276 | 390, 389 | 471, 553 | 22, 22 |
| 1920x1080 | `pooled_buffer` | 305, 294 | 296, 277 | 689, 691 | 848, 1,076 | 22, 22 |
| 3840x2160 | `new_buffer` | 2,975, 3,046 | 3,081, 3,131 | 3,592, 3,702 | 3,960, 4,049 | 3,043, 3,043 |
| 3840x2160 | `reused_buffer` | 926, 857 | 1,073, 870 | 1,552, 1,570 | 1,568, 1,894 | 91, 91 |
| 3840x2160 | `pooled_buffer` | 1,298, 1,194 | 1,461, 1,161 | 2,866, 2,966 | 7,182, 3,071 | 91, 91 |

### 29.2 Linux PC

| Picture size | Method | Mean (us) | Median (us) | 99 % (us) | Worst (us) | Page faults per picture |
| --- | --- | --- | --- | --- | --- | --- |
| 1920x1080 | `new_buffer` | 2,123, 1,760 | 1,807, 1,757 | 10,001, 1,903 | 11,211, 2,037 | 45, 0 |
| 1920x1080 | `reused_buffer` | 981, 1,110 | 970, 1,108 | 1,139, 1,235 | 1,410, 1,290 | 22, 22 |
| 1920x1080 | `pooled_buffer` | 1,297, 1,308 | 1,151, 1,171 | 7,366, 7,419 | 7,530, 7,501 | 20, 20 |
| 3840x2160 | `new_buffer` | 12,197, 8,830 | 8,696, 8,646 | 30,435, 18,238 | 30,596, 30,491 | 496, 40 |
| 3840x2160 | `reused_buffer` | 3,592, 3,718 | 3,827, 3,863 | 4,075, 4,041 | 4,717, 4,668 | 91, 91 |
| 3840x2160 | `pooled_buffer` | 4,213, 4,220 | 3,882, 3,892 | 16,704, 16,719 | 16,834, 16,878 | 80, 80 |

### 29.3 Reading the results

- `new_buffer` on Windows took 761 and 3,043 faults per picture. This matches the 760 and 3,038 pages obtained by dividing the picture size by 4 KiB. It means that a new page was received every time a buffer was allocated.
- `new_buffer` on Linux took 0~496 faults, which differed from run to run. Even in a run with 0 faults it was 0.65 ms longer than `reused_buffer` at 1920x1080. Because `std::vector` fills with 0 and then copies, this is taken to be the share of writing the same memory twice (an estimate. The time of filling with 0 alone was not measured separately).
- On average `pooled_buffer` was shorter than `new_buffer` by 0.5 ms (1920x1080) and 1.7~1.9 ms (3840x2160) on Windows, and by 0.5~0.8 ms and 4.6~8.0 ms on Linux.
- The 99 % and the worst of `pooled_buffer` are the pictures that create a buffer for the first time. There are 9 per thread, 36 of 1,200 (3 %), so they fall into the 99 % position. In the program this happens once at startup.
- The average of `pooled_buffer` is 0.01~0.37 ms (Windows) and 0.2~0.6 ms (Linux) longer than `reused_buffer`. It includes the 9 pictures created for the first time and the work of creating and releasing the shared pointer.

Because it has an effect, the pool was put into `FfmpegReader`, which reads files and streams. It was not put into the camera path and that path was not measured. This section measured only the work of filling a buffer. The rejected sets and the CPU of the whole collection program are examined separately in the 1 hour run and the 4K measurement after the pool was added.

## 30. Encoding the channels of one set together (2026-12-27)

The encode stage, which encoded in turn from channel 0, was changed to encode together on a thread per channel (design document section 4.19). The executables from before the fix and after the fix were run with the same input, and `encoder.threads` (the number of threads one encoder uses internally) was changed to 0, 1 and 2 to find the recommended value (user decision 2026-12-27). With 0 the encoder decides.

```bash
STEP_COLLECTOR=build/collector_serial STEP_ENCODER_THREADS=1 STEP_ONLY_CHANNELS=4 \
    bash tools/step_channels.sh output/testvideo 1920x1080 60
STEP_COLLECTOR=build/collector_serial STEP_ENCODER_THREADS=1 \
    bash tools/step_channels.sh output/video4k 3840x2160 60 4 ultrafast
```

One row is one 60 second run, and at 30 fps there are about 1,800 ticks. Four 1920x1080 used the preset of the example configuration (`veryfast`), and 4K used `ultrafast` and 4 decoder threads as in section 26. "In turn" is the executable from before the fix (`3b73d29`), and "together" is after the fix. The rows are in `step_channels_windows_parallel_encode.csv` and `step_channels_linux_pc_parallel_encode.csv`. Each condition was run only once.

### 30.1 Windows PC

| Input | `encoder.threads` | Encoding | Sets stored | Rejected | Missed ticks | Dropped frames | Frame queue maximum | Average cores | Memory maximum (MB) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Four 1920x1080 | 0 | In turn | 1,794 | 0 | 0 | 0 | 4 | 2.36 | 1,691 |
| Four 1920x1080 | 0 | Together | 1,796 | 0 | 0 | 0 | 4 | 2.46 | 1,699 |
| Four 1920x1080 | 1 | In turn | 1,136 | 1 | 0 | 2,639 | 32 | 1.74 | 866 |
| Four 1920x1080 | 1 | Together | 1,794 | 1 | 1 | 0 | 4 | 2.49 | 780 |
| Four 1920x1080 | 2 | In turn | 1,795 | 1 | 1 | 0 | 4 | 2.44 | 933 |
| Four 1920x1080 | 2 | Together | 1,794 | 0 | 0 | 0 | 4 | 2.51 | 926 |
| 4K 1 + 1920x1080 3 | 0 | In turn | 1,795 | 0 | 0 | 0 | 4 | 2.34 | 1,458 |
| 4K 1 + 1920x1080 3 | 0 | Together | 1,795 | 0 | 0 | 0 | 4 | 2.53 | 1,465 |
| 4K 1 + 1920x1080 3 | 1 | In turn | 1,794 | 0 | 0 | 0 | 4 | 2.16 | 688 |
| 4K 1 + 1920x1080 3 | 1 | Together | 1,794 | 0 | 0 | 0 | 4 | 2.38 | 689 |
| 4K 1 + 1920x1080 3 | 2 | In turn | 1,795 | 0 | 0 | 0 | 4 | 2.39 | 741 |
| 4K 1 + 1920x1080 3 | 2 | Together | 1,794 | 0 | 0 | 0 | 4 | 2.47 | 762 |
| 4K 2 + 1920x1080 2 | 0 | In turn | 1,795 | 0 | 0 | 0 | 4 | 3.05 | 2,032 |
| 4K 2 + 1920x1080 2 | 0 | Together | 1,794 | 0 | 0 | 0 | 4 | 3.22 | 2,062 |
| 4K 2 + 1920x1080 2 | 1 | In turn | 1,423 | 5 | 1 | 1,480 | 32 | 2.56 | 1,198 |
| 4K 2 + 1920x1080 2 | 1 | Together | 1,795 | 1 | 1 | 0 | 24 | 3.12 | 1,107 |
| 4K 2 + 1920x1080 2 | 2 | In turn | 1,800 | 0 | 0 | 0 | 4 | 3.10 | 1,029 |
| 4K 2 + 1920x1080 2 | 2 | Together | 1,794 | 0 | 0 | 0 | 4 | 3.24 | 1,059 |
| 4K 3 + 1920x1080 1 | 0 | In turn | 1,795 | 0 | 0 | 0 | 4 | 3.93 | 2,605 |
| 4K 3 + 1920x1080 1 | 0 | Together | 1,793 | 0 | 0 | 0 | 4 | 4.18 | 2,622 |
| 4K 3 + 1920x1080 1 | 1 | In turn | 1,015 | 0 | 0 | 3,112 | 32 | 2.91 | 1,498 |
| 4K 3 + 1920x1080 1 | 1 | Together | 1,794 | 0 | 0 | 0 | 4 | 3.92 | 1,228 |
| 4K 3 + 1920x1080 1 | 2 | In turn | 1,793 | 0 | 0 | 0 | 4 | 3.97 | 1,318 |
| 4K 3 + 1920x1080 1 | 2 | Together | 1,795 | 0 | 0 | 0 | 4 | 4.16 | 1,357 |
| 4K 4 + 1920x1080 0 | 0 | In turn | 1,795 | 0 | 0 | 0 | 4 | 4.77 | 3,227 |
| 4K 4 + 1920x1080 0 | 0 | Together | 1,794 | 0 | 0 | 0 | 4 | 5.03 | 3,180 |
| 4K 4 + 1920x1080 0 | 1 | In turn | 849 | 23 | 6 | 3,729 | 32 | 3.22 | 1,911 |
| 4K 4 + 1920x1080 0 | 1 | Together | 1,794 | 0 | 0 | 0 | 4 | 4.87 | 1,498 |
| 4K 4 + 1920x1080 0 | 2 | In turn | 1,795 | 0 | 0 | 0 | 4 | 4.77 | 1,610 |
| 4K 4 + 1920x1080 0 | 2 | Together | 1,792 | 0 | 0 | 0 | 8 | 4.99 | 1,656 |

### 30.2 Linux PC

| Input | `encoder.threads` | Encoding | Sets stored | Rejected | Missed ticks | Dropped frames | Frame queue maximum | Average cores | Memory maximum (MB) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Four 1920x1080 | 0 | In turn | 1,795 | 0 | 0 | 0 | 4 | 5.67 | 2,338 |
| Four 1920x1080 | 0 | Together | 1,794 | 0 | 0 | 0 | 4 | 7.08 | 2,338 |
| Four 1920x1080 | 1 | In turn | 759 | 0 | 0 | 4,144 | 32 | 2.23 | 868 |
| Four 1920x1080 | 1 | Together | 1,795 | 0 | 0 | 0 | 24 | 5.07 | 845 |
| Four 1920x1080 | 2 | In turn | 1,795 | 0 | 0 | 0 | 4 | 5.23 | 972 |
| Four 1920x1080 | 2 | Together | 1,796 | 0 | 0 | 0 | 4 | 6.92 | 981 |
| 4K 1 + 1920x1080 3 | 0 | In turn | 1,793 | 0 | 0 | 0 | 12 | 6.11 | 1,999 |
| 4K 1 + 1920x1080 3 | 0 | Together | 1,791 | 0 | 0 | 0 | 4 | 8.50 | 1,957 |
| 4K 1 + 1920x1080 3 | 1 | In turn | 1,153 | 0 | 0 | 2,560 | 32 | 3.57 | 842 |
| 4K 1 + 1920x1080 3 | 1 | Together | 1,463 | 1 | 0 | 1,318 | 32 | 5.05 | 858 |
| 4K 1 + 1920x1080 3 | 2 | In turn | 1,793 | 0 | 0 | 0 | 4 | 5.96 | 778 |
| 4K 1 + 1920x1080 3 | 2 | Together | 1,791 | 0 | 0 | 0 | 4 | 8.29 | 778 |
| 4K 2 + 1920x1080 2 | 0 | In turn | 1,087 | 1 | 0 | 2,814 | 32 | 9.81 | 2,965 |
| 4K 2 + 1920x1080 2 | 0 | Together | 1,086 | 291 | 99 | 2,197 | 32 | 11.25 | 2,979 |
| 4K 2 + 1920x1080 2 | 1 | In turn | 673 | 1 | 0 | 4,473 | 32 | 4.59 | 1,211 |
| 4K 2 + 1920x1080 2 | 1 | Together | 938 | 0 | 0 | 3,420 | 32 | 7.16 | 1,183 |
| 4K 2 + 1920x1080 2 | 2 | In turn | 1,093 | 0 | 0 | 2,800 | 32 | 9.09 | 1,289 |
| 4K 2 + 1920x1080 2 | 2 | Together | 1,062 | 2 | 0 | 2,918 | 32 | 10.45 | 1,295 |
| 4K 3 + 1920x1080 1 | 0 | In turn | 488 | 3 | 1 | 5,204 | 32 | 11.30 | 3,829 |
| 4K 3 + 1920x1080 1 | 0 | Together | 753 | 957 | 899 | 420 | 32 | 11.61 | 3,805 |
| 4K 3 + 1920x1080 1 | 1 | In turn | 363 | 0 | 0 | 5,716 | 32 | 6.44 | 1,511 |
| 4K 3 + 1920x1080 1 | 1 | Together | 490 | 0 | 0 | 5,200 | 32 | 10.42 | 1,514 |
| 4K 3 + 1920x1080 1 | 2 | In turn | 490 | 1 | 0 | 5,199 | 32 | 11.26 | 1,683 |
| 4K 3 + 1920x1080 1 | 2 | Together | 618 | 634 | 485 | 2,681 | 32 | 11.53 | 1,747 |
| 4K 4 + 1920x1080 0 | 0 | In turn | 306 | 405 | 783 | 4,118 | 32 | 11.45 | 4,760 |
| 4K 4 + 1920x1080 0 | 0 | Together | 516 | 1,247 | 1,426 | 21 | 32 | 11.67 | 4,592 |
| 4K 4 + 1920x1080 0 | 1 | In turn | 135 | 1 | 1 | 6,622 | 32 | 10.57 | 1,892 |
| 4K 4 + 1920x1080 0 | 1 | Together | 281 | 311 | 676 | 4,540 | 32 | 11.54 | 1,966 |
| 4K 4 + 1920x1080 0 | 2 | In turn | 325 | 488 | 862 | 3,721 | 32 | 11.63 | 2,136 |
| 4K 4 + 1920x1080 0 | 2 | Together | 473 | 1,130 | 1,371 | 629 | 32 | 11.67 | 2,077 |

### 30.3 Reading the results

- When `encoder.threads` is 1, "in turn" could not keep up even with four 1920x1080. The frame queue filled to its ceiling of 32, and 2,639 frames were dropped on Windows and 4,144 on the Linux PC. Because one encoder uses one thread, the encoding of the four channels queues on one core. "Together" has no drops at the same value. The four encodings are spread over four cores.
- When `encoder.threads` is 0 or 2, the encoder already uses several threads, so in the conditions where cores are left over (all of Windows, and four 1920x1080 and one 4K on the Linux PC) neither "in turn" nor "together" has drops. In these conditions nothing is gained by "together", and the average cores rose by 0.1~2.4.
- Giving `encoder.threads` 1 to "together" uses the least memory with no drops. With four 1920x1080, Windows fell from 1,699 MB at 0 to 780 MB, and the Linux PC from 2,338 MB to 845 MB. On the Linux PC the average cores also fell from 7.08 to 5.07. This is taken to be the share of the picture buffers that the encoder holds per thread becoming smaller (an estimate. The memory inside x264 was not measured separately).
- The Linux PC uses nearly all of its 12 cores from two 4K (average cores 9.1~11.7). In these conditions "together" stores the same number of sets or more (four 4K, at 0, 306 against 516). In exchange, the place where the loss occurs changes. "In turn" drops at the frame queue, and "together" has sets rejected because the capture threads miss ticks (four 4K, at 0, missed ticks 783 against 1,426). When the encode threads use all the cores, the capture threads cannot wake up on time. Neither can keep up with two or more 4K at 30 fps on this machine.
- On the Linux PC, with one 4K and `encoder.threads` 1, "together" cannot keep up either (dropped frames 1,318). The encoding of one 4K picture does not finish within 1/30 second on one thread. Dividing by channel only removes the queueing between channels and does not reduce the time of one channel.
- A few rows on Windows have 1 missed tick and 1 rejected set ("in turn" at 2 with 1920x1080, "together" at 1 with 1920x1080 and with two 4K). They appeared with both executables and the cause was not looked for.

The recommended values are as follows. The default is left at 0 (user decision 2026-12-27).

| Input | Recommended `encoder.threads` | Basis |
| --- | --- | --- |
| Four 1920x1080 | 1 | No drops on both machines and the memory is below half |
| Input that includes 4K, Windows PC | 1 | No drops up to four 4K and the memory is half of that at 0 (1,498 MB against 3,180 MB) |
| Input that includes 4K, Linux PC | 0 or 2 | 1 cannot keep up even with one 4K. From two 4K no value can keep up |

## 31. How to wait for the tick: `spin` and `sleep` (2026-12-27)

The way a capture thread waits for the tick was made selectable with `capture.tick_wait` (design document section 4.20). The two values were measured on two machines with the same input (user decision 2026-12-27).

```bash
STEP_SYSTEM_NAME=windows_tick_wait STEP_TICK_WAIT=spin STEP_ONLY_CHANNELS=4 \
    bash tools/step_channels.sh output/testvideo 1920x1080 240
STEP_SYSTEM_NAME=windows_tick_wait STEP_TICK_WAIT=sleep STEP_ONLY_CHANNELS=4 \
    bash tools/step_channels.sh output/testvideo 1920x1080 240
```

The input is four 1920x1080 files, the preset is `veryfast`, and `encoder.threads` is 0. One row is one 240 second run, and at 30 fps there are about 7,200 ticks. Each was run twice in the order `spin`, `sleep`, `spin`, `sleep`. The rows are in `step_channels_windows_tick_wait.csv` and `step_channels_linux_pc_tick_wait.csv`. The executable is `48eb815`.

"Worst offset between channels" is the largest of the differences between the earliest timestamp and the latest timestamp within one set, and the tolerance of the verdict is 2,000 us. "Worst lateness after the tick" is the largest of the per-channel worst values of how late the timestamp is after the tick time. "Ticks waited for" is the number of ticks where a thread that was not ready at the tick time was waited for and all were released together.

### 31.1 Windows PC

| `tick_wait` | Run | Sets stored | Rejected | Worst offset between channels (us) | Worst lateness after the tick (us) | Ticks waited for | Missed ticks | Average cores | Memory maximum (MB) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `spin` | 1 | 7,195 | 0 | 216 | 218 | 15 | 0 | 2.42 | 1,704 |
| `spin` | 2 | 7,196 | 0 | 99 | 281 | 31 | 0 | 2.42 | 1,706 |
| `sleep` | 1 | 7,197 | 0 | 316 | 2,494 | 0 | 0 | 2.26 | 1,706 |
| `sleep` | 2 | 7,194 | 0 | 200 | 2,115 | 0 | 0 | 2.27 | 1,697 |

### 31.2 Linux PC

| `tick_wait` | Run | Sets stored | Rejected | Worst offset between channels (us) | Worst lateness after the tick (us) | Ticks waited for | Missed ticks | Average cores | Memory maximum (MB) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `spin` | 1 | 7,195 | 0 | 12 | 14 | 0 | 0 | 7.11 | 2,352 |
| `spin` | 2 | 7,195 | 0 | 8 | 20 | 0 | 0 | 7.13 | 2,351 |
| `sleep` | 1 | 7,196 | 0 | 127 | 254 | 0 | 0 | 6.84 | 2,345 |
| `sleep` | 2 | 7,196 | 0 | 131 | 247 | 0 | 0 | 6.85 | 2,351 |

### 31.3 Reading the results

- With both values there were no rejected sets and no missed ticks on either machine. Within the range of four 240 second runs, `sleep` also passed the verdict.
- `sleep` uses fewer cores. Windows fell from 2.42 to 2.26~2.27, and the Linux PC from 7.11~7.13 to 6.84~6.85. The reduction is 0.15~0.28 cores. It is the same size as the calculation in section 4.20 (five threads at 2 ms per tick, 6 % per thread at 30 fps, 0.3 cores in total).
- `sleep` wakes up later than the tick. The Linux PC rose from 14~20 us to 247~254 us, and Windows from 218~281 us to 2,115~2,494 us. This is the time the scheduler takes to put a sleeping thread back on a core.
- What the verdict looks at is not the lateness after the tick but the offset between channels. That offset rose more than ten times on the Linux PC, from 8~12 us to 127~131 us, and on Windows it rose from 99~216 us to 200~316 us. With `sleep` on Windows, even when the wake-up was more than 2 ms late, the four channels were late almost together, so the offset stayed at 316 us. The margin to the tolerance of 2,000 us is larger with `spin`.
- Only `spin` on Windows has ticks waited for (15, 31). `spin` wakes the threads 2 ms before the tick, and there were threads that did not wake up within those 2 ms, so the trigger thread waited and released them together. `sleep` waits for the next tick from right after the previous tick is released, so this number is 0.
- Each condition was measured only twice. There are cells where the difference between the two runs (the worst offset between channels of Windows `spin`, 216 and 99) is the same size as the difference between the two values. It was not measured with a 1 hour run here; section 34 has the 1 hour run of `sleep`.

The recommended values are as follows. The default is left at `spin`.

| Condition | Recommended `capture.tick_wait` | Basis |
| --- | --- | --- |
| A machine with cores left over | `spin` | The offset between channels is the smallest (Linux PC 12 us, Windows 216 us or less). The cost is 0.15~0.28 cores |
| A machine where encoding falls behind for lack of cores | `sleep` | It gives back 0.15~0.28 cores. The offset between channels is 316 us or less in the measured range, within the tolerance of 2,000 us. The value under heavy load was measured later (section 34) |

## 32. The 1 hour run after the restructuring, 4K, changing the number of channels while running, full disk (2026-12-27 ~ 28)

The measurements were taken again on two machines with the executable (`9a70644`) that contains all of the changes of design document sections 4.16 ~ 4.22 (the stage class, the picture buffer pool, encoding together, the tick wait method, the policy for a rejected set, changing the number of channels while running) (user decision 2026-12-27). The server image was also rebuilt from the same source.

```bash
tools\soak.ps1 -HttpClient curl -Seconds 3600 -Label curl_restructured      # Windows
bash tools/soak.sh curl 3600                                                # Linux PC
STEP_SYSTEM_NAME=windows_restructured bash tools/step_channels.sh output/video4k 3840x2160 60
STEP_SYSTEM_NAME=windows_restructured bash tools/step_channels.sh output/video4k 3840x2160 60 4 ultrafast
STEP_SYSTEM_NAME=windows_restructured STEP_ENCODER_THREADS=1 bash tools/step_channels.sh output/video4k 3840x2160 60 4 ultrafast
```

### 32.1 The 1 hour run

The conditions are the same as in section 22 and section 25.1: 4 file channels, 1920x1080, 30 fps, `config/collector.example.json`, the server and broker containers running on the same machine, `curl`.

| Item | Windows PC | Linux PC |
| --- | --- | --- |
| Sets | 107,997 | 107,995 |
| Rejected | 0 | 0 |
| Worst offset of the passed sets | 0.771 ms | 0.072 ms |
| Worst lateness after the tick | 2.952 ms | 0.073 ms |
| Delayed ticks, unwaited ticks | 463, 0 | 0, 0 |
| Missed ticks (`tick missed`) | 0 | 0 |
| Dropped frames, dropped packets, store failures | 0 | 0 |
| Frame queue maximum, packet queue maximum | 4, 26 | 4, 32 |
| Status sent (HTTP) | 360, 0 failures, 0 retries | 360, 0 failures, 0 retries |
| Status published (MQTT) | 180, 0 disconnections | 180, 0 disconnections |
| 59 samples of the server's `/status` | All 200, `running`, `locked` true | All 200, `running`, `locked` true |
| CPU | 2.31 cores | 7.02 cores |
| Memory, first sample and last sample | 1,691, 1,707 MB (working set) | 2,346, 2,353 MB (resident) |
| Handles or open files, threads | constant at 288, 91 ~ 93 | constant at 17, constant at 122 |
| Stored | 80 intervals, 7,903 MB | 80 intervals, 8,406 MB |
| Sum of the time to flush the four channels to disk at one boundary (`sync_us`), 20 boundaries | 46 ~ 233 ms, average 131 ms | 99 ~ 157 ms, average 136 ms |
| Exit code, warning and error logs | 0, none | 0, none |

- On both machines there were no rejected sets, missed ticks, drops or send failures during the 1 hour. The memory and the number of handles did not grow.
- The longest sum of the time to flush the four channels at one boundary is 233 ms. It is shorter than the 0.53 seconds in which the packet queue fills (design document section 4.17), and the packet queue filled only to a maximum of 32 (ceiling 64).
- The CPU of the Linux PC rose from 5.82 cores in section 25.1 to 7.02 cores. As the encoders run together on a thread per channel (section 4.19), the threads the encoders use overlap when `encoder.threads` is 0. In section 30 it was 5.07 cores with `encoder.threads` 1. Windows is almost the same, from 2.29 to 2.31 cores.
- The worst offset on Windows is 0.771 ms, larger than the 0.155 ms of section 22. It is within the tolerance of 2 ms and there are no rejected sets. There was a tick that was 2.952 ms later than the tick, but the four channels were late together. The cause was not looked for.
- Logs and samples: `run_soak_curl_restructured_3600s.txt`, `soak_curl_restructured_samples.csv`, `run_soak_curl_linux_pc_restructured_3600s.txt`, `soak_curl_linux_pc_restructured_samples.csv`.

### 32.2 4K input

The files are the same as in section 26. One row is one 60 second run, the value is the number of rejected sets / the total number of sets, and the number in parentheses is the number of frames dropped at the frame queue. The rows are in `step_channels_windows_restructured.csv` and `step_channels_linux_pc_restructured.csv`.

Windows PC:

| Number of 4K channels | Example configuration (`veryfast`, 1 decoder) | `ultrafast`, 4 decoders, `encoder.threads` 0 | `ultrafast`, 4 decoders, `encoder.threads` 1 |
| --- | --- | --- | --- |
| 1 (+1080p 3) | 0 / 1,794 (0), 2,810 MB | 0 / 1,795 (0), 1,480 MB | 0 / 1,794 (0), 691 MB |
| 2 (+1080p 2) | 0 / 1,792 (0), 3,928 MB | 0 / 1,795 (0), 2,051 MB | 0 / 1,794 (0), 959 MB |
| 3 (+1080p 1) | 1 / 1,791 (0), 5,073 MB | 0 / 1,792 (0), 2,621 MB | 0 / 1,793 (0), 1,216 MB |
| 4 | 241 / 1,793 (0), 6,331 MB | 0 / 1,792 (0), 3,217 MB | 0 / 1,793 (0), 1,497 MB |

Linux PC:

| Number of 4K channels | Example configuration (`veryfast`, 1 decoder) | `ultrafast`, 4 decoders, `encoder.threads` 0 | `ultrafast`, 4 decoders, `encoder.threads` 1 |
| --- | --- | --- | --- |
| 1 (+1080p 3) | 501 / 1,792 (0) | 0 / 1,791 (0) | 0 / 1,485 (1,232) |
| 2 (+1080p 2) | 947 / 1,793 (0) | 265 / 1,351 (2,186) | 0 / 947 (3,384) |
| 3 (+1080p 1) | 1,220 / 1,793 (0) | 951 / 1,703 (484) | 0 / 489 (5,204) |
| 4 | 1,282 / 1,682 (0) | 1,266 / 1,770 (22) | 361 / 644 (4,385) |

- Windows keeps up with up to three 4K with the example configuration (rejected 0, 0, 1). The same cells in section 26.1 were 7, 325, 904, 1,210. Four 4K still cannot keep up, at 241. There were 271 missed ticks, and one decoder thread cannot deliver a 4K picture within 1/30 second.
- On Windows, `ultrafast` with 4 decoders has no rejected sets and no drops up to four 4K. This is the same as the result of section 30, and the memory with `encoder.threads` 1 (1,497 MB) is also the same.
- The Linux PC keeps up with up to one 4K with `ultrafast`, 4 decoders and `encoder.threads` 0. From two, no combination can keep up. This is the same conclusion as section 30. `encoder.threads` 1 drops frames even with one 4K (1,232).

### 32.3 Changing the number of channels while running

While the collector ran for 80 seconds, `set_channels` was sent through the server's `POST /control` in the order 3, 4, 3, 4. The command goes in the order server, broker, collector. This was done three times, changing the input of the fourth channel to a file, a webcam (C920, `/dev/video0`, `opencv`) and a public RTSP stream (640x480). The other three channels are 1920x1080 files and the interval is 10 seconds. The first table below is the Linux PC.

| Item | File | Webcam | RTSP |
| --- | --- | --- | --- |
| Session folders | 1 | 1 | 1 |
| Sets, rejected | 2,395, 0 | 2,379, 0 | 2,242, 0 |
| Missed ticks, drops | 0, 0 | 0, 0 | 0, 0 |
| Worst offset of the passed sets | 0.051 ms | 0.073 ms | 0.002 ms |
| From opening the input to holding the first picture when adding | 51, 45 ms | 581, 579 ms | 2,773, 3,633 ms |
| Number of pictures of channels 0 ~ 2 | Same as the number of sets | Same as the number of sets | Same as the number of sets |
| Files of channel 3, sum of frames | 7, 1,635 (same as the number captured) | 6, 1,587 (same as the number captured) | 7, 1,293 (same as the number captured) |
| First frame of every file of channel 3 | Keyframe | Keyframe | Keyframe |
| Warnings, errors | None | 2 warnings that the jitter buffer was empty | None |

- With all three inputs, the other three channels did not lose a single set while the channel was added and removed. This also held during the 3.6 seconds of opening the RTSP stream.
- In the run that added the webcam there was one tick that was 4.4 ms later than the tick (the four channels together, delayed ticks 2). The verdict looks at the offset between channels, so there are no rejected sets.
- The RTSP run has fewer sets, 2,242, because the ticks did not start during the 5 seconds of opening the stream at startup.
- Logs: `run_live_channels_file_linux_pc.txt`, `run_live_channels_webcam_linux_pc.txt`, `run_live_channels_rtsp_linux_pc.txt`.

The same was done on the Windows PC with the webcam (the same C920, device 0, `opencv`) and the same RTSP stream (2026-12-28).

| Item | Webcam | RTSP |
| --- | --- | --- |
| Session folders | 1 | 1 |
| Sets, rejected | 2,375, 1 | 2,308, 0 |
| Missed ticks, drops | 1, 0 | 0, 0 |
| Worst offset of the passed sets | 0.119 ms | 0.061 ms |
| From opening the input to holding the first picture when adding | 808, 811 ms | 1,629, 2,169 ms |
| Number of pictures of channels 0 ~ 2 | Same as the number of sets | Same as the number of sets |
| Files of channel 3, sum of frames | 6, 1,562 (same as the number captured) | 7, 1,432 (same as the number captured) |
| First frame of every file of channel 3 | Keyframe | Keyframe |
| Warnings, errors | 23 repeated pictures, 1 warning that the jitter buffer was empty, 1 missed tick | None |

- With both inputs there was one session folder, and adding and removing each finished twice.
- The 1 rejected set of the webcam run is a different matter from the channel change. 10 seconds after the channel was added, the camera delivered one picture 41 ms late, so channel 3 missed one tick (`before_read_us=41089`, the jitter buffer was empty). This is the camera delay seen in section 12 and section 13. Channels 0 ~ 2 delivered the picture of that tick as well.
- The repeated picture warning is the phenomenon of this camera delivering the same picture again on Windows (section 18.4).
- Logs: `run_live_channels_webcam_windows.txt`, `run_live_channels_rtsp_windows.txt`.

### 32.4 Full disk (Linux PC)

The memory disk (`/dev/shm`, 7.8 GB) was filled leaving only 40 MB, then the collector's storage folder was placed on it and the collector ran for 75 seconds. The filler file was deleted after 42 seconds. 4 file channels, 1920x1080, interval 10 seconds.

| Item | Value |
| --- | --- |
| Time the disk became full | 18 seconds after the start (ticks 514 ~ 516). All four channels `storing stopped reason=write_failed` |
| While full | Capture, sets and encoding continued. 2,245 sets, 0 rejected, 0 missed ticks, 0 queue drops |
| Status JSON | `state` is `running`, `storing` is false for each channel, `write_failures` grows (from 46 to 646) |
| Empty interval files | Interval files to which not a single packet could be written were removed (`segment removed reason=no_packet_written`, 108 cases) |
| Storing again | All four channels `storing resumed` from the keyframe right after the file was deleted (tick 1276). The lost packets are 761 ~ 762 per channel |
| Cut-off interval file | The 215 frames up to just before the failure decoded without error. It was entered in the index as 215 |
| Reopened interval file | It starts with a keyframe and decoded without error |
| Exit code | 0 |

- The video path behaved as in design document section 4.16: only storing stops, collection continues, and when space becomes available storing resumes from the next keyframe.
- The sensor file did not. The sensor collector reported that it read 753 rows and wrote 752 rows and that the write failures were 0, but what remains in the files is 639 rows and one file has length 0. About 113 rows from the time the disk was full disappeared without a record. `SensorFileWriter` checks only as far as putting a row into the stream's buffer, and does not look at failures when the buffer is flushed to the file and when it is closed. It was not fixed and was written in the Open Items of the design document.
- This defect of the sensor file has been fixed. The same run after the fix is in section 33.1.
- Logs: `run_full_disk_linux_pc.txt`.

## 33. Failure handling of the sensor file and the disk usage limit (2026-12-28 ~ 29)

After the sensor file specification of section 4.16 of the design document and the disk usage limit of section 4.23 were put in, they were checked on the memory disk (`/dev/shm`, 7,959 MB) of the Linux PC. Four file channels, 1920x1080, 30 fps, interval 10 seconds, with the server and broker containers running.

### 33.1 The sensor file on a full disk

This is the same run as section 32.4. The disk was filled until only 40 MB was left and the run lasted 75 seconds, and the filling file was deleted after 42 seconds. The run used the executable that has only the sensor file fix and does not yet have the usage limit (`95bfa9c`). To do the same run with an executable that has the limit, `storage.disk_usage_stop_percent` must be set to 0. Otherwise the limit takes effect first.

| Item | Before the fix (section 32.4) | After the fix |
| --- | --- | --- |
| Rows read | 753 | 753 |
| Rows reported as written | 752 | 611 |
| Rows counted as write failures | 0 | 141 |
| Rows before the session folder existed | 1 | 1 |
| Rows in the files | 639 | 611 |
| Files of length 0 | 1 | 0 |
| Rows with a different number of columns (partly written rows) | not checked | 0 |

- Two log lines tell the start and the end of the failure: `sensor storing stopped reason=write_failed file=sensor_20261228_230758.csv` (23:08:07.304), `sensor storing resumed file=sensor_20261228_230818.csv lost_rows=141` (23:08:21.404).
- 753 rows read = 611 written + 141 failed + 1 before the session. The reported count and the number of rows in the files are the same.
- The video stopped at 23:07:56 and the sensor at 23:08:07. One sensor row is a few tens of bytes, so rows went into the remaining space for some time after the video could no longer be written.
- The video side was the same as section 32.4: 2,245 sets, 0 rejected, 0 missed ticks, exit code 0.
- Log: `run_full_disk_sensor_fix_linux_pc.txt`.

### 33.2 The disk usage limit

The disk was filled to 89 % (836 MB free) and the run lasted 115 seconds with `storage.disk_usage_stop_percent` 90. After 70 seconds `stop` was sent, the filling file was deleted, and `start` was sent.

| Item | Value |
| --- | --- |
| Time of the stop | 20 seconds after the start, when the third interval was opened (tick 600). The four channels and the sensor logged `storing stopped reason=disk_usage usage_percent=90 limit_percent=90` |
| Written before the stop | 8 interval files (2 per channel), 2 sensor files (202 rows) |
| Free space after the stop | Unchanged at 789 MB (the same value at 55 seconds and at 70 seconds) |
| Collection during the stop | 2,100 sets, 0 incomplete sets, 0 missed ticks, 0 warning lines |
| Status JSON | `state` is `running`, `storing` is false for every channel, `write_failures` grows (from 561 to 1,161) |
| Sensor | 704 rows read, 202 rows written and 501 rows counted as failures, 1 before the session |
| Storing again by itself | None. No new file for 50 seconds after the stop |
| `stop`, freeing the space, `start` | Usage 1 %. Storing from the beginning in a new session folder: 20 interval files, 5 sensor files, `write_failures` 0, 1,260 sets |
| Exit code | 0 |

- `df` already said 90 % at the start. `df` rounds up and the collector drops the fraction, so the value the collector saw was 89 at that time, and it became 90 after the space shrank by about 40 MB more.
- The amount written beyond the limit is less than one interval. No new file was opened after the limit was seen.
- Log: `run_disk_limit_linux_pc.txt`.

### 33.3 The virtual disk on Windows

The two runs of section 33.1 and section 33.2 were done on Windows (2026-12-29). The storage folder is a 1 GB virtual disk (1,023 MB) formatted as NTFS, and the filling file was made with `fsutil file createnew`. The executable is the one that includes the limit (`4aba96a`) and the other conditions are the same as above.

Full disk: `storage.disk_usage_stop_percent` was set to 0, the disk was filled until only 40 MB was left, and the run lasted 75 seconds. The filling file was deleted after 42 seconds.

| Item | Value |
| --- | --- |
| Time the video stopped | 19 seconds after the start (ticks 548, 549). The four channels logged `storing stopped reason=write_failed` |
| During the stop | 0 MB free. In the status JSON `storing` is false for every channel and `write_failures` grows (from 19 ~ 21 to 619 ~ 621). Interval files that received no packet at all were removed (`segment removed reason=no_packet_written` 104 lines, 26 times per channel) |
| Storing again | 1 second after the space was freed (tick 1248). `storing resumed ... lost_packets=699` (channel 0), 701 (channels 1 ~ 3) |
| Video totals | 2,245 sets, 0 rejected, 0 missed ticks, 24 interval files, 6,178 packets written, 2,802 packets counted as failures |
| Sensor | 752 rows read, 647 rows written and 104 rows counted as failures, 1 before the session. Counting the rows of the 8 files gives 647, 0 files of length 0, 0 rows with a different number of columns |
| Exit code | 0 |

- The sensor stopped 10 seconds later than the video (01:03:05), and it wrote again briefly twice even while the disk was full: `sensor storing resumed ... lost_rows=12`, `lost_rows=86`, and `lost_rows=6` after the space was freed. The sum of the three numbers is the 104 rows counted as failures. It appears that each removal of an empty interval file freed a little space and rows of a few tens of bytes went in (an estimate).
- The 104 warning lines are all records of removing empty interval files. The 7 error lines are records of storing being stopped (video 4, sensor 3).
- Log: `run_full_disk_windows.txt`.

Usage limit: the disk was filled to 87 % (133 MB free) and the run lasted 115 seconds with the limit at 90. After 70 seconds `stop` was sent, the filling file was deleted, and `start` was sent.

| Item | Value |
| --- | --- |
| Time of the stop | 20 seconds after the start, when the third interval was opened (tick 600). The four channels and the sensor logged `storing stopped reason=disk_usage usage_percent=91 limit_percent=90` |
| Written before the stop | 8 interval files (2 per channel), 2 sensor files (202 rows) |
| Free space after the stop | Unchanged at 89 MB (the same value at 55 seconds and at 70 seconds) |
| Collection during the stop | 2,114 sets, 0 incomplete sets, 0 missed ticks, 0 warning lines |
| Status JSON | `state` is `running`, `storing` is false for every channel, `write_failures` grows (from 568 to 1,168) |
| Sensor | 709 rows read, 202 rows written and 506 rows counted as failures, 1 before the session |
| Storing again by itself | None. No new file for 50 seconds after the stop |
| `stop`, freeing the space, `start` | Usage 17 % (the files of the full disk run were still there). Storing from the beginning in a new session folder: 20 interval files, 5 sensor files, `write_failures` 0, 1,255 sets |
| Exit code | 0 |

- When the second interval was opened the usage was below 90 %, it passed 90 % while that interval was being written, and it was 91 % when the third interval was opened. The disk is small, so one interval (about 23 MB for the four channels) is more than 2 %.
- Log: `run_disk_limit_windows.txt`.

## 34. `tick_wait` under load and for one hour, and a scheduler record of a missed tick (2026-12-31)

Section 31 left two things unmeasured: `sleep` in a 1 hour run, and both values on a machine with no core left over. They were measured on Windows. The Linux PC is in section 35.

### 34.1 Method

```
tools\soak.ps1 -HttpClient curl -Seconds 600 -TickWait spin -LoadProcesses 8 -Label spin_load
tools\soak.ps1 -HttpClient curl -Seconds 600 -TickWait sleep -LoadProcesses 8 -Label sleep_load
tools\soak.ps1 -HttpClient curl -Seconds 3600 -TickWait sleep -Label sleep_1h
```

- The assignment's condition: four 1920x1080 files at 30 fps, `veryfast`, the configuration of `config/collector.example.json` with `status.http_client` `curl`. The status server and the broker ran in their containers.
- `-LoadProcesses 8` starts eight processes of normal priority that each run an empty loop, one per logical core of the machine (user decision 2026-12-31), and stops them when the collector ends. With them no core is idle at any time.
- `spin` under load was run twice. The second run has the label `spin_load_2`.
- The once-a-minute sampler of the script is itself delayed by the load, so the average cores of the loaded runs are not given.

### 34.2 Result

| Run | Sets verified | Rejected | `tick missed` lines | Worst offset of the stored sets (us) | Worst lateness after the tick (us) | Frames dropped at the frame queue | Write failures | Exit code |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `spin`, load, 10 minutes, run 1 | 17,995 | 17,994 | 9,300 | 7 (one set) | 31,096 | 0 | 0 | 0 |
| `spin`, load, 10 minutes, run 2 | 17,997 | 0 | 0 | 195 | 3,063 | 0 | 0 | 0 |
| `sleep`, load, 10 minutes | 17,990 | 0 | 0 | 70 | 2,337 | 20 | 0 | 0 |
| `sleep`, no load, 1 hour | 107,995 | 0 | 0 | 451 | 25,691 | 0 | 0 | 0 |

- `sleep` for one hour had no rejected set and no missed tick. The working set went from 1,692 MB to 1,707 MB and stayed there, the handles stayed at 294, all 360 status reports were accepted, and the average was 2.15 cores (7,600 CPU seconds in 59 minutes). The same run with `spin` in section 32.1 used 2.31 cores.
- In that hour all four channels were once 25.7 ms late after a tick at the same moment. The trigger thread itself woke late, so the channels were late together, the offset between them stayed small and the set was not rejected. With `spin` the worst lateness of the 1 hour run was 2.952 ms (section 32.1).
- `sleep` under load kept every set. What it paid was at the frame queue: the encoder fell behind the load and 20 frames were dropped there (the queue reached its limit of 32).
- `spin` under load gave two opposite results. Run 2 lost nothing. Run 1 lost every set but one: from the third tick on, one channel was missing at every tick until the end.
- All but 61 of the 9,300 lines of run 1 have the same shape: `previous_late_us=8000` and `ready_after_tick_us` near -25,330. The trigger waited the whole limit of 8 ms (`capture.release_wait_ms`) for a channel that had not come back, released the tick without it, and that channel was then ready 25.3 ms before the next tick while another channel was the one missing. The missing channel changes from tick to tick (channel 0: 3,087 lines, 1: 3,032, 2: 1,563, 3: 1,618). Once the collector is in this state it stays in it.
- Run 1 stored one set. The status server showed `locked` false for the whole run, so the state is visible from outside.

### 34.3 Scheduler record of one missed tick under this load

A third `spin` run under the same load was recorded with `tools/trace_late_wakeup.ps1` (section 15.1). In this run a web browser was started two seconds before the collector, so its counts are not put in the table above. They are given here because they show the same state being entered and left: 884 of 17,947 sets were rejected, and 1,522 of the 1,616 `tick missed` lines fall into two minutes (01:56, 01:57), with 14 before and 80 in the seven minutes after. The log is `run_trace_load.txt`.

The record (254 MB) holds the three seconds before the first late wake-up (01:54:30.735, channel 0, tick 36). It was read with `xperf -a dumper`, which decodes the context switches with their priorities. This is what section 15.3 could not read.

| Fact | Value |
| --- | --- |
| Time from the trigger making the thread of channel 0 ready until it ran | 9,360 us. In the 2.5 seconds before, 4~15 us at every tick |
| Core 6, the ideal core of that thread | A thread of the browser at priority 15 ran on it for the whole 9,360 us |
| Cores 0, 5, 7 | The capture threads of channels 3, 1, 2 at priority 15, holding their cores (`spin`) |
| Core 4 | The trigger thread at priority 15, holding its core (`spin`) for 9,296 us of the 9,360 us |
| Cores 1, 2, 3 | Load processes at priority 8 for 92~98 % of the time. They were not preempted for the waiting thread |
| When the thread ran | In the same microsecond in which the trigger thread gave up core 4 after its wait limit |

- The capture threads and the trigger thread run at priority 15, the highest of a normal process (section 11). The ready thread was not put on a core where a thread of priority 8 was running. It waited behind threads of its own priority.
- This agrees with the record of section 15 (8.8 ms behind a capture thread of the same priority, no core idle) and adds the priorities: the cores that were not given to it were running lower priority threads.
- Interpretation, not established: when a core is idle Windows gives it to a woken thread, which is why this does not happen without load (sections 31, 32.1). When no core is idle the woken thread seems to be compared with one core only, and it waits there if that core runs a thread of the same priority. With `spin`, five threads of priority 15 hold a core for 2 ms or more around every tick, so that core is often taken. With `sleep` they hold a core for microseconds.
- This is one case, and the thread that held the ideal core belonged to another program. Why run 1 of section 34.2 stayed in the state for ten minutes and run 2 never entered it was not established. No scheduler record was taken of those two runs.

### 34.4 What follows

| Condition | Measured | Note |
| --- | --- | --- |
| A machine with cores left over | `spin` and `sleep` both keep every set (sections 31, 32.1, 34.2) | `spin` has the smaller offset between channels |
| A machine with no core left over | `sleep` kept every set in one run of 10 minutes. `spin` kept every set in one run and lost every set in the other | The default stays `spin` (section 31; user decision 2026-12-31). `sleep` is the setting that kept every set here |

- Samples and logs: `soak_spin_load_samples.csv`, `soak_spin_load_2_samples.csv`, `soak_sleep_load_samples.csv`, `soak_sleep_1h_samples.csv`, `run_soak_spin_load_600s.txt`, `run_soak_spin_load_2_600s.txt`, `run_soak_sleep_load_600s.txt`, `run_soak_sleep_1h_3600s.txt`, `run_trace_load.txt`.

## 35. `tick_wait` under load and for one hour on the Linux PC, and the collector container (2026-12-31)

The runs of section 34 on the Linux PC (i7-8700, 12 logical cores, Ubuntu 24.04), and the image of the collector started there.

### 35.1 Method

```
bash tools/soak.sh curl 600 spin_load_linux_pc spin 12
bash tools/soak.sh curl 600 spin_load_2_linux_pc spin 12
bash tools/soak.sh curl 600 sleep_load_linux_pc sleep 12
bash tools/soak.sh curl 3600 sleep_1h_linux_pc sleep 0
```

- The same condition as section 34.1. The fifth argument starts twelve load processes of normal priority, one per logical core (user decision 2026-12-31). The capture threads and the trigger had their raised priority in all four runs: no `thread priority not raised` line.
- The sampler is delayed by the load here as well, so the average cores of the loaded runs are not given.

### 35.2 Result

| Run | Sets verified | Rejected | `tick missed` lines | Worst offset of the stored sets (us) | Worst lateness after the tick (us) | Frames dropped at the frame queue | Write failures | Exit code |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `spin`, load, 10 minutes, run 1 | 17,981 | 141 | 130 | 52 | 8,010 | 47 | 0 | 0 |
| `spin`, load, 10 minutes, run 2 | 17,970 | 192 | 178 | 66 | 8,020 | 93 | 0 | 0 |
| `sleep`, load, 10 minutes | 17,993 | 168 | 161 | 98 | 8,091 | 0 | 0 | 0 |
| `sleep`, no load, 1 hour | 107,996 | 0 | 0 | 194 | 324 | 0 | 0 | 0 |

- `sleep` for one hour had no rejected set, no missed tick and no warning line. The resident memory went from 2,340 MB to 2,353 MB, the open files stayed at 17 and the threads at 122, all 360 status reports were accepted, and the average was 6.92 cores (24,094 CPU seconds in 58 minutes). `sleep` in section 31 used 6.84 to 6.85 cores on this machine.
- Under load both values lost about 1 % of the sets here: 0.8 % and 1.1 % with `spin`, 0.9 % with `sleep`. The two values do not differ on this machine under this load, and neither run entered the state of run 1 on Windows (section 34.2).
- The missed ticks have another shape than on Windows. The lines show a long read, not a late wake-up: `read_us` is 48 to 66 ms in the lines looked at, and `previous_late_us` is small. The read of a file channel waits for the decoding thread, which has normal priority and shares the cores with the twelve load processes. The missed ticks are spread over the whole ten minutes (6 to 28 a minute).
- The worst lateness of 8.0 ms is the limit of `capture.release_wait_ms`: the trigger waited that long for the channel that was still reading and released the tick without it.
- The status showed `locked` false at all nine samples of each loaded run and `true` at all 59 samples of the 1 hour run.
- Why the decoding falls behind this far with twelve load processes on twelve cores was not looked into further.

### 35.3 The collector container

`./build_docker_linux.sh collector` built the three images (collector 162 MB). The container ran the configuration `config/collector.docker.example.json` for 60 seconds, once as `compose.yaml` starts it and once with the right to raise the priority of its threads added from outside (`cap_add: SYS_NICE` and `ulimits: rtprio: 20` in a second compose file).

| Run | Thread priority | Sets verified | Rejected | Worst offset (us) | Worst lateness after the tick (us) | Exit code |
| --- | --- | --- | --- | --- | --- | --- |
| As `compose.yaml` starts it | not raised (five warning lines) | 1,795 | 1 | 2,359 | 14,291 | 0 |
| With `SYS_NICE` and `rtprio` 20 | raised | 1,794 | 0 | 6 | 15 | 0 |
| As `compose.yaml` starts it after the change below | raised | 1,794 | 0 | 1 | 4 | 0 |

- Without the right the container runs, and a set is now and then rejected. With it the result is that of the collector started on the machine itself.
- `stop` and `start` through `POST /control` worked in a run before these two (answer `published` to both, a new session after `start`).
- `compose.yaml` now gives the collector service `cap_add: SYS_NICE` and `ulimits: rtprio: 20` (user decision 2026-12-31). The third row is the run with that file and no second compose file. It was not run again with Docker Desktop on Windows.
- Logs: `run_container_linux_pc_60s.txt`, `run_container_rtprio_linux_pc_60s.txt`, `run_container_shipped_linux_pc_60s.txt`.

### 35.4 What follows

| Condition | Windows (section 34) | Linux PC |
| --- | --- | --- |
| `sleep`, no load, 1 hour | 107,995 sets, none rejected | 107,996 sets, none rejected |
| No core left over, `spin` | 0 of 17,997 rejected in one run, 17,994 of 17,995 in the other | 141 of 17,981 and 192 of 17,970 rejected |
| No core left over, `sleep` | 0 of 17,990 rejected | 168 of 17,993 rejected |

- The state in which `spin` loses every set was seen in one run on Windows only. It is a defect outside the conditions of the assignment, which leave cores over, and it was not fixed.
- Samples and logs: `soak_spin_load_linux_pc_samples.csv`, `soak_spin_load_2_linux_pc_samples.csv`, `soak_sleep_load_linux_pc_samples.csv`, `soak_sleep_1h_linux_pc_samples.csv`, `run_soak_spin_load_linux_pc_600s.txt`, `run_soak_spin_load_2_linux_pc_600s.txt`, `run_soak_sleep_load_linux_pc_600s.txt`, `run_soak_sleep_1h_linux_pc_3600s.txt`.
