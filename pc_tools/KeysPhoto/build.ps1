# @file  build.ps1
# @brief 使用本机 .NET Framework 4.x 编译命令行诊断接收器，不启动设备版程序。
# 【新人导读】BOARD_LAB 让正式程序链接 WindowsLink。指定 -Test 后另编一份无 WinUSB 的测试程序。
# OfflineTests.Main 使用模拟设备和合成 JPEG。离线校验结果与 AMCAP 实机拍照结果分开记录。
param([switch]$Test)
$ErrorActionPreference = 'Stop'
$csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework\v4.0.30319\csc.exe'
if (-not (Test-Path -LiteralPath $csc)) { throw '缺少 .NET Framework 4.x 的 csc.exe' }
$common = @('/nologo', '/optimize+', '/warn:4', '/warnaserror+', '/r:System.Drawing.dll',
            "$PSScriptRoot\KeysPhoto.cs", "$PSScriptRoot\PhotoArchive.cs", "$PSScriptRoot\PhotoProtocol.cs")
$exe = Join-Path $PSScriptRoot 'SC2336_KeysPhoto.exe'
& $csc /target:exe "/out:$exe" /define:BOARD_LAB @common "$PSScriptRoot\PhotoUsb.cs" "$PSScriptRoot\..\J15\WindowsLink.cs"
if ($LASTEXITCODE -ne 0) { throw '接收器编译失败' }
Write-Output $exe
# 测试只清理本次生成的临时程序。正式 EXE 保留在脚本目录，失败时看抛出的阶段和退出码。
if ($Test) {
    $offline = Join-Path ([IO.Path]::GetTempPath()) ("SC2336_Test_" + [guid]::NewGuid().ToString('N') + ".exe")
    try {
        & $csc /target:exe "/out:$offline" @common "$PSScriptRoot\OfflineTests.cs"
        if ($LASTEXITCODE -ne 0) { throw '离线测试编译失败' }
        & $offline
        if ($LASTEXITCODE -ne 0) { throw '离线测试失败' }
    } finally {
        if (Test-Path -LiteralPath $offline) { Remove-Item -LiteralPath $offline -Force }
    }
}
