param(
    [ValidateSet("presets", "encoder_threads", "decoder_threads", "long_video")]
    [string]$Stage = "presets",
    [int]$Seconds = 120,
    [string]$VideoDir = "output/testvideo",
    [int]$VideoSeconds = 60,
    [string]$Preset = "veryfast",
    [string]$Csv = "docs\experiments\benchmark.csv"
)

# staged benchmark of the collector: one run of $Seconds for each case, one row for each run.
#
#   presets          every x264 preset, with and without zerolatency
#   encoder_threads  encoder.threads 0, 1, 2, 4, 8 on $Preset
#   decoder_threads  capture.decoder_threads 1, 2, 4, 8, 16 on $Preset
#   long_video       the settings of the example file, on the videos of $VideoDir
#
# run it from the root of the repository, with nothing else working on the machine. the settings
# that a stage does not change are those of config/collector.example.json

$ErrorActionPreference = "Stop"
$work = "output\bench"
New-Item -ItemType Directory -Force $work | Out-Null

$cases = @()
switch ($Stage) {
    "presets" {
        foreach ($name in "ultrafast", "superfast", "veryfast", "faster", "fast", "medium", "slow", "slower", "veryslow", "placebo") {
            foreach ($zero in $false, $true) {
                $cases += @{ preset = $name; zerolatency = $zero; encoderThreads = 0; decoderThreads = 8 }
            }
        }
    }
    "encoder_threads" {
        foreach ($count in 0, 1, 2, 4, 8) {
            $cases += @{ preset = $Preset; zerolatency = $false; encoderThreads = $count; decoderThreads = 8 }
        }
    }
    "decoder_threads" {
        foreach ($count in 1, 2, 4, 8, 16) {
            $cases += @{ preset = $Preset; zerolatency = $false; encoderThreads = 0; decoderThreads = $count }
        }
    }
    "long_video" {
        $cases += @{ preset = $Preset; zerolatency = $false; encoderThreads = 0; decoderThreads = 8 }
    }
}

if (-not (Test-Path $Csv)) {
    "stage,preset,zerolatency,encoder_threads,decoder_threads,video_s,duration_s,elapsed_s,exit,verified,locked,rejected,worst_offset_us,delayed_ticks,unwaited_ticks,avg_cores,peak_mem_mb,frame_dropped,packet_dropped,frame_queue_high,packet_queue_high,discarded_at_stop,stored_mb,mbit_per_s_per_channel" | Set-Content $Csv
}

# the last value of key=... in the lines of one statistics group
function Get-Stat([string[]]$Lines, [string]$Group, [string]$Key) {
    $line = $Lines | Where-Object { $_ -match "\[STAT\] $Group " } | Select-Object -Last 1
    if ($line -and $line -match "\b$Key=(-?\d+)") { return $Matches[1] }
    return ""
}

foreach ($case in $cases) {
    $config = Get-Content config\collector.example.json -Raw | ConvertFrom-Json
    $config.capture.decoder_threads = $case.decoderThreads
    $channel = 0
    foreach ($entry in $config.capture.channels) {
        $entry.path = "$VideoDir/ch${channel}_1920x1080_30fps_${VideoSeconds}s.mp4"
        $channel += 1
    }
    $config.encoder.preset = $case.preset
    $config.encoder.zerolatency = $case.zerolatency
    $config.encoder.threads = $case.encoderThreads
    $config.storage.output_dir = "output/bench/out"
    $configPath = Join-Path $work "case.json"
    $config | ConvertTo-Json -Depth 8 | Set-Content $configPath

    $outDir = Join-Path $work "out"
    if (Test-Path $outDir) { Remove-Item -Recurse -Force $outDir }
    $label = "{0}_{1}_z{2}_e{3}_d{4}_v{5}" -f $Stage, $case.preset, [int]$case.zerolatency, $case.encoderThreads, $case.decoderThreads, $VideoSeconds
    $log = Join-Path $work "$label.txt"

    $process = Start-Process -FilePath .\build\collector.exe -ArgumentList "--config", $configPath, "--duration", $Seconds `
        -NoNewWindow -PassThru -RedirectStandardOutput $log -RedirectStandardError (Join-Path $work "$label.err")
    $watch = [Diagnostics.Stopwatch]::StartNew()
    # the peak of the working set cannot be read once the process has ended: it is sampled twice a second
    $peakBytes = 0
    while (-not $process.WaitForExit(500)) {
        $process.Refresh()
        try { if ($process.PeakWorkingSet64 -gt $peakBytes) { $peakBytes = $process.PeakWorkingSet64 } } catch { }
    }
    $watch.Stop()

    $lines = Get-Content $log
    $storedMb = 0
    if (Test-Path $outDir) {
        $storedMb = (Get-ChildItem $outDir -Recurse -File | Measure-Object Length -Sum).Sum / 1MB
    }
    $elapsed = $watch.Elapsed.TotalSeconds
    $row = @(
        $Stage, $case.preset, [int]$case.zerolatency, $case.encoderThreads, $case.decoderThreads, $VideoSeconds, $Seconds,
        ("{0:F0}" -f $elapsed), $process.ExitCode,
        (Get-Stat $lines "sync" "verified"), (Get-Stat $lines "sync" "locked"), (Get-Stat $lines "sync" "rejected"),
        (Get-Stat $lines "sync" "worst_offset_us"),
        (Get-Stat $lines "trigger" "delayed_ticks"), (Get-Stat $lines "trigger" "unwaited_ticks"),
        ("{0:F2}" -f ($process.TotalProcessorTime.TotalSeconds / $elapsed)), ("{0:F0}" -f ($peakBytes / 1MB)),
        (Get-Stat $lines "queues" "frame_dropped"), (Get-Stat $lines "queues" "packet_dropped"),
        (Get-Stat $lines "queues" "frame_high"), (Get-Stat $lines "queues" "packet_high"),
        (Get-Stat $lines "output" "discarded_at_stop"),
        ("{0:F0}" -f $storedMb), ("{0:F1}" -f ($storedMb * 8 / $Seconds / $config.capture.channels.Count))
    )
    $row -join "," | Add-Content $Csv
    $row -join ","
    if (Test-Path $outDir) { Remove-Item -Recurse -Force $outDir }
}
