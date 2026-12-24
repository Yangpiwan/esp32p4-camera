# @file  Build-Assist.ps1
# @brief 使用本机 .NET Framework 4.x 编译历史取景助手，不启动设备版程序。
# 【新人导读】BOARD_LAB 让正式程序链接 WindowsLink。指定 -Test 后另编一份无 WinUSB 的测试程序。
# AssistTests.Main 在内存中核对窗口显示。离线校验结果与 AMCAP 实机拍照结果分开记录。
param([switch]$Test)
$ErrorActionPreference='Stop'
$csc=Join-Path $env:WINDIR 'Microsoft.NET\Framework\v4.0.30319\csc.exe'
$common=@('/nologo','/optimize+','/warn:4','/warnaserror+','/r:System.Drawing.dll','/r:System.Windows.Forms.dll',
 "$PSScriptRoot\PhotoArchive.cs","$PSScriptRoot\PhotoProtocol.cs","$PSScriptRoot\AssistModel.cs","$PSScriptRoot\AssistWindow.cs")
$exe=Join-Path $PSScriptRoot 'SC2336_Assist.exe'
& $csc /target:winexe /define:BOARD_LAB "/out:$exe" @common "$PSScriptRoot\PhotoUsb.cs" "$PSScriptRoot\..\J15\WindowsLink.cs"
if($LASTEXITCODE -ne 0){throw '助手编译失败'}
Write-Output $exe
# 测试只清理本次生成的临时程序。正式 EXE 保留在脚本目录，失败时看抛出的阶段和退出码。
if($Test){
    $testExe=Join-Path $PSScriptRoot ('AssistCheck_'+[guid]::NewGuid().ToString('N')+'.exe')
    try {
        & $csc /target:exe /main:AssistTests "/out:$testExe" @common "$PSScriptRoot\AssistTests.cs" "$PSScriptRoot\KeysPhoto.cs" "$PSScriptRoot\OfflineTests.cs"
        if($LASTEXITCODE -ne 0){throw '离线用例编译失败'}
        & $testExe
        if($LASTEXITCODE -ne 0){throw '离线校验失败'}
    } finally {if(Test-Path -LiteralPath $testExe){Remove-Item -LiteralPath $testExe -Force}}
}
