# Runs an extracted Windows kit without a FIX client and without developer
# tools. The counterpart of check-linux-kit.sh, for Windows PowerShell 5.1 and
# PowerShell 7.
#
#   check-windows-kit.ps1 -Kit <kit directory> -Work <new directory>
#                         [-Sha256 <of the program>] [-Revision <commit>]
#
# The kit is copied to a directory whose name no single legacy code page can
# hold, its files are made read-only, and the results go elsewhere.
param(
  [Parameter(Mandatory)][string]$Kit,
  [Parameter(Mandatory)][string]$Work,
  [string]$Sha256,
  [string]$Revision,
  [string]$Program = 'bin\faulthex.exe'
)
$ErrorActionPreference = 'Stop'

function Stop-Check([string]$Text) {
  Write-Host "FAILED  $Text"
  exit 1
}

if (Test-Path -LiteralPath $Work) { Stop-Check "$Work exists already" }
$Work = (New-Item -ItemType Directory -Path $Work).FullName
# In code points, because this file is read as the system's code page by PowerShell 5.1.
$letters = "M$([char]0xFC)ller $([char]0x422)$([char]0x435)$([char]0x441)$([char]0x442) $([char]0x6771)$([char]0x4EAC)"
$copy = Join-Path $Work "kit $letters"
$runs = (New-Item -ItemType Directory -Path (Join-Path $Work "runs $letters")).FullName
Copy-Item -LiteralPath $Kit -Destination $copy -Recurse
$files = @(Get-ChildItem -LiteralPath $copy -Recurse -File)
foreach ($file in $files) { $file.IsReadOnly = $true }
$exe = Join-Path $copy $Program
$examples = Join-Path $copy 'share/doc/faulthex/examples/scenarios'

# Check <name> <expected exit code> <arguments>: the program's output, as lines.
function Check([string]$Name, [int]$Want, [string[]]$Arguments) {
  $out = @(& $exe @Arguments)
  $got = $LASTEXITCODE
  [IO.File]::WriteAllLines((Join-Path $runs "$Name.txt"), [string[]]$out)
  if ($got -ne $Want) {
    $out | Out-Host
    Stop-Check "${Name}: exit code $got, expected $Want"
  }
  Write-Host "ok      $Name (exit code $got)"
  $out
}

Write-Host "system  $([Environment]::OSVersion.VersionString), PowerShell $($PSVersionTable.PSVersion)"
$version = Check 'version' 0 @('--version')
$sum = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash.ToLowerInvariant()
$commit = "$($version -match '^  revision ')" -replace '^  revision +', ''
$info = Get-Content -LiteralPath (Join-Path $copy 'BUILD-INFO.txt')
if ($Sha256 -and $sum -ne $Sha256) { Stop-Check "the program has the SHA-256 $sum, expected $Sha256" }
if ($Revision -and $commit -ne $Revision) { Stop-Check "the program is of $commit, expected $Revision" }
if ($info -notcontains "executable: $($Program.Replace('\', '/')) (sha256 $sum)" -or
    $info -notcontains "source_revision: $commit") {
  Stop-Check 'BUILD-INFO.txt is not about this program'
}
Write-Host "ok      BUILD-INFO.txt names this program and $commit"

$null = Check 'baseline' 0 @('demo', 'baseline', '--out', (Join-Path $runs 'baseline'))
$buggy = Check 'duplicate-buggy' 1 @('demo', 'duplicate', '--client', 'buggy', '--out', (Join-Path $runs 'buggy'))
if (-not ($buggy -match '^FAIL: duplicate: invariant client\.counts_execution_once')) {
  Stop-Check 'duplicate-buggy: not the expected reason'
}

$config = Join-Path $examples 'serve-scenario.json'
$scenarios = @(Get-ChildItem -LiteralPath $examples -File -Filter '*.json' | Where-Object { $_.Name -ne 'serve-scenario.json' })
if ($scenarios.Count -eq 0) { Stop-Check 'no scenarios' }
foreach ($scenario in $scenarios) {
  $null = Check "validate-$($scenario.BaseName)" 0 @('scenario', 'validate', $scenario.FullName, '--config', $config)
}
Write-Host "ok      $($scenarios.Count) scenarios"

# A broker nobody connects to: it listens on a free port, gives up after two seconds, and
# writes its results.
$settings = Get-Content -LiteralPath $config -Raw | ConvertFrom-Json
$settings.session.listen_port = 0
$settings.timeouts_seconds.logon = 2
$own = Join-Path $runs 'serve.json'
[IO.File]::WriteAllText($own, ($settings | ConvertTo-Json -Depth 10)) # UTF-8 without a byte order mark
$out = Join-Path $runs 'serve'
$null = Check 'serve' 2 @('serve', '--config', $own, '--scenario', (Join-Path $examples 'new-partial-filled.json'), '--out', $out)
$summary = Get-Content -LiteralPath (Join-Path $out 'summary.json') -Raw | ConvertFrom-Json
if ($summary.termination.reason -ne 'logon_timeout' -or -not (Test-Path -LiteralPath (Join-Path $out 'ready.json'))) {
  Stop-Check "serve: ended with $($summary.termination.reason)"
}
Write-Host 'ok      serve listened, gave up waiting and wrote its results'

$after = @(Get-ChildItem -LiteralPath $copy -Recurse -File)
if ($after.Count -ne $files.Count) { Stop-Check 'a run wrote into the kit' }
Write-Host "ok      the kit still has its $($files.Count) files"
exit 0
