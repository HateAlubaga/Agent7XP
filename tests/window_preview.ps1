# Render only a disposable copy of Agent7XP, never the desktop.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System;
using System.Runtime.InteropServices;
public class A7Preview {
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h,IntPtr dc,uint flags);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h,out System.Drawing.Rectangle rect);
}
'@ -ReferencedAssemblies System.Drawing
$root = Split-Path -Parent $PSScriptRoot
$folder = New-Item -ItemType Directory -Path (Join-Path $env:TEMP ([guid]::NewGuid().ToString()))
$exe = Join-Path $folder.FullName 'Agent7XP.exe'
Copy-Item (Join-Path $root 'dist\Agent7XP.exe') $exe
$app = Start-Process $exe -WorkingDirectory $folder.FullName -PassThru
try {
    if (!$app.WaitForInputIdle(12000)) { throw 'UI did not start' }
    $app.Refresh()
    $hwnd = $app.MainWindowHandle
    $rect = New-Object Drawing.Rectangle
    if (![A7Preview]::GetWindowRect($hwnd,[ref]$rect)) { throw 'No window' }
    $img = New-Object Drawing.Bitmap ($rect.Width-$rect.X),($rect.Height-$rect.Y)
    $graphics = [Drawing.Graphics]::FromImage($img)
    $dc = $graphics.GetHdc()
    try { if (![A7Preview]::PrintWindow($hwnd,$dc,0)) { throw 'PrintWindow failed' } }
    finally { $graphics.ReleaseHdc($dc); $graphics.Dispose() }
    $img.Save((Join-Path $root 'dist\window.png'),[Drawing.Imaging.ImageFormat]::Png)
    $img.Dispose()
} finally {
    if (!$app.HasExited) { $app.CloseMainWindow() | Out-Null }
    if ($app.WaitForExit(5000)) { Remove-Item -LiteralPath $folder.FullName -Recurse -Force }
}
