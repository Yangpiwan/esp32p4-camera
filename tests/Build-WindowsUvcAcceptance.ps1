# 仅编译，不运行。本工具使用系统 DirectShow 和原工程的压缩帧回调，不链接 J15。
[CmdletBinding()]
param([Parameter(Mandatory=$true)][Alias('OutputDirectory')][string]$Output)
$ErrorActionPreference = 'Stop'
$null = [IO.Directory]::CreateDirectory($Output)
$exe = Join-Path (Resolve-Path -LiteralPath $Output).Path 'WindowsUvcAcceptance.exe'
$csc = Join-Path $env:SystemRoot 'Microsoft.NET\Framework\v4.0.30319\csc.exe'
Push-Location -LiteralPath (Join-Path $PSScriptRoot '..\pc_tools')
try {
    & $csc /nologo /optimize+ /codepage:65001 /platform:x86 /target:exe /main:WindowsUvcAcceptance '/define:SC2336_TEST_CONTROLS,STUDIO' /r:System.Drawing.dll /r:System.Windows.Forms.dll "/out:$exe" NativeUvcCore.cs NativeDeviceDiagnostics.cs NativeFrameSampler.cs IQ\CameraControls.cs ..\tests\WindowsUvcAcceptance.cs
    if ($LASTEXITCODE -ne 0) { throw 'Windows UVC acceptance build failed.' }
} finally { Pop-Location }
Get-FileHash -LiteralPath $exe -Algorithm SHA256 | Format-List
