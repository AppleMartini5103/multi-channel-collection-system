param(
    [ValidateSet("httplib", "curl")]
    [string]$HttpClient = "httplib",
    [int]$Seconds = 3600,
    [string]$Label = "",
    [ValidateSet("spin", "sleep")]
    [string]$TickWait = "spin",
    [int]$LoadProcesses = 0
)

# one long run of the collector with the status server and the broker up, sampled once a minute.
#
#   tools\soak.ps1 -HttpClient curl -Seconds 3600
#   tools\soak.ps1 -HttpClient curl -Seconds 600 -TickWait sleep -LoadProcesses 20 -Label sleep_load
#
# -TickWait sets capture.tick_wait. -LoadProcesses starts that many processes of normal priority
# that each keep one core busy for the whole run, and stops them afterwards.
#
# start the containers first: docker compose --env-file docker/versions.env up -d
# the settings are those of config/collector.example.json with status.http_client changed.
# it writes docs\experiments\soak_<label>_samples.csv and docs\experiments\run_soak_<label>_<seconds>s.txt

$ErrorActionPreference = "Stop"
if ($Label -eq "") { $Label = $HttpClient }
$work = "output\soak_$Label"
if (Test-Path $work) { Remove-Item -Recurse -Force $work }
New-Item -ItemType Directory -Force $work | Out-Null

$config = Get-Content config\collector.example.json -Raw | ConvertFrom-Json
$config.status.http_client = $HttpClient
$config.capture.tick_wait = $TickWait
$config.storage.output_dir = "output/soak_$Label/out"
$configPath = Join-Path $work "case.json"
$config | ConvertTo-Json -Depth 8 | Set-Content $configPath

$samples = "docs\experiments\soak_${Label}_samples.csv"
"minute,working_set_mb,private_mb,cpu_seconds,handles,threads,status_http,status_state,status_locked" | Set-Content $samples
$log = Join-Path $work "run.txt"

$burners = @()
for ($index = 0; $index -lt $LoadProcesses; $index++) {
    $burners += Start-Process -FilePath powershell.exe -WindowStyle Hidden -PassThru `
        -ArgumentList "-NoProfile", "-Command", "while (`$true) { }"
}
if ($LoadProcesses -gt 0) { Start-Sleep -Seconds 3 }

$process = Start-Process -FilePath .\build\collector.exe -ArgumentList "--config", $configPath, "--duration", $Seconds `
    -NoNewWindow -PassThru -RedirectStandardOutput $log -RedirectStandardError (Join-Path $work "run.err")
# the handle is taken now: without it the exit code is empty after the process has ended
$null = $process.Handle
$minute = 0
while (-not $process.WaitForExit(60000)) {
    $minute += 1
    $process.Refresh()
    $code = ""; $state = ""; $locked = ""
    try {
        $answer = Invoke-WebRequest -Uri "http://127.0.0.1:8080/status" -UseBasicParsing -TimeoutSec 5
        $code = $answer.StatusCode
        $body = $answer.Content | ConvertFrom-Json
        $state = $body.state
        $locked = $body.sync_status.locked
    } catch {
        $code = "failed"
    }
    $row = @($minute, [int]($process.WorkingSet64 / 1MB), [int]($process.PrivateMemorySize64 / 1MB),
        [int]$process.TotalProcessorTime.TotalSeconds, $process.HandleCount, $process.Threads.Count, $code, $state, $locked)
    $row -join "," | Add-Content $samples
}
$process.WaitForExit()
foreach ($burner in $burners) { Stop-Process -Id $burner.Id -Force -ErrorAction SilentlyContinue }
"exit=$($process.ExitCode) tick_wait=$TickWait load_processes=$LoadProcesses"
Copy-Item $log "docs\experiments\run_soak_${Label}_${Seconds}s.txt" -Force
$stored = (Get-ChildItem "$work\out" -Recurse -File | Measure-Object Length -Sum)
"stored_files=$($stored.Count) stored_mb=$([int]($stored.Sum / 1MB))"
Remove-Item -Recurse -Force "$work\out"
