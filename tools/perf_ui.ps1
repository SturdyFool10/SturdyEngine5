<#
.SYNOPSIS
  Measures the UI Workbench's frame rate and per-stage cost on one graphics backend.

.DESCRIPTION
  Launches UiWorkbench with STURDY_PERF_LOG=1, brings its window to the foreground and keeps the mouse moving over it for the whole run.
  Both matter: a window with no focus or input gets throttled by Windows and by GPU drivers (frame rate collapsed from ~3400 to ~600 within
  seconds in testing), which measures the throttle and not the engine.

  Prints the median FPS, then the engine's own per-stage averages (PERFSTAGE / PERFFEATURE / PERFUI lines in Logs/UiWorkbench.log).

.PARAMETER Backend   vulkan | d3d12 | webgpu
.PARAMETER Gpu       integrated | discrete | lowpower | highperformance (default: the engine's own choice).
.PARAMETER Stress    Number of labelled cells of the benchmark stress layer (STURDY_UI_STRESS); 0 = the normal workbench.
.PARAMETER Exe       Path to UiWorkbench.exe (default: the dist build).
.PARAMETER Seconds   How long to run (default 20); the first 4 seconds are warm-up and excluded from the median.
.PARAMETER Detail    Also print the PERFSTAGE / PERFFEATURE / PERFUI lines.

.EXAMPLE
  powershell -File tools/perf_ui.ps1 -Backend vulkan -Detail
#>
param(
    [ValidateSet('vulkan', 'd3d12', 'webgpu')] [string] $Backend = 'vulkan',
    [ValidateSet('', 'integrated', 'discrete', 'lowpower', 'highperformance')] [string] $Gpu = '',
    [int] $Stress = 0,
    [string] $Exe = (Join-Path $PSScriptRoot '..\build\x86-64\win\dist\bin\UiWorkbench.exe'),
    [int] $Seconds = 20,
    [switch] $Detail
)

Add-Type @"
using System; using System.Runtime.InteropServices;
public class SturdyPerfWin {
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, int dx, int dy, uint d, UIntPtr e);
  public struct RECT { public int L, T, R, B; }
}
"@

$root = Resolve-Path (Join-Path $PSScriptRoot '..')
$log = Join-Path $root 'Logs\UiWorkbench.log'
Remove-Item $log -ErrorAction SilentlyContinue
$env:STURDY_PERF_LOG = '1'
$env:STURDY_GRAPHICS_BACKEND = $Backend
if ($Stress -gt 0) { $env:STURDY_UI_STRESS = "$Stress" } else { Remove-Item Env:STURDY_UI_STRESS -ErrorAction SilentlyContinue }
if ($Gpu) { $env:STURDY_GPU = $Gpu } else { Remove-Item Env:STURDY_GPU -ErrorAction SilentlyContinue }

$process = Start-Process (Resolve-Path $Exe) -PassThru -WorkingDirectory $root
try {
    Start-Sleep -Seconds 3
    $process.Refresh()
    [void][SturdyPerfWin]::SetForegroundWindow($process.MainWindowHandle)
    $rect = New-Object SturdyPerfWin+RECT
    [void][SturdyPerfWin]::GetWindowRect($process.MainWindowHandle, [ref]$rect)
    $cx = ($rect.L + $rect.R) / 2
    $cy = ($rect.T + $rect.B) / 2
    $steps = [Math]::Max(1, ($Seconds - 3) * 10)
    for ($i = 0; $i -lt $steps; $i++) {
        [void][SturdyPerfWin]::SetCursorPos([int]($cx + 60 * [Math]::Sin($i / 6.0)), [int]($cy + 40 * [Math]::Cos($i / 6.0)))
        [SturdyPerfWin]::mouse_event(1, 1, 0, 0, [UIntPtr]::Zero)
        Start-Sleep -Milliseconds 100
    }
} finally {
    if (-not $process.HasExited) { Stop-Process $process -Force }
}

$lines = Get-Content $log
$adapter = $lines | Select-String 'PERFADAPTER' | Select-Object -First 1
if ($adapter) { $adapter.Line.Substring($adapter.Line.IndexOf('PERFADAPTER')) }

$samples = @()
foreach ($line in ($lines | Select-String 'PERF frames')) {
    if ($line.Line -match 'avg_ms=([\d.]+) p50_ms=([\d.]+) p99_ms=([\d.]+).*fps=(\d+) build_ms=([\d.]+) render_ms=([\d.]+)') {
        $samples += [pscustomobject]@{ Avg = [double]$Matches[1]; P99 = [double]$Matches[3]; Fps = [int]$Matches[4]; Build = [double]$Matches[5]; Render = [double]$Matches[6] }
    }
}
$samples = $samples | Select-Object -Skip 3
if (-not $samples) { Write-Error "no PERF lines in $log (the build must include the STURDY_PERF_LOG logger)"; exit 1 }
$sorted = $samples | Sort-Object Fps
$median = $sorted[[int]($sorted.Count / 2)]
"{0}: median {1} FPS  ({2:N4} ms/frame, p99 {3:N3} ms, UI build {4:N3} ms, render {5:N3} ms)  min {6} / max {7} over {8} s" -f `
    $Backend, $median.Fps, $median.Avg, $median.P99, $median.Build, $median.Render, $sorted[0].Fps, $sorted[-1].Fps, $samples.Count

if ($Detail) {
    foreach ($tag in 'PERFSTAGE', 'PERFFEATURE', 'PERFUI') {
        $last = $lines | Select-String $tag | Select-Object -Last 1
        if ($last) { ($last.Line.Substring($last.Line.IndexOf($tag)) -replace ' ', "`n    ") }
    }
}
