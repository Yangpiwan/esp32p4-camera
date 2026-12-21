# 仅编译，不访问摄像头。链接 XU 的纯 KS 封装，不链接 DirectShow 图表和 WinUSB。
[CmdletBinding()]
param([Parameter(Mandatory=$true)][string]$Output)
$ErrorActionPreference='Stop'
$null=[IO.Directory]::CreateDirectory($Output)
$exe=Join-Path (Resolve-Path -LiteralPath $Output).Path 'MediaFoundationUvcTest.exe'
$csc=Join-Path $env:SystemRoot 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
& $csc /nologo /target:exe /platform:x64 /optimize+ /codepage:65001 /r:System.Web.Extensions.dll "/out:$exe" (Join-Path $PSScriptRoot 'MediaFoundationUvcTest.cs') (Join-Path $PSScriptRoot '..\sdk\uvc\Sc2336Xu.cs')
if($LASTEXITCODE){throw 'Media Foundation UVC test build failed'}
Get-FileHash -LiteralPath $exe | Format-List
