<#
.SYNOPSIS
    Headless-capable RPCS3 harness for AC-PS3 homebrew SELF/ELF artefacts.

.DESCRIPTION
    Boots a .self/.elf in RPCS3 and captures RPCS3.log + TTY.log + stdout/stderr.

    Two machine-specific problems are handled here (see docs/rpcs3-testing.md):

    1. ANCESTRY POLLUTION.  A process created from this agent session's process
       tree resolves dbghelp.dll / VCRUNTIME140.dll / VCRUNTIME140_1.dll from
       %LOCALAPPDATA%\Programs\le-chat-desktop\resources\bin\vibe-app-server\
       _internal\ instead of C:\Windows\System32\.  RPCS3 aborts on that with a
       MODAL dialog ("Found incorrectly installed module: 'vcruntime140.dll'")
       and never boots.  Scrubbing PATH in the environment block does NOT help
       (proved: scenario S2 in build-ps3-logs/w2c/probe5.txt) -- the pollution
       travels with process ancestry.  Therefore stage 1 re-launches this same
       script through WMI (Win32_Process.Create, parent = WmPrvSE.exe), which
       breaks the chain; stage 2 then starts rpcs3.exe normally.

    2. NO CLEAN CONFIG / NO TIMEOUT.  Stage 2 always runs from a clean copy of
       the emulator (rpcs3.exe + DLLs + qt6\ + fonts\ + optional dev_flash) with
       its own config\ and log\, redirects stdout/stderr, and kills the process
       tree when -TimeoutSec expires.

    Invoked from scripts/rpcs3-run.sh; usable directly:
        powershell -NoProfile -ExecutionPolicy Bypass -File rpcs3-run.ps1 `
            -Self <path> [-OutDir <dir>] [-TimeoutSec 90] [-Gui] [-Screenshot]

.PARAMETER Self
    .self / .elf (or game folder) to boot.

.PARAMETER OutDir
    Where RPCS3.log, TTY.log, rpcs3-stdout.txt, rpcs3-stderr.txt, meta.txt and
    screenshot.png land.  Default build-ps3-logs/rpcs3-runs/<timestamp>.

.PARAMETER TimeoutSec
    Wall-clock limit for the emulator; the process is killed afterwards.

.PARAMETER EmuSrc
    RPCS3 install used as the source of the clean copy.

.PARAMETER WorkDir
    Destination of the clean emulator tree (short path, no spaces, no stray DLLs).

.PARAMETER Gui
    Do not pass --no-gui (a window appears; needed for screenshots).

.PARAMETER Screenshot
    With -Gui: capture the RPCS3 window to <OutDir>\screenshot.png.

.PARAMETER Rebuild
    Delete and re-create the clean emulator tree.

.PARAMETER FreshConfig
    Wipe <WorkDir>\config before the run (loses firmware-installed state).

.PARAMETER NoFirmware
    Do not copy dev_flash (firmware-less run: pure HLE, no LLE module loading).

.PARAMETER NoWmi
    Skip stage 2 (debug only: run in-process, i.e. with the polluted ancestry).

.PARAMETER ExtraArgs
    Extra arguments appended after the target path.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Self,
    [string]$OutDir,
    [int]$TimeoutSec = 90,
    [string]$EmuSrc = (Join-Path $env:USERPROFILE 'Downloads\rspc3'),
    [string]$WorkDir = 'C:\rpcs3clean',
    [switch]$Gui,
    [switch]$Screenshot,
    [switch]$Rebuild,
    [switch]$FreshConfig,
    [switch]$NoFirmware,
    [switch]$NoWmi,
    [string[]]$ExtraArgs = @(),
    # how stage 1 gets a clean-ancestry, interactive-desktop stage 2:
    #   wmi      = Win32_Process.Create (parent WmiPrvSE; works headless)
    #   schtasks = Task Scheduler, LogonType Interactive (real desktop: use for -Gui)
    #   direct   = run in-process (kept for diagnosis: hits the vcruntime fatal)
    [ValidateSet('wmi','schtasks','direct')][string]$Launcher = 'wmi',
    # internal: set when this instance was re-launched by stage 1
    [switch]$Stage2,
    # internal: only build/refresh the clean emulator tree, then exit
    [switch]$PrepareOnly
)

$ErrorActionPreference = 'Stop'

function Log([string]$msg) { Write-Host $msg }

function ResolvePath([string]$p) {
    if ([System.IO.Path]::IsPathRooted($p)) { return [System.IO.Path]::GetFullPath($p) }
    return [System.IO.Path]::GetFullPath([System.IO.Path]::Combine((Get-Location).Path, $p))
}

$scriptPath = $MyInvocation.MyCommand.Path
$repoRoot   = Split-Path -Parent (Split-Path -Parent $scriptPath)   # ac-ps3/

$Self = ResolvePath $Self
if (-not (Test-Path $Self)) { throw "target not found: $Self" }

if (-not $OutDir) {
    $OutDir = Join-Path $repoRoot ("build-ps3-logs\rpcs3-runs\" + (Get-Date -Format 'yyyyMMdd-HHmmss') + '-' + [System.IO.Path]::GetFileName($Self))
}
$OutDir = ResolvePath $OutDir
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

# ===========================================================================
#  STAGE 1: clean emulator tree, then re-launch this script through WMI so the
#           emulator does not inherit this session's DLL search pollution.
# ===========================================================================
if (-not $Stage2) {
    Log "=== rpcs3-run.ps1  (stage 1: prepare + relaunch) ==="
    Log "  target : $Self"
    Log "  outdir : $OutDir"
    Log "  workdir: $WorkDir"

    if (-not (Test-Path (Join-Path $WorkDir 'rpcs3.exe')) -or $Rebuild) {
        Log "--- stage 1: (re)creating clean emulator tree ---"
        $prepArgs = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $scriptPath,
                      '-Self', $Self, '-EmuSrc', $EmuSrc, '-WorkDir', $WorkDir,
                      '-Stage2', '-PrepareOnly', '-OutDir', $OutDir)
        if ($Rebuild)     { $prepArgs += '-Rebuild' }
        if ($FreshConfig) { $prepArgs += '-FreshConfig' }
        if ($NoFirmware)  { $prepArgs += '-NoFirmware' }
        & powershell @prepArgs | ForEach-Object { Log "  $_" }
    }

    if ($NoWmi) { $Launcher = 'direct' }

    if ($Launcher -eq 'direct') {
        Log "--- stage 1: running stage 2 in-process (expected to hit the vcruntime140 fatal) ---"
        & $scriptPath -Self $Self -OutDir $OutDir -TimeoutSec $TimeoutSec -EmuSrc $EmuSrc -WorkDir $WorkDir `
                      -Gui:$Gui -Screenshot:$Screenshot -FreshConfig:$FreshConfig -NoFirmware:$NoFirmware `
                      -Stage2 -Launcher direct -ExtraArgs $ExtraArgs
        exit $LASTEXITCODE
    }

    $done = Join-Path $OutDir 'stage2.done'
    Remove-Item $done -Force -ErrorAction SilentlyContinue

    $fwd = @(
        'powershell.exe',
        '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $scriptPath,
        '-Self', $Self, '-OutDir', $OutDir, '-TimeoutSec', "$TimeoutSec",
        '-EmuSrc', $EmuSrc, '-WorkDir', $WorkDir, '-Stage2'
    )
    if ($FreshConfig) { $fwd += '-FreshConfig' }
    if ($NoFirmware)  { $fwd += '-NoFirmware' }
    $fwd += @('-Launcher', $Launcher)
    if ($Gui)         { $fwd += '-Gui' }
    if ($Screenshot)  { $fwd += '-Screenshot' }
    foreach ($a in $ExtraArgs) { $fwd += @('-ExtraArgs', $a) }
    $cmdLine = ($fwd | ForEach-Object { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } }) -join ' '

    $taskName = $null
    $wmiPid = 0
    if ($Launcher -eq 'schtasks') {
        Log "--- stage 1: starting stage 2 through Task Scheduler (Interactive logon) ---"
        $taskName = 'ACPS3-RPCS3-' + [System.IO.Path]::GetFileName($OutDir)
        try {
            Unregister-ScheduledTask -TaskName $taskName -Confirm:$false -ErrorAction SilentlyContinue
            $act = New-ScheduledTaskAction -Execute 'C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe' -Argument $cmdLine
            $pri = New-ScheduledTaskPrincipal -UserId "$env:USERDOMAIN\$env:USERNAME" -LogonType Interactive -RunLevel Limited
            $set = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries `
                                                -ExecutionTimeLimit (New-TimeSpan -Minutes 15)
            Register-ScheduledTask -TaskName $taskName -Action $act -Principal $pri -Settings $set -Force | Out-Null
            Start-ScheduledTask -TaskName $taskName
            Log "  scheduled task '$taskName' started"
        } catch {
            Log "  !! Task Scheduler launch failed ($($_.Exception.Message))"
            $taskName = $null
        }
    } else {
        Log "--- stage 1: relaunching stage 2 through WMI (clean ancestry) ---"
        try {
            $r = Invoke-CimMethod -ClassName Win32_Process -MethodName Create -Arguments @{ CommandLine = $cmdLine }
            if ($r.ReturnValue -ne 0) { throw "Win32_Process.Create returned $($r.ReturnValue)" }
            $wmiPid = [int]$r.ProcessId
            Log "  stage 2 pid=$wmiPid"
        } catch {
            Log "  !! WMI launch failed ($($_.Exception.Message)) - falling back to direct launch"
            & $scriptPath -Self $Self -OutDir $OutDir -TimeoutSec $TimeoutSec -EmuSrc $EmuSrc -WorkDir $WorkDir `
                          -Gui:$Gui -Screenshot:$Screenshot -FreshConfig:$FreshConfig -NoFirmware:$NoFirmware `
                          -Stage2 -Launcher direct -ExtraArgs $ExtraArgs
            exit $LASTEXITCODE
        }
    }

    # wait for stage 2 (it enforces its own emulator timeout)
    $hardDeadline = (Get-Date).AddSeconds($TimeoutSec + 180)
    while ((Get-Date) -lt $hardDeadline) {
        if (Test-Path $done) { break }
        if ($wmiPid -and -not (Get-Process -Id $wmiPid -ErrorAction SilentlyContinue)) {
            # stage 2's process object is gone: give it a few seconds to flush
            # summary.txt / stage2.done before declaring a hard failure
            $grace = (Get-Date).AddSeconds(20)
            while ((Get-Date) -lt $grace -and -not (Test-Path $done)) { Start-Sleep -Milliseconds 250 }
            break
        }
        Start-Sleep -Milliseconds 400
    }
    Start-Sleep -Milliseconds 400

    if ($taskName) {
        Get-Process rpcs3 -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
        Unregister-ScheduledTask -TaskName $taskName -Confirm:$false -ErrorAction SilentlyContinue
    }

    $summary = Join-Path $OutDir 'summary.txt'
    if (Test-Path $summary) {
        Get-Content $summary | ForEach-Object { Write-Host $_ }
    } else {
        Log "  !! stage 2 produced no summary.txt (see $OutDir)"
        Get-ChildItem $OutDir | ForEach-Object { Log "     $($_.Name)" }
        exit 1
    }
    exit 0
}

# ===========================================================================
#  STAGE 2: (clean ancestry) build/maintain the tree, run rpcs3.exe, capture.
# ===========================================================================
$emuExe = Join-Path $WorkDir 'rpcs3.exe'

if (-not (Test-Path $emuExe)) {
    if (-not (Test-Path (Join-Path $EmuSrc 'rpcs3.exe'))) { throw "no rpcs3.exe in $EmuSrc" }
    Log "--- creating clean emulator tree $WorkDir from $EmuSrc ---"
    New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
    Copy-Item (Join-Path $EmuSrc 'rpcs3.exe') $WorkDir -Force
    Get-ChildItem -Path $EmuSrc -Filter *.dll -File | ForEach-Object { Copy-Item $_.FullName $WorkDir -Force }
    foreach ($d in 'qt6', 'fonts', 'Icons') {
        $src = Join-Path $EmuSrc $d
        if (Test-Path $src) { Copy-Item $src -Destination $WorkDir -Recurse -Force }
    }
    if (-not $NoFirmware) {
        $fw = Join-Path $EmuSrc 'dev_flash'
        if (Test-Path (Join-Path $fw 'sys')) { Copy-Item $fw -Destination $WorkDir -Recurse -Force }
    }
    foreach ($d in 'config', 'log', 'dev_hdd0', 'dev_hdd1', 'dev_bdvd', 'dev_usb000', 'screenshots', 'cache') {
        New-Item -ItemType Directory -Force -Path (Join-Path $WorkDir $d) | Out-Null
    }
}

if ($FreshConfig) {
    $cfg = Join-Path $WorkDir 'config'
    if (Test-Path $cfg) { Remove-Item -Recurse -Force $cfg }
}
foreach ($d in 'config', 'log') { New-Item -ItemType Directory -Force -Path (Join-Path $WorkDir $d) | Out-Null }

# drop the previous run's logs so a stale TTY.log is never mistaken for output
foreach ($f in 'log\RPCS3.log', 'log\TTY.log') {
    $p = Join-Path $WorkDir $f
    if (Test-Path $p) { Remove-Item $p -Force }
}

if ($PrepareOnly) {
    Log "--- emulator tree ready: $WorkDir ---"
    exit 0
}

# ---------------------------------------------------------------- launch ----
$argsList = New-Object System.Collections.Generic.List[string]
if (-not $Gui) { $argsList.Add('--no-gui') }
$argsList.Add($Self)
foreach ($a in $ExtraArgs) { $argsList.Add($a) }

$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName               = $emuExe
$psi.WorkingDirectory       = $WorkDir
$psi.UseShellExecute        = $false
$psi.RedirectStandardOutput = $true
$psi.RedirectStandardError  = $true
$psi.RedirectStandardInput  = $true
$psi.CreateNoWindow         = (-not $Gui)
$psi.Arguments              = ($argsList | ForEach-Object { '"' + $_ + '"' }) -join ' '

# Belt and braces: even in stage 2 the environment block is rebuilt from scratch.
$la = $env:LOCALAPPDATA; if (-not $la) { $la = "$env:USERPROFILE\AppData\Local" }
$cleanEnv = [ordered]@{
    SystemRoot = 'C:\Windows'; windir = 'C:\Windows'; SystemDrive = 'C:'
    PATH       = 'C:\Windows\System32;C:\Windows;C:\Windows\System32\Wbem'
    PATHEXT    = '.COM;.EXE;.BAT;.CMD'
    ComSpec    = 'C:\Windows\System32\cmd.exe'
    TEMP       = "$la\Temp"; TMP = "$la\Temp"
    USERPROFILE = $env:USERPROFILE; HOMEDRIVE = 'C:'; HOMEPATH = $env:HOMEPATH
    APPDATA    = $env:APPDATA; LOCALAPPDATA = $la; ProgramData = 'C:\ProgramData'
    ProgramFiles = 'C:\Program Files'; 'ProgramFiles(x86)' = 'C:\Program Files (x86)'
    NUMBER_OF_PROCESSORS = "$($env:NUMBER_OF_PROCESSORS)"
    PROCESSOR_ARCHITECTURE = 'AMD64'; OS = 'Windows_NT'
    USERNAME = $env:USERNAME; USERDOMAIN = $env:USERDOMAIN
}
$psi.EnvironmentVariables.Clear()
foreach ($k in $cleanEnv.Keys) {
    if ("$($cleanEnv[$k])" -ne '') { $psi.EnvironmentVariables[$k] = "$($cleanEnv[$k])" }
}

$sw = [System.Diagnostics.Stopwatch]::StartNew()
$proc = [System.Diagnostics.Process]::Start($psi)
$outTask = $proc.StandardOutput.ReadToEndAsync()
$errTask = $proc.StandardError.ReadToEndAsync()

$shot = $null
if ($Gui -and $Screenshot) {
    Start-Sleep -Seconds 15        # let the render window come up
    $proc.Refresh()
    $shot = Join-Path $OutDir 'screenshot.png'
    try {
        Add-Type -AssemblyName System.Drawing
        if (-not ('W2CWnd' -as [type])) {
            Add-Type @"
using System;
using System.Runtime.InteropServices;
public class W2CWnd {
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
}
"@
        }
        $h = [IntPtr]::Zero
        if ($proc.MainWindowHandle) { $h = [IntPtr]$proc.MainWindowHandle }
        # prefer the largest top-level window of the process (the render window
        # is not MainWindowHandle once the emulator window exists)
        if (-not ('W2CEnum' -as [type])) {
            Add-Type @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public class W2CEnum {
  [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc p, IntPtr l);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  delegate bool EnumProc(IntPtr h, IntPtr l);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
  public static IntPtr Largest(uint wanted) {
    IntPtr best = IntPtr.Zero; long bestArea = 0;
    EnumWindows((h, l) => {
      uint pid; GetWindowThreadProcessId(h, out pid);
      if (pid != wanted || !IsWindowVisible(h)) return true;
      RECT r; if (!GetWindowRect(h, out r)) return true;
      long a = (long)(r.Right - r.Left) * (r.Bottom - r.Top);
      if (a > bestArea) { bestArea = a; best = h; }
      return true;
    }, IntPtr.Zero);
    return best;
  }
}
"@
        }
        $largest = [W2CEnum]::Largest([uint32]$proc.Id)
        if ($largest -ne [IntPtr]::Zero) { $h = $largest }
        if ($h -eq [IntPtr]::Zero) { throw 'RPCS3 has no visible window (headless?)' }
        [void][W2CWnd]::SetForegroundWindow($h)
        Start-Sleep -Milliseconds 900
        $cr = New-Object W2CWnd+RECT; [void][W2CWnd]::GetClientRect($h, [ref]$cr)
        $pt = New-Object W2CWnd+POINT; [void][W2CWnd]::ClientToScreen($h, [ref]$pt)
        $w = $cr.Right - $cr.Left; $hh = $cr.Bottom - $cr.Top
        if ($w -le 0 -or $hh -le 0) { throw "window has no client area ($w x $hh)" }
        $bmp = New-Object System.Drawing.Bitmap $w, $hh
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        $g.CopyFromScreen($pt.X, $pt.Y, 0, 0, (New-Object System.Drawing.Size $w, $hh))
        $bmp.Save($shot, [System.Drawing.Imaging.ImageFormat]::Png)
        $g.Dispose(); $bmp.Dispose()
    } catch {
        $script:shotError = $_.Exception.Message
        Log "  screenshot FAILED: $($_.Exception.Message)"
        $shot = $null
    }
}

$timedOut = $false
if (-not $proc.WaitForExit($TimeoutSec * 1000)) {
    $timedOut = $true
    try { $proc.Kill() } catch { }
    [void]$proc.WaitForExit(15000)
}
$sw.Stop()
$rc = if ($timedOut) { 'TIMEOUT(emu killed)' } else { "$($proc.ExitCode)" }

$stdoutTxt = ''; $stderrTxt = ''
try { $stdoutTxt = $outTask.Result } catch { }
try { $stderrTxt = $errTask.Result } catch { }
Set-Content -Path (Join-Path $OutDir 'rpcs3-stdout.txt') -Value $stdoutTxt -Encoding UTF8
Set-Content -Path (Join-Path $OutDir 'rpcs3-stderr.txt') -Value $stderrTxt -Encoding UTF8

foreach ($f in 'RPCS3.log', 'TTY.log') {
    $src = Join-Path $WorkDir "log\$f"
    if (Test-Path $src) { Copy-Item $src (Join-Path $OutDir $f) -Force }
}

Set-Content -Path (Join-Path $OutDir 'meta.txt') -Value @(
    "date        : $(Get-Date -Format o)",
    "target      : $Self",
    "emulator    : $WorkDir\rpcs3.exe",
    "args        : $($argsList -join ' ')",
    "gui         : $([bool]$Gui)   screenshot: $([bool]$Screenshot)",
    "firmware    : $(if (Test-Path (Join-Path $WorkDir 'dev_flash\sys')) { (Get-Content (Join-Path $WorkDir 'config\config.yml') -Raw -ErrorAction SilentlyContinue | Out-Null); 'dev_flash present' } else { 'absent' })",
    "env PATH    : $($cleanEnv['PATH'])",
    "launcher    : $Launcher",
    "rc          : $rc",
    "elapsed s   : $([math]::Round($sw.Elapsed.TotalSeconds,1))"
) -Encoding UTF8

# ------------------------------------------------------------- summary -----
$lines = New-Object System.Collections.Generic.List[string]
$lines.Add("=== rpcs3-run result: rc=$rc  elapsed=$([math]::Round($sw.Elapsed.TotalSeconds,1))s  out=$OutDir ===")
$ttyPath = Join-Path $OutDir 'TTY.log'
if (Test-Path $ttyPath) {
    $ttyTxt = Get-Content $ttyPath -Raw
    if ($null -eq $ttyTxt) { $ttyTxt = '' }
    $ttyTxt = $ttyTxt -replace "`r", ''
    $lines.Add("--- TTY.log ($((Get-Item $ttyPath).Length) bytes) ---")
    if ($ttyTxt.Trim()) { $ttyTxt.Trim() -split "`n" | ForEach-Object { $lines.Add("  $_") } }
    else { $lines.Add('  (empty: the guest never wrote to the LV2 TTY)') }
} else { $lines.Add('--- TTY.log: MISSING (RPCS3 never created it: it did not boot) ---') }

if ($null -eq $stdoutTxt) { $stdoutTxt = '' }
if ($null -eq $stderrTxt) { $stderrTxt = '' }
if ($stdoutTxt.Trim()) { $lines.Add('--- rpcs3 stdout ---'); $stdoutTxt.Trim() -split "`n" | ForEach-Object { $lines.Add("  $_") } }
if ($stderrTxt.Trim()) { $lines.Add('--- rpcs3 stderr ---'); $stderrTxt.Trim() -split "`n" | ForEach-Object { $lines.Add("  $_") } }

$logPath = Join-Path $OutDir 'RPCS3.log'
if (Test-Path $logPath) {
    $rl = Get-Content $logPath
    $lines.Add("--- RPCS3.log ($((Get-Item $logPath).Length) bytes, $($rl.Count) lines) ---")
    $lines.Add('--- header ---')
    $rl | Select-Object -First 8 | ForEach-Object { $lines.Add("  $_") }
    $lines.Add('--- fatal / boot / firmware / TTY lines ---')
    $rl | Select-String -Pattern 'incorrectly installed|Fatal|firmware|Firmware|Booting application|SELF header|ELF header|Elf path|Entry point|TTY|sys_process_exit|Exiting|·F ' |
        Select-Object -First 60 | ForEach-Object { $lines.Add("  $($_.Line)") }
    $lines.Add('--- last 12 lines ---')
    $rl | Select-Object -Last 12 | ForEach-Object { $lines.Add("  $_") }
} else { $lines.Add('--- RPCS3.log: MISSING ---') }

if ($shot) { $lines.Add("--- screenshot: $shot ---") }
elseif ($Gui -and $Screenshot) { $lines.Add("--- screenshot: FAILED ($(if ($script:shotError) { $script:shotError } else { 'not attempted' })) ---") }

$lines | Set-Content (Join-Path $OutDir 'summary.txt') -Encoding UTF8
$lines | ForEach-Object { Log $_ }
New-Item -ItemType File -Force -Path (Join-Path $OutDir 'stage2.done') | Out-Null
exit 0
