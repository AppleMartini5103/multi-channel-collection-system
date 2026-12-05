param(
    [Parameter(Mandatory = $true)][string]$Log,
    [string]$Out = "output\late_wakeup.etl",
    [int]$LimitSeconds = 7200
)

# Records the scheduler (context switches, ready threads) of Windows into a ring in memory and
# writes it to a file as soon as the collector logs a late wake-up: a "tick missed" line whose
# ready_after_tick_us is below zero. The ring then holds the seconds before that line.
#
# Needs an elevated PowerShell (Run as administrator). The collector itself is started elsewhere,
# without elevation, and writes its log to the file given as -Log.
#
#   tools\trace_late_wakeup.ps1 -Log docs\experiments\run_trace.txt

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = New-Object Security.Principal.WindowsPrincipal($identity)
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Write-Host "[ERROR] run this from an elevated PowerShell (Run as administrator)."
    exit 1
}

wpr -cancel 2>$null | Out-Null
wpr -start CPU
if ($LASTEXITCODE -ne 0) {
    Write-Host "[ERROR] wpr could not start the trace."
    exit 1
}
Write-Host "[INFO] tracing. waiting for a late wake-up in $Log (limit $LimitSeconds s)..."

$deadline = (Get-Date).AddSeconds($LimitSeconds)
$found = $null
while ((Get-Date) -lt $deadline -and -not $found) {
    Start-Sleep -Milliseconds 200
    if (Test-Path $Log) {
        $found = Select-String -Path $Log -Pattern "tick missed.*ready_after_tick_us=-" | Select-Object -First 1
    }
}

if ($found) {
    $directory = Split-Path -Parent $Out
    if ($directory -and -not (Test-Path $directory)) {
        New-Item -ItemType Directory -Force $directory | Out-Null
    }
    wpr -stop $Out
    Write-Host "[OK] trace written to $Out"
    Write-Host "[OK] the line: $($found.Line)"
} else {
    wpr -cancel
    Write-Host "[INFO] no late wake-up within the limit. nothing written."
}
