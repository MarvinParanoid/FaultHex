# Reports the toolchain a configured Windows build directory uses. The runner
# image is updated under an unchanged name, so its name does not say which
# Visual Studio, toolset or SDK a run had.
#
# Reads and prints only; it changes neither the environment nor the build.
# The summary is an annotation, so it is readable from outside (the logs need
# a signed-in user).
param([Parameter(Mandatory)][string]$BuildDir)

function Known($value) { if ($value) { "$value".Trim() } else { 'unknown' } }

$cache = @{}
foreach ($entry in Get-Content -LiteralPath (Join-Path $BuildDir 'CMakeCache.txt')) {
  if ($entry -match '^(CMAKE_CXX_COMPILER|CMAKE_GENERATOR|CMAKE_BUILD_TYPE):[^=]*=(.*)$') {
    $cache[$Matches[1]] = $Matches[2]
  }
}
$info = @{}
foreach ($entry in Get-Content -LiteralPath (Join-Path $BuildDir 'BUILD-INFO.txt.in')) {
  if ($entry -match '^([a-z0-9_]+): (.*)$') { $info[$Matches[1]] = $Matches[2] }
}

# The Visual Studio that owns the compiler CMake resolved.
$compiler = "$($cache['CMAKE_CXX_COMPILER'])".Replace('/', '\')
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -all -prerelease -products * -format json | ConvertFrom-Json |
  Where-Object { $compiler.StartsWith("$($_.installationPath)\", [StringComparison]::OrdinalIgnoreCase) } |
  Select-Object -First 1

$report = [ordered]@{
  'runner image'       = "$(Known $env:ImageOS) $(Known $env:ImageVersion)"
  'OS'                 = [Environment]::OSVersion.VersionString
  'Visual Studio'      = "$(Known $vs.displayName) $(Known $vs.catalog.productDisplayVersion)"
  'in BUILD-INFO'      = Known $info['visual_studio']
  'VCToolsVersion'     = Known $env:VCToolsVersion
  'MSVC toolset'       = Known $info['msvc_toolset_version']
  'cl.exe'             = Known $info['compiler_version']
  'Windows SDK'        = Known $info['windows_sdk_version']
  'CMake'              = Known $info['cmake_version']
  'generator'          = Known $cache['CMAKE_GENERATOR']
  'architecture'       = Known $info['target_arch']
  'configuration'      = Known $cache['CMAKE_BUILD_TYPE']
  'C runtime'          = Known $info['crt_linkage']
}
$report.GetEnumerator() | ForEach-Object { '{0,-16} {1}' -f $_.Key, $_.Value }
$summary = ($report.GetEnumerator() | ForEach-Object { "$($_.Key): $($_.Value)" }) -join ' | '
"::notice title=toolchain, $(Split-Path -Leaf $BuildDir)::$summary"
exit 0
