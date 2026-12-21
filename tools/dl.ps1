# Докачка файла по HTTP Range (PowerShell/.NET, работает через системный TLS).
# Использование: dl.ps1 -Url <url> -Out <path> [-BudgetSec 480] [-ChunkMB 8]
param(
    [Parameter(Mandatory=$true)][string]$Url,
    [Parameter(Mandatory=$true)][string]$Out,
    [int]$BudgetSec = 480,
    [int]$ChunkMB = 8
)

$ErrorActionPreference = 'Stop'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12 -bor [Net.SecurityProtocolType]::Tls11 -bor [Net.SecurityProtocolType]::Tls
$sw = [Diagnostics.Stopwatch]::StartNew()

# узнаём полный размер
$total = 0
try {
    $req = [Net.HttpWebRequest]::Create($Url)
    $req.Method = 'HEAD'
    $req.Timeout = 60000
    $req.AllowAutoRedirect = $true
    $resp = $req.GetResponse()
    $total = [int64]$resp.ContentLength
    $resp.Close()
} catch {
    Write-Output "HEAD failed: $($_.Exception.Message)"
}

if (Test-Path $Out) { $have = (Get-Item $Out).Length } else { $have = 0 }
if ($total -gt 0 -and $have -ge $total) {
    Write-Output "already complete: $have bytes"
    exit 0
}

$fs = [System.IO.File]::Open($Out, [System.IO.FileMode]::Append, [System.IO.FileAccess]::Write)
try {
    while ($true) {
        if ($sw.Elapsed.TotalSeconds -gt $BudgetSec) {
            Write-Output ("budget reached at {0:N1} MB" -f ($fs.Length / 1MB))
            $fs.Close(); exit 3
        }
        $start = $fs.Length
        $end = $start + ($ChunkMB * 1MB) - 1
        if ($total -gt 0 -and $end -gt $total - 1) { $end = $total - 1 }

        $req = [Net.HttpWebRequest]::Create($Url)
        $req.Method = 'GET'
        $req.Timeout = 120000
        $req.ReadWriteTimeout = 120000
        $req.AllowAutoRedirect = $true
        $req.AddRange([int64]$start, [int64]$end)
        $resp = $req.GetResponse()
        $stream = $resp.GetResponseStream()
        $buf = New-Object byte[] 262144
        $got = 0
        while ($true) {
            if ($sw.Elapsed.TotalSeconds -gt $BudgetSec) { break }
            $n = $stream.Read($buf, 0, $buf.Length)
            if ($n -le 0) { break }
            $fs.Write($buf, 0, $n)
            $got += $n
        }
        $stream.Close(); $resp.Close()
        $pos = $fs.Length
        if ($total -gt 0 -and $pos -ge $total) {
            Write-Output ("done: {0:N1} MB" -f ($pos / 1MB))
            $fs.Close(); exit 0
        }
        if ($got -eq 0) {
            Write-Output "no progress at $pos bytes"
            $fs.Close(); exit 4
        }
        Write-Output ("progress: {0:N1} MB / {1:N1} MB" -f ($pos / 1MB), ($total / 1MB))
    }
} finally {
    if ($fs) { try { $fs.Close() } catch {} }
}
