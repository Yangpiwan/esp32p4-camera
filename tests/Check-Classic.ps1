# 串接实际 XAML 与模拟采集接口，只核验本地镜像，不触发设备初始化。
param([Parameter(Mandatory=$true)][string]$Release)
$ErrorActionPreference='Stop'
$releaseRoot=(Resolve-Path -LiteralPath $Release).Path
$outDir=Join-Path $releaseRoot '04_Test'
if(!(Test-Path -LiteralPath (Join-Path $releaseRoot '01_Firmware'))){throw 'Missing firmware for offline checks'}
$null=[IO.Directory]::CreateDirectory($outDir)
$fx=Join-Path $env:SystemRoot 'Microsoft.NET\Framework\v4.0.30319'
$common=@('/nologo','/codepage:65001','/platform:x86','/optimize+','/main:ClassicTest','/define:SC2336_TEST_CONTROLS,STUDIO,BOARD_LAB,CLASSIC_OFFLINE',
  '/r:System.Xaml.dll','/r:WindowsBase.dll','/r:PresentationCore.dll','/r:PresentationFramework.dll',"/lib:$fx\WPF",
  '/r:System.Drawing.dll','/r:System.Windows.Forms.dll','/r:System.Web.Extensions.dll','/resource:Studio.xaml,Studio.xaml','/resource:Properties.xaml,Properties.xaml')
$program=Join-Path $outDir ('Offline-'+[Guid]::NewGuid().ToString('N')+'.exe')
Push-Location -LiteralPath (Join-Path $PSScriptRoot '../pc_tools/Studio')
try{
    & "$fx\csc.exe" @common "/out:$program" *.cs ..\Native*.cs ..\IQ\CameraControls.cs ..\J15\*.cs ..\..\tests\ClassicTest.cs
    if($LASTEXITCODE){throw 'Offline UI build failed'}
    & $program $outDir |Tee-Object -FilePath "$outDir/controls.txt"
    if($LASTEXITCODE){throw 'UI check failed'}
}finally{
    Pop-Location
    if(Test-Path -LiteralPath $program){Remove-Item -LiteralPath $program}
}
