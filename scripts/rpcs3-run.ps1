<#
.SYNOPSIS
    Thin RPCS3 launcher for AC-PS3 artefacts (W3-A, revised 2026-12-04).

.DESCRIPTION
    Boots a .self/.elf/game folder with the user's own RPCS3 install, launched the
    way a user launches it: rpcs3.exe from its own directory, its own config, no
    copy of the emulator, no WMI / Task Scheduler chains, no rebuilt env block.

    ONE step is not a plain child process, and it matters (W3-A finding): a
    process created as a *child of this agent shell* inherits the Electron app's
    DLL search directory, so rpcs3.exe loads VCRUNTIME140.dll out of
    ...\le-chat-desktop\resources\bin\vibe-app-server\_internal and aborts with a
    MODAL "Found incorrectly installed module: 'vcruntime140.dll'".  Scrubbing
    PATH does not help (proved in W2-C and again in W3-A) and neither does
    copying the CRT DLLs next to rpcs3.exe.  Launching the emulator through the
    shell - a temporary .lnk opened with explorer.exe, i.e. double-click
    semantics - does not inherit it: RPCS3 boots and the guest executes.

    Everything else here is just bookkeeping: timeout + hard kill, and copying
    log\RPCS3.log / log\TTY.log into -OutDir, sliced to the bytes produced by
    *this* run (the log directory is shared with any other RPCS3 instance).

.PARAMETER Self
    .self / .elf file or a game folder ($EmuDir\dev_hdd0\game\<ID>) to boot.

.PARAMETER TimeoutSec
    Wall-clock limit before the emulator is killed (default 60).

.PARAMETER OutDir
    Where the logs land (default build-ps3-logs\rpcs3-runs\<timestamp>-<name>).

.PARAMETER EmuDir
    The RPCS3 install (default %USERPROFILE%\Downloads\rspc3).

.PARAMETER Gui
    Do not pass --no-gui (a real window; needed for screenshots).

.PARAMETER Direct
    Launch rpcs3.exe as a plain child of this PowerShell instead of through the
    shell. Reproduces the vcruntime140.dll modal when the caller is an agent
    shell; kept for diagnosis only.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Self,
    [int]$TimeoutSec = 60,
    [string]$OutDir,
    [string]$EmuDir = (Join-Path $env:USERPROFILE 'Downloads\rspc3'),
    [switch]$Gui,
    [switch]$Direct
)

$ErrorActionPreference = 'Stop'
function Log([string]$m) { Write-Host $m }

if (-not (Test-Path $EmuDir)) { throw "no RPCS3 install at $EmuDir" }
$EmuDir = (Resolve-Path $EmuDir).Path
$exe = Join-Path $EmuDir 'rpcs3.exe'
if (-not (Test-Path $exe)) { throw "no rpcs3.exe in $EmuDir" }

if (-not (Test-Path $Self)) {
    $alt = Join-Path $EmuDir ($Self -replace '^/', '' -replace '/', '\')
    if (Test-Path $alt) { $Self = $alt } else { throw "target not found: $Self" }
}
$Self = (Resolve-Path $Self).Path

if (-not $OutDir) {
    $OutDir = Join-Path (Get-Location).Path ('build-ps3-logs\rpcs3-runs\' +
        (Get-Date -Format 'yyyyMMdd-HHmmss') + '-' + (Split-Path -Leaf $Self))
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$OutDir = (Resolve-Path $OutDir).Path

$logPath = Join-Path $EmuDir 'log\RPCS3.log'
$ttyPath = Join-Path $EmuDir 'log\TTY.log'
$offLog = if (Test-Path $logPath) { (Get-Item $logPath).Length } else { 0 }
$offTty = if (Test-Path $ttyPath) { (Get-Item $ttyPath).Length } else { 0 }

$emuArgs = @()
if (-not $Gui) { $emuArgs += '--no-gui' }
$emuArgs += $Self

Log "=== rpcs3-run.ps1 (thin launcher) ==="
Log "  emulator : $exe"
Log "  target   : $Self"
Log "  args     : $($emuArgs -join ' ')"
Log "  outdir   : $OutDir"
Log "  timeout  : ${TimeoutSec}s"
Log "  offsets before launch: RPCS3.log=$offLog TTY.log=$offTty"

$started = Get-Date
$launcher = if ($Direct) { 'direct child process' } else { 'shell (.lnk via explorer.exe)' }

if ($Direct) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $exe
    $psi.WorkingDirectory = $EmuDir
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.Arguments = ($emuArgs | ForEach-Object { '"' + $_ + '"' }) -join ' '
    $null = [System.Diagnostics.Process]::Start($psi)
} else {
    # double-click semantics: build a .lnk, open it with explorer.exe
    $lnk = Join-Path $OutDir 'run.lnk'
    $ws = New-Object -ComObject WScript.Shell
    $sc = $ws.CreateShortcut($lnk)
    $sc.TargetPath = $exe
    $sc.Arguments = ($emuArgs | ForEach-Object { '"' + $_ + '"' }) -join ' '
    $sc.WorkingDirectory = $EmuDir
    $sc.Save()
    Start-Process -FilePath (Join-Path $env:WINDIR 'explorer.exe') -ArgumentList $lnk | Out-Null
}

# ------------------------------------------------------------------- run it ---
$proc = $null
$deadlineFind = $started.AddSeconds(30)
while ((Get-Date) -lt $deadlineFind) {
    $proc = Get-Process rpcs3 -ErrorAction SilentlyContinue |
            Where-Object { $_.StartTime -ge $started.AddSeconds(-2) } |
            Sort-Object StartTime | Select-Object -First 1
    if ($proc) { break }
    Start-Sleep -Milliseconds 250
}
if ($proc) { Log "  pid      : $($proc.Id)  ($launcher)" } else { Log "  !! rpcs3.exe did not appear within 30s" }

$rc = 'timeout(killed)'
$deadline = $started.AddSeconds($TimeoutSec)
while ((Get-Date) -lt $deadline) {
    $alive = Get-Process rpcs3 -ErrorAction SilentlyContinue |
             Where-Object { $_.StartTime -ge $started.AddSeconds(-2) }
    if (-not $alive) { $rc = 'exited'; break }
    Start-Sleep -Milliseconds 500
}
Get-Process rpcs3 -ErrorAction SilentlyContinue |
    Where-Object { $_.StartTime -ge $started.AddSeconds(-2) } |
    ForEach-Object { try { $_.Kill() } catch { } }
Start-Sleep -Milliseconds 800
$elapsed = [int]((Get-Date) - $started).TotalSeconds

# ------------------------------------------------------------------ collect ---
function Copy-Log([string]$src, [string]$dst) {
    if (-not (Test-Path $src)) { return -1 }
    for ($i = 0; $i -lt 10; $i++) {
        try { Copy-Item $src $dst -Force; return (Get-Item $dst).Length } catch { Start-Sleep -Milliseconds 300 }
    }
    return -1
}
# NOTE: rpcs3.exe truncates log\RPCS3.log and log\TTY.log on every start, so the
# byte offsets recorded above cannot be used to slice them; instead the whole
# files are copied and their ownership is checked against this run's target.
$newLogLen = Copy-Log $logPath (Join-Path $OutDir 'RPCS3.log')
$newTtyLen = Copy-Log $ttyPath (Join-Path $OutDir 'TTY.log')
Copy-Item (Join-Path $OutDir 'RPCS3.log') (Join-Path $OutDir 'RPCS3.new.log') -Force -ErrorAction SilentlyContinue
Copy-Item (Join-Path $OutDir 'TTY.log') (Join-Path $OutDir 'TTY.new.log') -Force -ErrorAction SilentlyContinue

$leaf = Split-Path -Leaf $Self
$ours = $false
$ppu = 0
$modal = $false
$boot = @()
$newLog = Join-Path $OutDir 'RPCS3.new.log'
if (Test-Path $newLog) {
    $ours = [bool](Select-String -Path $newLog -Pattern ([regex]::Escape($leaf)) -Quiet)
    $ppu = (Select-String -Path $newLog -Pattern 'PPU\[0x' -AllMatches).Count
    $modal = [bool](Select-String -Path $newLog -Pattern 'incorrectly installed module' -Quiet)
    $boot = Select-String -Path $newLog -Pattern 'SYS: argc|Elf path|SYS: Title:|libent_start|libstub_start|·E |·F ' |
            Select-Object -First 12 | ForEach-Object { $_.Line }
}
$ttyText = ''
$newTty = Join-Path $OutDir 'TTY.new.log'
if ((Test-Path $newTty) -and $newTtyLen -gt 0) { $ttyText = Get-Content $newTty -Raw }

Set-Content -Path (Join-Path $OutDir 'meta.txt') -Value @(
    "emulator = $exe", "target   = $Self", "args     = $($emuArgs -join ' ')",
    "launcher = $launcher", "timeout  = $TimeoutSec", "elapsed  = $elapsed",
    "result   = $rc", "log_offset_before = $offLog", "tty_offset_before = $offTty",
    "new_log_bytes = $newLogLen", "new_tty_bytes = $newTtyLen",
    "log_belongs_to_this_target = $ours", "date = $(Get-Date -Format o)")

$sum = @("=== rpcs3-run result: rc=$rc  elapsed=${elapsed}s  out=$OutDir ===",
         "--- TTY from this run: $(if ($newTtyLen -gt 0) { "$newTtyLen bytes" } else { 'EMPTY' }) ---")
if ($ttyText) { $sum += ($ttyText -split "`r?`n" | Select-Object -First 40) }
$sum += "--- PPU[0x lines in RPCS3.log: $ppu (log mentions this target: $ours) ---"
if (-not $ours) { $sum += '--- WARNING: the emulator log belongs to ANOTHER concurrent RPCS3 instance; re-run ---' }
if ($modal) { $sum += '--- vcruntime140.dll MODAL in this run: guest did not boot (use the shell launcher) ---' }
if ($boot.Count) { $sum += '--- boot / error lines ---'; $sum += $boot }
$sum | ForEach-Object { Log $_ }
Set-Content -Path (Join-Path $OutDir 'summary.txt') -Value $sum
exit 0
