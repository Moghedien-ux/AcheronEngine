# ==========================================================================
#  Shared helpers for the Acheron developer scripts (Windows PowerShell 5.1).
#  Dot-source it:  . "$PSScriptRoot\lib\common.ps1"
#  Defines $AchRoot (repo root of this checkout) and $AchDevDir.
# ==========================================================================
$AchDevDir = Split-Path $PSScriptRoot -Parent
$AchRoot     = Split-Path (Split-Path $AchDevDir -Parent) -Parent
$AchLogs     = Join-Path $AchRoot 'Tools\logs'
$Utf8NoBom   = New-Object System.Text.UTF8Encoding($false)

function Expand-AchPath([string]$p) {
  if (-not $p) { return $p }
  return [Environment]::ExpandEnvironmentVariables($p)
}

function Read-Text([string]$path) {   # also while a program that was just stopped still has it open
  $fs = New-Object IO.FileStream($path, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
  $r = New-Object IO.StreamReader($fs, [Text.Encoding]::UTF8)
  try { return $r.ReadToEnd() } finally { $r.Dispose() }
}
function Write-Text([string]$path, [string]$text) {
  $d = Split-Path $path -Parent
  if ($d -and -not (Test-Path $d)) { New-Item -ItemType Directory -Force $d | Out-Null }
  [IO.File]::WriteAllText($path, $text, $Utf8NoBom)
}

function Read-Json([string]$path) {
  if (-not (Test-Path $path)) { return $null }
  return (Read-Text $path | ConvertFrom-Json)
}
function Write-Json([string]$path, $obj) {
  $j = $obj | ConvertTo-Json -Depth 12
  # PS 5.1 escapes these; put them back for readability (still valid JSON).
  $j = $j -replace '\\u003c', '<' -replace '\\u003e', '>' -replace '\\u0027', "'" -replace '\\u0026', '&'
  $tmp = "$path.tmp"
  Write-Text $tmp $j
  Move-Item -Force $tmp $path
}

function Now-Iso { return (Get-Date).ToString('yyyy-MM-ddTHH:mm:ss') }
function Today { return (Get-Date).ToString('yyyy-MM-dd') }

# ---------------------------------------------------------------- GPU lock
# One build / validation / screenshot / benchmark at a time across every checkout.
# File: $env:ACHERON_GPU_LOCK or <repo>\Tools\logs\gpu.lock. Content: pid + process start
# ticks + token. Stale when the pid is gone or was reused. Re-entrant: a child process that
# inherits ACHERON_GPU_LOCK_TOKEN equal to the file's token runs without re-acquiring.
function Get-GpuLockPath {
  if ($env:ACHERON_GPU_LOCK) { return $env:ACHERON_GPU_LOCK }
  return (Join-Path $AchLogs 'gpu.lock')
}
function Read-GpuLock([string]$path) {
  try { return (Read-Text $path | ConvertFrom-Json) } catch { return $null }
}
function Test-GpuLockStale([string]$path) {
  $c = Read-GpuLock $path
  if (-not $c) {
    # Unreadable/half-written: stale only if it has been like that for a while.
    try { return ((Get-Date) - (Get-Item $path).LastWriteTime).TotalSeconds -gt 30 } catch { return $false }
  }
  $p = Get-Process -Id $c.pid -ErrorAction SilentlyContinue
  if (-not $p) { return $true }
  try { if ($p.StartTime.ToUniversalTime().Ticks -ne [int64]$c.start) { return $true } } catch { }
  return $false
}
function Enter-GpuLock([string]$Purpose = 'gpu', [int]$TimeoutMinutes = 180) {
  $path = Get-GpuLockPath
  $dir = Split-Path $path -Parent
  if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Force $dir | Out-Null }
  if ($env:ACHERON_GPU_LOCK_TOKEN -and (Test-Path $path)) {
    $c = Read-GpuLock $path
    if ($c -and $c.token -eq $env:ACHERON_GPU_LOCK_TOKEN) { return $null }   # held by an ancestor
  }
  $token = [guid]::NewGuid().ToString('N')
  $me = Get-Process -Id $PID
  $body = @{ pid = $PID; start = $me.StartTime.ToUniversalTime().Ticks; token = $token; purpose = $Purpose;
             cwd = (Get-Location).Path; since = (Now-Iso) } | ConvertTo-Json -Compress
  $deadline = (Get-Date).AddMinutes($TimeoutMinutes)
  $announced = $false
  while ($true) {
    $ok = $false
    try {
      $fs = [IO.File]::Open($path, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
      $bytes = $Utf8NoBom.GetBytes($body); $fs.Write($bytes, 0, $bytes.Length); $fs.Close()
      $ok = $true
    } catch { $ok = $false }
    if ($ok -and $Purpose -match '^(perf|bench|ab_bench)' -and (Test-GbvBusy)) {   # timings want the machine for themselves
      Remove-Item -Force $path -ErrorAction SilentlyContinue
      if (-not $announced) { [Console]::Error.WriteLine('waiting for gbv.lock (GPU validation is running)'); $announced = $true }
      while (Test-GbvBusy) { Start-Sleep -Seconds 5 }
      $deadline = (Get-Date).AddMinutes($TimeoutMinutes)
      continue
    }
    if ($ok) { $env:ACHERON_GPU_LOCK_TOKEN = $token; return $token }
    if (Test-GpuLockStale $path) { Remove-Item -Force $path -ErrorAction SilentlyContinue; continue }
    if ((Get-Date) -gt $deadline) { throw "gpu.lock: timed out after $TimeoutMinutes min waiting for $path" }
    if (-not $announced) {
      $c = Read-GpuLock $path
      $who = if ($c) { "pid $($c.pid), $($c.purpose), since $($c.since)" } else { 'unknown' }
      [Console]::Error.WriteLine("waiting for gpu.lock ($who)")
      $announced = $true
    }
    Start-Sleep -Seconds 5
  }
}
# GPU validation patches shaders on the CPU for half an hour and hardly touches the GPU. While it runs it holds gbv.lock
# and gives gpu.lock back, so builds and screenshots go on beside it; timings (perf, bench) wait for both.
# gbv.lock is only taken while gpu.lock is held, and nobody waits for it with gpu.lock in hand: no deadlock.
function Get-GbvLockPath { return (Join-Path (Split-Path (Get-GpuLockPath) -Parent) 'gbv.lock') }
function Test-GbvBusy {
  $p = Get-GbvLockPath
  if (-not (Test-Path $p)) { return $false }
  if (Test-GpuLockStale $p) { Remove-Item -Force $p -ErrorAction SilentlyContinue; return $false }
  return $true
}
function Enter-GbvLock {   # caller holds gpu.lock; afterwards only gbv.lock
  while (Test-GbvBusy) {
    Exit-GpuLock $env:ACHERON_GPU_LOCK_TOKEN
    while (Test-GbvBusy) { Start-Sleep -Seconds 5 }
    $null = Enter-GpuLock 'validate'
  }
  $token = [guid]::NewGuid().ToString('N')
  $body = @{ pid = $PID; start = (Get-Process -Id $PID).StartTime.ToUniversalTime().Ticks; token = $token; purpose = 'gpu-validation';
             cwd = (Get-Location).Path; since = (Now-Iso) } | ConvertTo-Json -Compress
  [IO.File]::WriteAllText((Get-GbvLockPath), $body, $Utf8NoBom)
  Exit-GpuLock $env:ACHERON_GPU_LOCK_TOKEN
  return $token
}
function Exit-GbvLock($token) {
  $p = Get-GbvLockPath
  $c = if (Test-Path $p) { Read-GpuLock $p } else { $null }
  if ($token -and $c -and $c.token -eq $token) { Remove-Item -Force $p -ErrorAction SilentlyContinue }
}

function Exit-GpuLock($token) {
  if (-not $token) { return }
  $path = Get-GpuLockPath
  $c = Read-GpuLock $path
  if ($c -and $c.token -eq $token) { Remove-Item -Force $path -ErrorAction SilentlyContinue }
  if ($env:ACHERON_GPU_LOCK_TOKEN -eq $token) { $env:ACHERON_GPU_LOCK_TOKEN = $null }
}

# ---------------------------------------------------------------- processes
function Format-Arg([string]$a) {
  if ($a -eq '') { return '""' }
  if ($a -notmatch '[\s"]') { return $a }
  # Windows argv quoting: escape quotes, double backslashes that precede a quote / the end.
  $s = $a -replace '(\\*)"', '$1$1\"'
  $s = $s -replace '(\\+)$', '$1$1'
  return '"' + $s + '"'
}
function Join-Args([string[]]$list) { return (($list | ForEach-Object { Format-Arg $_ }) -join ' ') }

function Stop-ProcessTree([int]$procId) {
  if ($procId -le 0) { return }
  & taskkill.exe /PID $procId /T /F 2>&1 | Out-Null
}

# Kill engine executables started from a given folder (hung AcheronStudio etc.).
function Stop-EngineProcesses([string]$underPath) {
  foreach ($n in 'AcheronStudio', 'AcheronGame', 'GpuDrivenDemo') {
    Get-Process -Name $n -ErrorAction SilentlyContinue | ForEach-Object {
      $p = $null; try { $p = $_.Path } catch { }
      if (-not $underPath -or ($p -and $p.StartsWith($underPath, [StringComparison]::OrdinalIgnoreCase))) {
        Stop-ProcessTree $_.Id
      }
    }
  }
}

# Run an exe with redirected output, a hard timeout and tree-kill. Returns @{Code;TimedOut;Out;Err}.
function Invoke-Captured([string]$exe, [string[]]$argList, [string]$cwd, [string]$outFile, [int]$timeoutMinutes, [hashtable]$envMap = @{}) {
  $empty = Join-Path $AchLogs 'empty.txt'
  if (-not (Test-Path $empty)) { Write-Text $empty '' }
  $saved = @{}
  foreach ($k in $envMap.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k); [Environment]::SetEnvironmentVariable($k, $envMap[$k]) }
  try {
    $p = Start-Process -FilePath $exe -ArgumentList (Join-Args $argList) -WorkingDirectory $cwd -NoNewWindow -PassThru `
                       -RedirectStandardOutput $outFile -RedirectStandardError "$outFile.err" -RedirectStandardInput $empty
  } finally {
    foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k]) }
  }
  $null = $p.Handle
  $timedOut = -not $p.WaitForExit([int]([Math]::Min([int64]$timeoutMinutes * 60000, [int]::MaxValue)))
  if ($timedOut) { Stop-ProcessTree $p.Id; Stop-EngineProcesses $cwd; $p.WaitForExit(15000) | Out-Null }
  $code = if ($timedOut) { -1 } else { $p.ExitCode }
  $out = if (Test-Path $outFile) { Read-Text $outFile } else { '' }
  $err = if (Test-Path "$outFile.err") { Read-Text "$outFile.err" } else { '' }
  return @{ Code = $code; TimedOut = $timedOut; Out = $out; Err = $err }
}

# Run one of the .ps1 scripts as a child PowerShell. Child inherits the env (lock token).
function Invoke-DevScript([string]$script, [string[]]$scriptArgs, [string]$outFile, [int]$timeoutMinutes) {
  $ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
  $argList = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $script) + $scriptArgs
  return Invoke-Captured $ps $argList (Split-Path $script -Parent) $outFile $timeoutMinutes
}

function Get-FilteredLines([string]$text, [string]$pattern, [int]$cap = 60) {
  $lines = @($text -split "`r?`n" | Where-Object { $_ -match $pattern } | Select-Object -Unique)
  if ($lines.Count -gt $cap) { $lines = @($lines[0..($cap - 2)]) + "... ($($lines.Count - $cap + 1) more lines in the log)" }
  return $lines
}

