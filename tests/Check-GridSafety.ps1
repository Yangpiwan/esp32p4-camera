# 只编译显示算法和合成测试。每次运行在 tests 下新建独立结果目录。
param([switch]$LineSweep)
$ErrorActionPreference = 'Stop'
$folder = Join-Path $PSScriptRoot ('grid-safety-' + [Guid]::NewGuid().ToString('N'))
$null = New-Item -Path $folder -ItemType Directory
$fx = Join-Path $env:SystemRoot 'Microsoft.NET\Framework\v4.0.30319'
$source = Join-Path $PSScriptRoot '..\pc_tools\Studio\GridPreview.cs'
$exe = Join-Path $folder 'GridSafety.exe'
Write-Output "Synthetic grid test $folder"
& "$fx\csc.exe" /nologo /codepage:65001 /platform:x86 /optimize+ "/lib:$fx\WPF" /r:WindowsBase.dll /r:PresentationCore.dll /r:System.Xaml.dll "/out:$exe" $source "$PSScriptRoot\GridSafety.cs"
if ($LASTEXITCODE) { throw 'Grid safety test build failed' }
$options = @()
if ($LineSweep) { $options += '--line-sweep' }
& $exe @options | Tee-Object -FilePath "$folder\summary.txt"
if ($LASTEXITCODE) { throw 'Grid safety checks failed' }

