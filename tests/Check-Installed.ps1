# 只读验收目标程序及配套固件。测试代码不进入量产程序。
param([Parameter(Mandatory=$true)][string]$Target,[Parameter(Mandatory=$true)][string]$Firmware)
$ErrorActionPreference='Stop'
$fx=Join-Path $env:SystemRoot 'Microsoft.NET\Framework\v4.0.30319'
$check=Join-Path ([IO.Path]::GetTempPath()) ('check-classic-'+[Guid]::NewGuid().ToString('N')+'.exe')
try{
    & "$fx\csc.exe" /nologo /codepage:65001 /platform:x86 "/lib:$fx\WPF" /r:System.Xaml.dll /r:WindowsBase.dll /r:PresentationCore.dll /r:PresentationFramework.dll "/out:$check" "$PSScriptRoot\CheckInstalled.cs"
    if($LASTEXITCODE){throw 'Check build failed'}
    & $check (Resolve-Path -LiteralPath $Target).Path (Resolve-Path -LiteralPath $Firmware).Path
    if($LASTEXITCODE){throw 'Installed file check failed'}
}finally{
    if(Test-Path -LiteralPath $check){Remove-Item -LiteralPath $check}
}
