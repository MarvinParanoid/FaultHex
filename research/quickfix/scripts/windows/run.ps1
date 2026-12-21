# usage: powershell -File scripts\windows\run.ps1 -Build A-msvc-none [-Only 'socket_*,*partial_init*'] [-TimeoutSec 900]
# Runs tests/plan.txt against $env:QFP_WORK\build\<Build>\qf_preflight.exe (default work dir: <bundle>\work).
# For an ASan build the directory of the MSVC ASan runtime DLL must be on PATH.
param(
  [Parameter(Mandatory)] [string] $Build,
  [string] $Only = '',
  [int] $TimeoutSec = 900
)
$ErrorActionPreference = 'Stop'
$root = Resolve-Path (Join-Path $PSScriptRoot '..\..')
$work = if ($env:QFP_WORK) { $env:QFP_WORK } else { Join-Path $root 'work' }
$dir = Join-Path $work "build\$Build"
$exe = Join-Path $dir 'qf_preflight.exe'
$spec = (Get-Content (Join-Path $dir 'qfp_spec.txt') -Raw).Trim()
$runtime = Join-Path $work "runtime\$Build"
$logs = Join-Path $work "results\runs\$Build"
New-Item -ItemType Directory -Force $logs | Out-Null
$patterns = @($Only -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne '' })
$plan = Get-Content (Join-Path $root 'tests\plan.txt') | Where-Object { $_.Trim() -ne '' }
$summary = @()
foreach ($entry in $plan) {
  $step = $entry.Trim() -split '\s+'
  $name = ($step -join '_')
  if ($patterns.Count -gt 0 -and -not ($patterns | Where-Object { $name -like $_ })) { continue }
  $log = Join-Path $logs "$name.log"
  $arguments = @("`"$spec`"", "`"$runtime`"") + $step
  $started = Get-Date
  $process = Start-Process -FilePath $exe -ArgumentList $arguments -NoNewWindow -PassThru `
    -RedirectStandardOutput $log -RedirectStandardError "$log.err" -WorkingDirectory $dir
  $null = $process.Handle
  if (-not $process.WaitForExit($TimeoutSec * 1000)) {
    Stop-Process -Id $process.Id -Force
    $code = 'TIMEOUT'
  } else {
    $process.WaitForExit()
    $code = $process.ExitCode
  }
  $seconds = [int]((Get-Date) - $started).TotalSeconds
  $text = (Get-Content $log -Raw) + (Get-Content "$log.err" -Raw)
  $asan = if ($text -match 'ERROR: AddressSanitizer: ([\w-]+)') { $Matches[1] } else { '-' }
  $fails = ([regex]::Matches($text, '(?m)^FAIL ')).Count
  $passes = ([regex]::Matches($text, '(?m)^PASS ')).Count
  $na = ([regex]::Matches($text, '(?m)^N/A ')).Count
  $line = '{0,-38} exit={1,-8} pass={2,-3} fail={3,-2} na={4} asan={5} {6}s' -f $name, $code, $passes, $fails, $na, $asan, $seconds
  $line
  $summary += $line
}
if ($summary.Count -eq 0) { throw "no plan step matches -Only '$Only'" }
$summary | Set-Content -Encoding utf8 (Join-Path $logs 'summary.txt')
