# 离线自检仅在 tests 下建独立目录，产物用合成帧，不访问采集设备。
$ErrorActionPreference = 'Stop'
$source = Join-Path (Split-Path -Parent $PSScriptRoot) 'pc_tools\Studio\MjpegRecorder.cs'
$suite = Join-Path $PSScriptRoot 'MjpegRecorderTest.cs'
$folder = Join-Path $PSScriptRoot ('recorder-' + [Guid]::NewGuid().ToString('N'))
$null = New-Item -Path $folder -ItemType Directory
$exe = Join-Path $folder 'MjpegRecorderTest.exe'
$csc = Join-Path $env:SystemRoot 'Microsoft.NET\Framework\v4.0.30319\csc.exe'
& $csc /nologo /codepage:65001 /platform:x86 /optimize+ /r:System.Drawing.dll "/out:$exe" $source $suite
if ($LASTEXITCODE) { throw 'Recorder check failed to compile' }
& $exe $folder
if ($LASTEXITCODE) { throw 'Recorder check failed' }
Write-Output "Synthetic fixture directory $folder"
