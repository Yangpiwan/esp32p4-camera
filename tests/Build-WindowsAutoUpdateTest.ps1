# 只编译 KS 自动更新通知监听工具。依赖现有 DirectShow 枚举和 PnP 识别代码，不使用 WinUSB。
[CmdletBinding()]
param([Parameter(Mandatory=$true)][Alias('OutputDirectory')][string]$Output)
$ErrorActionPreference = 'Stop'
$null = [IO.Directory]::CreateDirectory($Output)
$exe = Join-Path (Resolve-Path -LiteralPath $Output).Path 'WindowsAutoUpdateTest.exe'
$csc = Join-Path $env:SystemRoot 'Microsoft.NET\Framework\v4.0.30319\csc.exe'
Push-Location -LiteralPath (Join-Path $PSScriptRoot '..\pc_tools')
try {
    & $csc /nologo /optimize+ /codepage:65001 /platform:x86 /target:exe /main:WindowsAutoUpdateTest /r:System.Drawing.dll /r:System.Windows.Forms.dll "/out:$exe" NativeUvcCore.cs NativeDeviceDiagnostics.cs NativeFrameSampler.cs ..\tests\WindowsAutoUpdateTest.cs
    if ($LASTEXITCODE -ne 0) { throw 'KS event listener build failed.' }
} finally { Pop-Location }
Get-FileHash -LiteralPath $exe -Algorithm SHA256 | Format-List
