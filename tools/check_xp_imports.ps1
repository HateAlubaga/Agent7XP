# Agent7XP: reject imports that prevent Windows XP SP2 startup.
# ASCII-only for Windows PowerShell 5.1 compatibility.
param(
    [Parameter(Mandatory=$true)][string]$ExePath,
    [string]$ObjDump = ""
)

$ErrorActionPreference = 'Continue'
$failures = @()
function Add-Failure([string]$Text) { $script:failures += $Text }

$resolved = Resolve-Path -LiteralPath $ExePath -ErrorAction SilentlyContinue
if (-not $resolved) { Write-Error "EXE not found: $ExePath"; exit 2 }
$exe = $resolved.Path

if (-not $ObjDump) {
    $default = 'D:\agent7xp-toolchain\mingw32\bin\objdump.exe'
    if (Test-Path -LiteralPath $default) {
        $ObjDump = $default
    } else {
        $cmd = Get-Command objdump.exe -ErrorAction SilentlyContinue
        if ($cmd) { $ObjDump = $cmd.Source }
    }
}
if (-not $ObjDump -or -not (Test-Path -LiteralPath $ObjDump)) {
    Write-Error 'objdump.exe not found. Pass -ObjDump.'
    exit 2
}

$formatOutput = & $ObjDump -f $exe
if ($LASTEXITCODE -ne 0) { Add-Failure "objdump -f failed ($LASTEXITCODE)" }
$formatText = $formatOutput -join "`n"
if ($formatText -notmatch 'file format\s+pei-i386') {
    Add-Failure 'Expected 32-bit PE format pei-i386.'
}

$headerOutput = & $ObjDump -p $exe
if ($LASTEXITCODE -ne 0) { Add-Failure "objdump -p failed ($LASTEXITCODE)" }
$headerText = $headerOutput -join "`n"
$ErrorActionPreference = 'Stop'

$major = -1
$minor = -1
if ($headerText -match '(?m)^MajorSubsystemVersion\s+(\d+)\s*$') { $major = [int]$Matches[1] }
if ($headerText -match '(?m)^MinorSubsystemVersion\s+(\d+)\s*$') { $minor = [int]$Matches[1] }
if ($major -lt 0 -or $minor -lt 0) {
    Add-Failure 'Subsystem version was not found.'
} elseif ($major -lt 5 -or ($major -eq 5 -and $minor -lt 1)) {
    Add-Failure "Subsystem must be 5.1 or newer for this release; got $major.$minor."
}

$subsystem = -1
if ($headerText -match '(?m)^Subsystem\s+([0-9A-Fa-f]+)\s+') {
    $subsystem = [Convert]::ToInt32($Matches[1], 16)
}
if ($subsystem -ne 2 -and $subsystem -ne 3) {
    Add-Failure "Expected Windows GUI (2) or console (3) subsystem; got $subsystem."
}

# Direct imports are allowed only from DLLs present in a normal XP SP2 install.
$allowedDlls = @(
    'ADVAPI32.dll','COMCTL32.dll','COMDLG32.dll','DNSAPI.dll','GDI32.dll',
    'IMM32.dll','IPHLPAPI.dll','KERNEL32.dll','msvcrt.dll','NEWDEV.dll',
    'NTDLL.dll','OLE32.dll','OLEAUT32.dll','PSAPI.dll','RPCRT4.dll',
    'SETUPAPI.dll','SFC.dll','SHELL32.dll','SHLWAPI.dll','USER32.dll',
    'VERSION.dll','WINMM.dll','WS2_32.dll'
)
$dllMatches = [regex]::Matches($headerText, '(?m)^\s*DLL Name:\s*(\S+)\s*$')
$dlls = @()
foreach ($m in $dllMatches) {
    $dll = $m.Groups[1].Value
    $dlls += $dll
    if ($allowedDlls -notcontains $dll) {
        Add-Failure "Unexpected direct DLL dependency: $dll"
    }
}
if ($dlls.Count -eq 0) { Add-Failure 'No DLL imports found; inspect objdump output.' }

# Secure-CRT and Win32 APIs absent from the XP SP2 system runtime.
$badApiNames = @(
    '_?v?snprintf_s','_?v?snwprintf_s','_?gmtime32_s','_?localtime32_s',
    'GetTickCount64','FlsAlloc','FlsFree','FlsGetValue','FlsSetValue',
    'InitializeCriticalSectionEx','InitializeSRWLock.*','AcquireSRWLock.*','ReleaseSRWLock.*',
    'GetFileInformationByHandleEx','SetFileInformationByHandle','CreateFile2',
    'GetDpiForWindow','SetProcessDPIAware','PathCch.*','BCrypt.*',
    'GetFinalPathNameByHandle[AW]','GetProductInfo','GetLogicalProcessorInformationEx',
    'GetSystemTimePreciseAsFileTime','GetOverlappedResultEx','SetThreadStackGuarantee',
    'GetThreadId','GetProcessIdOfThread'
)
$badApiPattern = '(?m)^\s*[0-9A-Fa-f]+\s+<none>\s+\d+\s+(?:' + ($badApiNames -join '|') + ')\s*$'
$badMatches = [regex]::Matches($headerText, $badApiPattern)
foreach ($m in $badMatches) {
    $name = ($m.Value -split '\s+')[-1]
    Add-Failure "XP-incompatible import: $name"
}

Write-Output "EXE: $exe"
Write-Output "Subsystem: $major.$minor, type: $subsystem"
Write-Output ("DLLs: " + ($dlls -join ', '))
if ($failures.Count -gt 0) {
    foreach ($failure in $failures) { Write-Output "FAIL: $failure" }
    Write-Output ("XP import gate: FAILED ({0})" -f $failures.Count)
    exit 1
}
Write-Output 'XP import gate: PASS (static checks only; not an XP runtime test).'
exit 0
