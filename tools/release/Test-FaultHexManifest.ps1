<#
.SYNOPSIS
  Checks that a Windows executable embeds an application manifest with activeCodePage UTF-8.

.DESCRIPTION
  Windows PowerShell 5.1 and PowerShell 7, no Visual Studio needed: the PE resource directory is parsed here,
  statically; the executable is never started. Windows loads the process manifest from resource type
  RT_MANIFEST (24), id 1. The check passes only when exactly that resource exists, parses as XML, and its
  application/windowsSettings element carries activeCodePage (namespace
  http://schemas.microsoft.com/SMI/2019/WindowsSettings) with the value UTF-8. A byte search for the string is
  not enough: a manifest in another resource id, or a stale .manifest file next to the executable, is not what
  Windows applies.

  Every read of the image is bounds-checked, so a truncated or otherwise damaged file ends with a diagnostic
  that names the structure and the offset, never with an unhandled exception.

  With -Mt, the manifest is also extracted with mt.exe (Windows SDK) and the two copies must be equal.

  Exit:
    0  RT_MANIFEST #1 is present and has exactly one activeCodePage UTF-8 (and equals the mt.exe copy).
    1  the executable or its manifest is wrong: not a PE image, truncated or malformed PE structure,
       no RT_MANIFEST #1, malformed manifest XML, activeCodePage missing or not UTF-8, or the mt.exe copy
       differs. The last output line starts with FAIL.
    2  the check itself could not be carried out: the file cannot be read, -Out cannot be written, mt.exe is
       missing or fails, or an unexpected error inside this script. The last output line starts with ERROR.

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File Test-FaultHexManifest.ps1 -Exe kit\bin\faulthex.exe -Out manifest.xml
.EXAMPLE
  Test-FaultHexManifest.ps1 -Exe kit\bin\faulthex.exe -Mt "C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\mt.exe"
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$Exe,
  [string]$Out,
  [string]$Mt
)
$ErrorActionPreference = 'Stop'
$MaxResourceEntries = 4096
$MaxManifestBytes = 1MB

$MaxSections = 96
$script:StopCode = 0
$script:StopMessage = $null

# Output written inside a pipeline (Get-Entries | Where-Object) would be consumed by that pipeline, so the verdict
# travels up as an exception and is printed once, at the top level.
function Stop-Check([int]$code, [string]$message) {
  $script:StopCode = $code
  $script:StopMessage = $message
  throw 'Test-FaultHexManifest verdict'
}
function Exit-Check([int]$code, [string]$message) {
  if ($code -eq 1) { Write-Output "FAIL $message" } else { Write-Output "ERROR $message" }
  exit $code
}

function Read-SafeXml([string]$text) {
  $settings = New-Object Xml.XmlReaderSettings
  $settings.DtdProcessing = [Xml.DtdProcessing]::Prohibit
  $settings.XmlResolver = $null
  $reader = [Xml.XmlReader]::Create((New-Object IO.StringReader $text), $settings)
  try {
    $document = New-Object Xml.XmlDocument
    $document.XmlResolver = $null
    $document.Load($reader)
    $document
  } finally { $reader.Close() }
}

try {
  try {
    $ExePath = (Resolve-Path -LiteralPath $Exe).ProviderPath
    if (-not (Test-Path -LiteralPath $ExePath -PathType Leaf)) { throw 'it is not a file' }
    $bytes = [IO.File]::ReadAllBytes($ExePath)
  } catch { Stop-Check 2 "cannot read ${Exe}: $($_.Exception.Message)" }

  function Assert-Range([long]$at, [long]$count, [string]$what) {
    if ($at -lt 0 -or $count -lt 0 -or $at + $count -gt $bytes.Length) {
      Stop-Check 1 ("$Exe is truncated or malformed: {0} at file offset 0x{1:X} needs {2} bytes, the file has {3}" -f $what, $at, $count, $bytes.Length)
    }
  }
  function U16([long]$at, [string]$what) { Assert-Range $at 2 $what; [BitConverter]::ToUInt16($bytes, [int]$at) }
  function U32([long]$at, [string]$what) { Assert-Range $at 4 $what; [BitConverter]::ToUInt32($bytes, [int]$at) }

  if ($bytes.Length -lt 0x40 -or [BitConverter]::ToUInt16($bytes, 0) -ne 0x5A4D) { Stop-Check 1 "$Exe is not a PE image (no MZ header)" }
  $pe = [long](U32 0x3C 'e_lfanew')
  Assert-Range $pe 24 'PE signature and file header'
  if ((U32 $pe 'PE signature') -ne 0x00004550) { Stop-Check 1 "$Exe is not a PE image (no PE signature)" }
  $sectionCount = [long](U16 ($pe + 6) 'NumberOfSections')
  $optionalSize = [long](U16 ($pe + 20) 'SizeOfOptionalHeader')
  $optional = $pe + 24
  Assert-Range $optional $optionalSize 'optional header'
  $magic = U16 $optional 'optional header magic'
  switch ($magic) {
    0x20B { $directoryCountAt = $optional + 108; $directories = $optional + 112 }
    0x10B { $directoryCountAt = $optional + 92; $directories = $optional + 96 }
    default { Stop-Check 1 ("$Exe has an unknown optional header magic 0x{0:X}" -f $magic) }
  }
  if ($directories + 3 * 8 -gt $optional + $optionalSize) { Stop-Check 1 "$Exe has an optional header too short to hold the resource directory entry" }
  $directoryCount = U32 $directoryCountAt 'NumberOfRvaAndSizes'
  if ($directoryCount -lt 3) { Stop-Check 1 "$Exe declares $directoryCount data directories, so no resource directory and no manifest" }
  $resourceRva = U32 ($directories + 2 * 8) 'resource data directory'
  if ($resourceRva -eq 0) { Stop-Check 1 "$Exe has no resource directory, so no manifest" }

  $sections = $optional + $optionalSize
  if ($sectionCount -eq 0) { Stop-Check 1 "$Exe has no sections" }
  if ($sectionCount -gt $MaxSections) { Stop-Check 1 "$Exe declares $sectionCount sections; the Windows loader accepts at most $MaxSections" }
  Assert-Range $sections (40 * $sectionCount) 'section table'
  function Get-FileOffset([long]$rva, [string]$what) {
    for ($i = 0; $i -lt $sectionCount; $i++) {
      $s = $sections + 40 * $i
      $va = [long](U32 ($s + 12) 'section VirtualAddress')
      $size = [long][Math]::Max((U32 ($s + 8) 'section VirtualSize'), (U32 ($s + 16) 'section SizeOfRawData'))
      if ($rva -ge $va -and $rva -lt $va + $size) {
        $at = $rva - $va + [long](U32 ($s + 20) 'section PointerToRawData')
        Assert-Range $at 1 $what
        return $at
      }
    }
    Stop-Check 1 ("{0} of ${Exe}: RVA 0x{1:X} is outside every section" -f $what, $rva)
  }
  $root = Get-FileOffset $resourceRva 'resource directory'

  function Get-Entries([long]$directory, [string]$what) {
    Assert-Range $directory 16 $what
    $count = [long](U16 ($directory + 12) "$what named-entry count") + [long](U16 ($directory + 14) "$what id-entry count")
    if ($count -gt $MaxResourceEntries) { Stop-Check 1 "$what of $Exe declares $count entries, more than ${MaxResourceEntries}: malformed" }
    Assert-Range ($directory + 16) (8 * $count) "$what entries"
    for ($i = 0; $i -lt $count; $i++) {
      $e = $directory + 16 + 8 * $i
      $name = U32 $e "$what entry name"
      $target = U32 ($e + 4) "$what entry target"
      [pscustomobject]@{
        IsNamed = [bool]($name -band 0x80000000)
        Id      = [int]($name -band 0xFFFF)
        IsDir   = [bool]($target -band 0x80000000)
        Offset  = [long]($target -band 0x7FFFFFFF)
      }
    }
  }

  $manifestType = @(Get-Entries $root 'resource root directory' | Where-Object { -not $_.IsNamed -and $_.Id -eq 24 -and $_.IsDir })
  if ($manifestType.Count -eq 0) { Stop-Check 1 "$Exe has no RT_MANIFEST resource" }
  $ids = @(Get-Entries ($root + $manifestType[0].Offset) 'RT_MANIFEST directory')
  $idList = ($ids | ForEach-Object { if ($_.IsNamed) { 'named' } else { $_.Id } }) -join ','
  $one = @($ids | Where-Object { -not $_.IsNamed -and $_.Id -eq 1 -and $_.IsDir })
  if ($one.Count -eq 0) { Stop-Check 1 "$Exe has RT_MANIFEST ids [$idList] but not 1, which Windows applies to a process" }
  $languages = @(Get-Entries ($root + $one[0].Offset) 'RT_MANIFEST #1 directory')
  if ($languages.Count -ne 1 -or $languages[0].IsDir) { Stop-Check 1 "$Exe has $($languages.Count) language entries for RT_MANIFEST #1, expected 1" }
  $data = $root + $languages[0].Offset
  Assert-Range $data 16 'RT_MANIFEST #1 data entry'
  $xmlRva = [long](U32 $data 'RT_MANIFEST #1 data RVA')
  $xmlSize = [long](U32 ($data + 4) 'RT_MANIFEST #1 data size')
  if ($xmlSize -eq 0 -or $xmlSize -gt $MaxManifestBytes) { Stop-Check 1 "RT_MANIFEST #1 of $Exe declares $xmlSize bytes: malformed" }
  $xmlAt = Get-FileOffset $xmlRva 'RT_MANIFEST #1 data'
  Assert-Range $xmlAt $xmlSize 'RT_MANIFEST #1 data'
  $xmlBytes = New-Object byte[] $xmlSize
  [Array]::Copy($bytes, [int]$xmlAt, $xmlBytes, 0, [int]$xmlSize)
  $text = [Text.Encoding]::UTF8.GetString($xmlBytes).TrimStart([char]0xFEFF).TrimEnd([char]0)

  if ($Out) {
    try { [IO.File]::WriteAllBytes($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out), $xmlBytes) }
    catch { Stop-Check 2 "cannot write ${Out}: $($_.Exception.Message)" }
  }

  try { $xml = Read-SafeXml $text } catch { Stop-Check 1 "RT_MANIFEST #1 of $Exe is not well-formed XML: $($_.Exception.Message)" }
  $ns = New-Object Xml.XmlNamespaceManager $xml.NameTable
  $ns.AddNamespace('a1', 'urn:schemas-microsoft-com:asm.v1')
  $ns.AddNamespace('a3', 'urn:schemas-microsoft-com:asm.v3')
  $ns.AddNamespace('ws', 'http://schemas.microsoft.com/SMI/2019/WindowsSettings')
  $nodes = @($xml.SelectNodes('/a1:assembly/a3:application/a3:windowsSettings/ws:activeCodePage', $ns))
  $values = ($nodes | ForEach-Object { $_.InnerText.Trim() }) -join ','

  Write-Output "RT_MANIFEST ids: [$idList]; #1 is $xmlSize bytes"
  if ($nodes.Count -ne 1 -or $values -ne 'UTF-8') {
    Stop-Check 1 "RT_MANIFEST #1 of $Exe has activeCodePage [$values], expected exactly one UTF-8"
  }

  # mt.exe rewrites quotes and empty elements, so both copies are compared after normalising those.
  function Get-Normalized([xml]$document) {
    foreach ($element in $document.SelectNodes('//*')) { $element.IsEmpty = $false }
    $document.DocumentElement.OuterXml
  }
  if ($Mt) {
    if (-not (Test-Path -LiteralPath $Mt -PathType Leaf)) { Stop-Check 2 "mt.exe not found at $Mt" }
    $temp = [IO.Path]::Combine([IO.Path]::GetTempPath(), "fh-manifest-$PID-$([guid]::NewGuid().ToString('N')).xml")
    try {
      # Windows PowerShell 5.1 turns native stderr into a terminating error under 'Stop'.
      $ErrorActionPreference = 'Continue'
      $mtOutput = & $Mt -nologo "-inputresource:$ExePath;#1" "-out:$temp" 2>&1 | Out-String
      $mtExit = $LASTEXITCODE
      $ErrorActionPreference = 'Stop'
      if ($mtExit -ne 0) { Stop-Check 2 "mt.exe exited $mtExit on ${Exe}: $($mtOutput.Trim())" }
      try { $mtXml = Read-SafeXml ([IO.File]::ReadAllText($temp).TrimStart([char]0xFEFF).TrimEnd([char]0)) }
      catch { Stop-Check 2 "cannot read the manifest mt.exe extracted: $($_.Exception.Message)" }
    } finally { if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp } }
    if ((Get-Normalized $mtXml) -ne (Get-Normalized $xml)) { Stop-Check 1 "the manifest mt.exe extracts from $Exe differs from RT_MANIFEST #1" }
    Write-Output 'mt.exe copy: equal'
  }
  $sha = (Get-FileHash -LiteralPath $ExePath -Algorithm SHA256).Hash.ToLowerInvariant()
  Write-Output "PASS activeCodePage UTF-8 in $Exe (sha256 $sha)"
  exit 0
} catch {
  if ($script:StopCode -ne 0) { Exit-Check $script:StopCode $script:StopMessage }
  Exit-Check 2 "internal error of the manifest check: $($_.Exception.Message)"
}
