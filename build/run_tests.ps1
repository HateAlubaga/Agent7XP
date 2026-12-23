# Agent7XP - reproducible LOCAL test run (offline, no external providers).
# ASCII-only on purpose (PowerShell 5.1 mis-decodes UTF-8 scripts without BOM).
#
#   .\build\run_tests.ps1              # build+run local tests, then XP import gate
#   .\build\run_tests.ps1 -SkipBuild   # reuse already built tests
#   .\build\run_tests.ps1 -ManualTls   # additionally compile tests\test_tls_smoke.c
#
# Tests run against build\Agent7XP.exe sources and a 127.0.0.1-only mock server.
# They do NOT prove Windows XP runtime compatibility; see docs/TECHDEBT_AUDIT.md.

param(
    [switch]$SkipBuild,
    [switch]$ManualTls,
    [int]$TimeoutSec = 240
)

$ErrorActionPreference = 'Stop'
$Proj = Split-Path -Parent $PSScriptRoot
Set-Location $Proj
$Build = Join-Path $Proj 'build'
$GccDir = $env:A7_GCC_DIR
if (-not $GccDir) {
    if (Test-Path 'D:\agent7xp-toolchain\mingw32\bin\gcc.exe') { $GccDir = 'D:\agent7xp-toolchain\mingw32\bin' }
    else {
        $c = Get-Command gcc -ErrorAction SilentlyContinue
        if ($c) { $GccDir = Split-Path -Parent $c.Source }
    }
}
if (-not $GccDir -or -not (Test-Path (Join-Path $GccDir 'gcc.exe'))) { Write-Error 'gcc.exe not found'; exit 2 }
$GCC = Join-Path $GccDir 'gcc.exe'
$env:PATH = "$GccDir;$env:PATH"

$script:Results = @()
function Add-Result([string]$Name, [bool]$Ok, [string]$Detail) {
    $script:Results += [pscustomobject]@{ Name = $Name; Ok = $Ok; Detail = $Detail }
    if ($Ok) { Write-Output ("[PASS] {0} {1}" -f $Name, $Detail) }
    else     { Write-Output ("[FAIL] {0} {1}" -f $Name, $Detail) }
}

function Start-Mock {
    $py = Get-Command python -ErrorAction SilentlyContinue
    if (-not $py) { $py = Get-Command py -ErrorAction SilentlyContinue }
    if (-not $py) { throw 'python not found (needed only for tools/mock_server.py)' }
    $out = Join-Path $Build 'mock_server.log'
    $p = Start-Process -FilePath $py.Source -ArgumentList @('tools\mock_server.py', '8123') `
        -WorkingDirectory $Proj -WindowStyle Hidden -PassThru `
        -RedirectStandardOutput $out -RedirectStandardError (Join-Path $Build 'mock_server.err.log')
    for ($i = 0; $i -lt 50; $i++) {
        Start-Sleep -Milliseconds 200
        try {
            $c = New-Object System.Net.Sockets.TcpClient
            $c.Connect('127.0.0.1', 8123)
            $c.Close()
            return $p
        } catch { }
    }
    try { if (-not $p.HasExited) { $p.Kill() } } catch { }
    throw 'mock server did not start on 127.0.0.1:8123'
}

function Invoke-Test([string]$Name, [string]$Exe) {
    $stdout = Join-Path $Build "test_$Name.log"
    $stderr = Join-Path $Build "test_$Name.err.log"
    Remove-Item $stdout, $stderr -ErrorAction SilentlyContinue
    # System.Diagnostics.Process gives a reliable ExitCode; Start-Process -PassThru
    # returned an empty ExitCode in Windows PowerShell 5.1 on this host.
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Exe
    $psi.WorkingDirectory = $Build
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.StandardOutputEncoding = [Text.Encoding]::UTF8
    $psi.StandardErrorEncoding = [Text.Encoding]::UTF8
    $p = [System.Diagnostics.Process]::Start($psi)
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $errTask = $p.StandardError.ReadToEndAsync()
    $exited = $p.WaitForExit($TimeoutSec * 1000)
    if (-not $exited) {
        try { $p.Kill() } catch { }
        try { $outTask.Wait(3000) | Out-Null; $errTask.Wait(3000) | Out-Null } catch { }
        Set-Content -LiteralPath $stdout -Value ($outTask.Result) -Encoding UTF8 -ErrorAction SilentlyContinue
        Add-Result $Name $false ("TIMEOUT after $TimeoutSec s")
        return
    }
    $p.WaitForExit()
    $code = $p.ExitCode
    $text = $outTask.Result
    $errtext = $errTask.Result
    Set-Content -LiteralPath $stdout -Value $text -Encoding UTF8 -ErrorAction SilentlyContinue
    Set-Content -LiteralPath $stderr -Value $errtext -Encoding UTF8 -ErrorAction SilentlyContinue
    $failLines = 0
    if ($text) { $failLines = ([regex]::Matches($text, '(?m)^\s*(FAIL\b|\[FAIL\])')).Count }
    $ok = ($code -eq 0) -and ($failLines -eq 0)
    $detail = "exit=$code, fail-lines=$failLines"
    if (-not $ok -and $errtext) { $detail += ', see test_' + $Name + '.err.log' }
    Add-Result $Name $ok $detail
}

function Build-Test([string]$Name) {
    $log = Join-Path $Build "build_test_$Name.log"
    & (Join-Path $PSScriptRoot 'build.ps1') -Test $Name *> $log
    if (-not (Test-Path (Join-Path $Build "test_$Name.exe"))) {
        throw ("build of test_{0} failed, see {1}" -f $Name, $log)
    }
}

$mock = $null
try {
    if (-not $SkipBuild) {
        Write-Output 'Building production target for XP import check...'
        & (Join-Path $PSScriptRoot 'build.ps1')
        if ($LASTEXITCODE -ne 0) { throw 'initial build failed' }
    }
    $mock = Start-Mock
    Write-Output ("mock server pid {0} on 127.0.0.1:8123" -f $mock.Id)

    $tests = @(
        @{ Name = 'cfg';        Exe = 'test_cfg.exe' },
        @{ Name = 'json';       Exe = 'test_json.exe' },
        @{ Name = 'tools_fs';   Exe = 'test_tools_fs.exe' },
        @{ Name = 'tools_sys';  Exe = 'test_tools_sys.exe' },
        @{ Name = 'tools_net';  Exe = 'test_tools_net.exe' },
        @{ Name = 'net';        Exe = 'test_net.exe' },
        @{ Name = 'ui_smoke';   Exe = 'test_ui_smoke.exe' },
        @{ Name = 'agent_net';  Exe = 'test_agent_net.exe' }
    )

    if (-not $SkipBuild) {
        foreach ($t in $tests) {
            try { Build-Test $t.Name }
            catch { Add-Result ("build:" + $t.Name) $false $_.Exception.Message; continue }
        }
        # crypto_rand needs A7_CRYPTO_RAND_TEST; compile its own object with the define.
        try {
            $objDir = Join-Path $Build 'obj_crypto_rand'
            New-Item -ItemType Directory -Force -Path $objDir | Out-Null
            $common = @('-O1', '-g', '-std=gnu99', '-m32', '-march=i686', '-mtune=generic',
                '-Wall', '-Wextra', '-Wno-unused-parameter', '-Wno-unused-function',
                '-D_WIN32_WINNT=0x0501', '-DWINVER=0x0501', '-DWIN32_LEAN_AND_MEAN',
                '-D_CRT_SECURE_NO_WARNINGS', '-DA7_CRYPTO_RAND_TEST=1',
                "-I$Proj\src", "-I$Proj\third_party\mbedtls\include")
            $ErrorActionPreference = 'Continue'
            $code = 0
            & $GCC -c @common (Join-Path $Proj 'src\crypto_rand.c') -o (Join-Path $objDir 'crypto_rand.o') 2>&1 | ForEach-Object { $_.ToString() }
            $code = $LASTEXITCODE
            if ($code -eq 0) {
                & $GCC -c @common (Join-Path $Proj 'src\util.c') -o (Join-Path $objDir 'util.o') 2>&1 | ForEach-Object { $_.ToString() }
                $code = $LASTEXITCODE
            }
            if ($code -eq 0) {
                & $GCC -c @common (Join-Path $Proj 'tests\test_crypto_rand.c') -o (Join-Path $objDir 'test_crypto_rand.o') 2>&1 | ForEach-Object { $_.ToString() }
                $code = $LASTEXITCODE
            }
            $ErrorActionPreference = 'Stop'
            if ($code -ne 0) { throw 'compile failed' }
            $ErrorActionPreference = 'Continue'
            & $GCC -m32 -static (Join-Path $objDir 'crypto_rand.o') (Join-Path $objDir 'util.o') `
                (Join-Path $objDir 'test_crypto_rand.o') (Join-Path $Build 'libmbedtls.a') `
                -lws2_32 -ladvapi32 -luser32 -o (Join-Path $Build 'test_crypto_rand.exe') 2>&1 | ForEach-Object { $_.ToString() }
            $code = $LASTEXITCODE
            $ErrorActionPreference = 'Stop'
            if ($code -ne 0) { throw 'link failed' }
            $tests += @{ Name = 'crypto_rand'; Exe = 'test_crypto_rand.exe' }
        } catch { Add-Result 'build:crypto_rand' $false $_.Exception.Message }
    } else {
        $tests += @{ Name = 'crypto_rand'; Exe = 'test_crypto_rand.exe' }
    }

    foreach ($t in $tests) {
        $exe = Join-Path $Build $t.Exe
        if (-not (Test-Path $exe)) { Add-Result $t.Name $false 'exe missing (build failed)'; continue }
        Invoke-Test $t.Name $exe
    }

    if ($ManualTls) {
        try {
            Build-Test 'tls_smoke'
            Add-Result 'build:tls_smoke' $true 'compiled (manual only; not executed offline)'
        } catch { Add-Result 'build:tls_smoke' $false $_.Exception.Message }
    }

    # Static XP gate on the release EXE.
    $exePath = Join-Path $Proj 'dist\Agent7XP.exe'
    if (Test-Path $exePath) {
        $ErrorActionPreference = 'Continue'
        $gateOut = & (Join-Path $Proj 'tools\check_xp_imports.ps1') -ExePath $exePath 2>&1
        $gateCode = $LASTEXITCODE
        $ErrorActionPreference = 'Stop'
        $gateOut | ForEach-Object { Write-Output ("    " + $_.ToString()) }
        Add-Result 'xp_import_gate' ($gateCode -eq 0) ("exit=$gateCode")
    } else {
        Add-Result 'xp_import_gate' $false 'dist\Agent7XP.exe missing'
    }
}
finally {
    if ($mock -and -not $mock.HasExited) {
        try { $mock.Kill() } catch { }
        Write-Output 'mock server stopped'
    }
    # Test runs must not leave key material or stray backups in build\.
    foreach ($f in @('agent7xp.keys', 'agent7xp.keys.rollback-backup', 'agent7xp.keys.tmp')) {
        $p = Join-Path $Build $f
        if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Force -ErrorAction SilentlyContinue }
    }
}

$bad = @($script:Results | Where-Object { -not $_.Ok })
Write-Output ''
Write-Output ("SUMMARY: {0} checks, {1} failed" -f $script:Results.Count, $bad.Count)
if ($bad.Count -gt 0) {
    $bad | ForEach-Object { Write-Output ("  FAILED: {0} - {1}" -f $_.Name, $_.Detail) }
    exit 1
}
Write-Output 'LOCAL TESTS PASSED (offline; not an XP runtime test)'
exit 0
