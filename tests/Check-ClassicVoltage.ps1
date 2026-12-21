# 仅运行合成电压和真实窗口资源。不启动正式软件，不访问 USB，不覆写设备。
param([string]$Output)
$ErrorActionPreference='Stop'
if (!$Output) { $Output=Join-Path ([IO.Path]::GetTempPath()) ('SC2336-ClassicVoltage-'+[Guid]::NewGuid().ToString('N')) }
$Output=[IO.Path]::GetFullPath($Output)
$null=[IO.Directory]::CreateDirectory($Output)
$fx=Join-Path $env:SystemRoot 'Microsoft.NET\Framework\v4.0.30319'
$common=@('/nologo','/codepage:65001','/platform:x86','/optimize+','/main:Desk',
  '/r:System.Xaml.dll','/r:WindowsBase.dll','/r:PresentationCore.dll','/r:PresentationFramework.dll',"/lib:$fx\WPF")
$sources=@('pc_tools\J15\Updater.cs','pc_tools\Studio\Voltage.cs','pc_tools\Studio\VoltageRun.cs','pc_tools\Studio\Power.cs','tests\ClassicVoltageTest.cs')
$program=Join-Path $Output ('ClassicVoltageTest-'+[Guid]::NewGuid().ToString('N')+'.exe')
Push-Location -LiteralPath (Split-Path -Parent $PSScriptRoot)
try {
    & "$fx\csc.exe" @common "/out:$program" @sources
    if($LASTEXITCODE){throw 'ClassicVoltageTest build failed'}
    & "$program" $Output | Tee-Object -FilePath "$Output\sim-check.txt"
    if($LASTEXITCODE){throw 'ClassicVoltageTest failed'}
    Write-Output "PASS SIMULATED $Output"
} finally {
    Pop-Location
    if(Test-Path -LiteralPath $program){Remove-Item -LiteralPath $program}
}
