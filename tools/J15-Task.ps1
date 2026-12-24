# VS Code 任务共用入口。编译电脑端工具后只执行所选操作，默认离线检查。
param([ValidateSet('check','status','update')][string]$Mode='check')
$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath (Split-Path -Parent $PSScriptRoot)
$compiler = Join-Path $env:WINDIR 'Microsoft.NET\Framework\v4.0.30319\csc.exe'
if (!(Test-Path -LiteralPath $compiler)) { throw '缺少 .NET Framework 4.x 的 C# 编译器。' }
$toolDir = New-Item -ItemType Directory -Path '.\build\j15_pc' -Force
$exe = Join-Path $toolDir.FullName 'J15Task.exe'
# 与工程原有升级工具共用协议和 USB 实现。编译失败就停止，避免误用旧工具。
& $compiler /nologo /platform:x86 /codepage:65001 /define:BOARD_LAB /main:VscodeTask "/out:$exe" .\pc_tools\J15\Updater.cs .\pc_tools\J15\WindowsLink.cs .\pc_tools\J15\VscodeTask.cs
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& $exe $Mode '.\build\function_ev_sc2336.bin'
exit $LASTEXITCODE

