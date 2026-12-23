# Agent7XP - build script (PowerShell). ASCII-only on purpose: PowerShell 5.1
# mis-decodes UTF-8 without BOM.
#
#   .\build\build.ps1                # build dist\Agent7XP.exe
#   .\build\build.ps1 -Clean         # rebuild from scratch
#   .\build\build.ps1 -Test net      # build console test program build\test_net.exe
#
# Toolchain: MinGW-w64 i686 (msvcrt). Override with -GccDir or A7_GCC_DIR.

param(
    [string]$GccDir = $env:A7_GCC_DIR,
    [switch]$Clean,
    [string]$Test = "",
    [switch]$Verbose2
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$Proj = Split-Path -Parent $PSScriptRoot
Set-Location $Proj

if (-not $GccDir) {
    if (Test-Path 'D:\agent7xp-toolchain\mingw32\bin\gcc.exe') {
        $GccDir = 'D:\agent7xp-toolchain\mingw32\bin'
    } else {
        $cmd = Get-Command gcc -ErrorAction SilentlyContinue
        if ($cmd) { $GccDir = Split-Path -Parent $cmd.Source }
    }
}
if (-not $GccDir -or -not (Test-Path (Join-Path $GccDir 'gcc.exe'))) {
    Write-Error "gcc.exe not found. Pass -GccDir or set A7_GCC_DIR."
    exit 1
}

$env:PATH = "$GccDir;$env:PATH"
$GCC = Join-Path $GccDir 'gcc.exe'
$AR  = Join-Path $GccDir 'ar.exe'
$WINDRES = Join-Path $GccDir 'windres.exe'

$ObjDir = Join-Path $Proj 'build\obj'
$MbedObj = Join-Path $ObjDir 'mbedtls'
$SrcObj = Join-Path $ObjDir 'src'
$Dist = Join-Path $Proj 'dist'
foreach ($d in @($ObjDir, $MbedObj, $SrcObj, $Dist)) {
    New-Item -ItemType Directory -Force -Path $d | Out-Null
}

# ---- flags -------------------------------------------------------------
# _WIN32_WINNT=0x0501 makes the compiler reject post-XP API declarations.
$Common = @(
    '-O2', '-std=gnu99', '-m32', '-march=i686', '-mtune=generic',
    '-fno-stack-protector', '-ffunction-sections', '-fdata-sections',
    '-Wall', '-Wextra', '-Wno-unused-parameter', '-Wno-unused-function',
    '-D_WIN32_WINNT=0x0501', '-DWINVER=0x0501', '-DWIN32_LEAN_AND_MEAN',
    '-D_CRT_SECURE_NO_WARNINGS',
    "-I$Proj\src", "-I$Proj\third_party\mbedtls\include"
)

$LinkWin = @(
    '-m32', '-mwindows', '-static', '-s',
    '-Wl,--subsystem,windows',
    '-Wl,--major-subsystem-version,5', '-Wl,--minor-subsystem-version,1',
    '-Wl,--gc-sections'
)
$LinkCon = @('-m32', '-static', '-s', '-Wl,--gc-sections')

$Libs = @(
    '-lws2_32', '-ladvapi32', '-luser32', '-lgdi32', '-lshell32',
    '-lcomctl32', '-lole32', '-luuid', '-liphlpapi', '-lsetupapi',
    '-lshlwapi', '-lversion', '-lwinmm'
)

function Invoke-Native([string]$FilePath, [string[]]$ArgsList, [string]$StdErrLog) {
    $oldEap = $ErrorActionPreference
    $code = 0
    try {
        # Windows PowerShell 5.1 can turn native stderr into a terminating
        # NativeCommandError under EAP=Stop. Only the native exit code decides
        # whether the build failed; diagnostics remain in the per-build log.
        $ErrorActionPreference = 'Continue'
        if ($StdErrLog) {
            & $FilePath @ArgsList 2>>$StdErrLog
        } else {
            & $FilePath @ArgsList
        }
        $code = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $oldEap
    }
    if ($code -ne 0) {
        throw "$([IO.Path]::GetFileName($FilePath)) failed with exit code $code"
    }
}

function Invoke-Gcc([string[]]$ArgsList) {
    if ($Verbose2) { Write-Output ("gcc " + ($ArgsList -join ' ')) }
    Invoke-Native $GCC $ArgsList "$ObjDir\gcc.log"
}

function Compile-File([string]$Src, [string]$Obj) {
    if (-not (Test-Path $Obj) -or (Get-Item $Src).LastWriteTime -gt (Get-Item $Obj).LastWriteTime) {
        Invoke-Gcc (@('-c') + $Common + @($Src, '-o', $Obj))
        return $true
    }
    return $false
}

if ($Clean) {
    Remove-Item (Join-Path $Proj 'build\obj') -Recurse -Force -ErrorAction SilentlyContinue
    foreach ($d in @($ObjDir, $MbedObj, $SrcObj)) { New-Item -ItemType Directory -Force -Path $d | Out-Null }
}

# ---- header dependency tracking -----------------------------------------
# Application headers do not affect the bundled TLS library.
$stampFile = Join-Path $ObjDir '.headers_stamp'
$newest = 0
Get-ChildItem (Join-Path $Proj 'src') -Filter '*.h' -ErrorAction SilentlyContinue | ForEach-Object {
    if ($_.LastWriteTimeUtc.Ticks -gt $newest) { $newest = $_.LastWriteTimeUtc.Ticks }
}
$mbedNewest = 0
Get-ChildItem (Join-Path $Proj 'third_party\mbedtls') -Recurse -Filter '*.h' -ErrorAction SilentlyContinue | ForEach-Object {
    if ($_.LastWriteTimeUtc.Ticks -gt $mbedNewest) { $mbedNewest = $_.LastWriteTimeUtc.Ticks }
}
$stamp = "$newest/$mbedNewest"
$oldStamp = ""
if (Test-Path $stampFile) { $oldStamp = (Get-Content $stampFile -Raw) }
if ($stamp -ne $oldStamp) {
    Get-ChildItem $SrcObj -Filter '*.o' | Remove-Item -Force
    Get-ChildItem $MbedObj -Filter '*.o' | Where-Object {
        $_.LastWriteTimeUtc.Ticks -lt $mbedNewest
    } | Remove-Item -Force
    Set-Content -Path $stampFile -Value $stamp -NoNewline
}

# ---- mbedTLS ------------------------------------------------------------
$sw = [Diagnostics.Stopwatch]::StartNew()
$mbedSrc = Join-Path $Proj 'third_party\mbedtls\library'
# entropy_poll.c is excluded: it uses BCryptGenRandom (Vista+). The symbol
# mbedtls_platform_entropy_poll is provided by src/crypto_rand.c (CryptGenRandom).
$skipMbed = @('entropy_poll.c')
$mbedObjs = @()
$compiled = 0
Get-ChildItem $mbedSrc -Filter '*.c' | Where-Object { $skipMbed -notcontains $_.Name } | ForEach-Object {
    $obj = Join-Path $MbedObj ($_.BaseName + '.o')
    $mbedObjs += $obj
    if (Compile-File $_.FullName $obj) { $script:compiled++ }
}
$libFile = Join-Path $Proj 'build\libmbedtls.a'
if ($compiled -gt 0 -or -not (Test-Path $libFile)) {
    if (Test-Path $libFile) { Remove-Item $libFile -Force }
    Invoke-Native $AR (@('rcs', $libFile) + $mbedObjs) "$ObjDir\ar.log" | Out-Null
}
Write-Output ("mbedtls: compiled {0} files in {1:N1}s" -f $compiled, $sw.Elapsed.TotalSeconds)

# ---- application sources -------------------------------------------------
# Public builds never link the developer's generated provider blob.
$appSrc = @(Get-ChildItem (Join-Path $Proj 'src') -Filter '*.c' |
    Where-Object { $_.Name -ne 'builtin_key.c' })
$appSrc += Get-Item (Join-Path $Proj 'tests\empty_builtin.c')
$appObjs = @()
$compiled = 0
foreach ($f in $appSrc) {
    $obj = Join-Path $SrcObj ($f.BaseName + '.o')
    $appObjs += $obj
    if (Compile-File $f.FullName $obj) { $compiled++ }
}
Write-Output ("sources: compiled {0} of {1}" -f $compiled, $appSrc.Count)

# ---- test build ----------------------------------------------------------
if ($Test) {
    $testSrc = Join-Path $Proj "tests\test_$Test.c"
    if (-not (Test-Path $testSrc)) { Write-Error "missing $testSrc"; exit 1 }
    $out = Join-Path $Proj "build\test_$Test.exe"
    $inc = @("-I$Proj\src", "-I$Proj\third_party\mbedtls\include")
    $testObjs = @($appObjs | Where-Object { $_ -ne (Join-Path $SrcObj 'main.o') })
    Invoke-Gcc (@($LinkCon) + $inc + @($testSrc) + $testObjs + @($libFile) + $Libs + @('-o', $out))
    Write-Output "test built: $out"
    exit 0
}

# ---- resources -----------------------------------------------------------
$rc = Join-Path $Proj 'res\app.rc'
$resObj = Join-Path $ObjDir 'app.res.o'
if (Test-Path $rc) {
    if (-not (Test-Path $resObj) -or (Get-Item $rc).LastWriteTime -gt (Get-Item $resObj).LastWriteTime) {
        Invoke-Native $WINDRES @('-I', "$Proj\src", '-I', "$Proj\res", '--target=pe-i386', "$rc", "$resObj") "$ObjDir\windres.log"
    }
    $appObjs += $resObj
}

# ---- link ----------------------------------------------------------------
$out = Join-Path $Dist 'Agent7XP.exe'
Invoke-Gcc (@($LinkWin) + $appObjs + @($libFile) + $Libs + @('-o', $out))
$size = (Get-Item $out).Length
Write-Output ("DONE: {0} ({1:N0} KB, {2:N1}s)" -f $out, ($size / 1KB), $sw.Elapsed.TotalSeconds)
