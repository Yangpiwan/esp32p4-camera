# 只编译。SDK 为纯托管类库，宿主决定位数。可选验收程序按工程惯例使用 x86。
[CmdletBinding()]
param([string]$Output=(Join-Path $PSScriptRoot 'bin'),[switch]$WithTests)
$ErrorActionPreference='Stop'
$null=[IO.Directory]::CreateDirectory($Output)
$outDir=(Resolve-Path -LiteralPath $Output).Path
$dll=Join-Path $outDir 'SC2336.Uvc.dll'
$exe=Join-Path $outDir 'UvcSdkTest.exe'
$std=Join-Path $outDir 'StandardControlsTest.exe'
$live=Join-Path $outDir 'LiveControlsTest.exe'
$offline=Join-Path $outDir 'LiveControlsOffline.exe'
$pageTest=Join-Path $outDir 'PageControlsOffline.exe'
$tempTest=Join-Path $outDir 'UvcTemperatureOffline.exe'
$csc=Join-Path $env:SystemRoot 'Microsoft.NET\Framework\v4.0.30319\csc.exe'
$xuSource=Join-Path $PSScriptRoot 'Sc2336Xu.cs'
$standardSource=Join-Path $PSScriptRoot 'StandardControls.cs'
$liveSource=Join-Path $PSScriptRoot 'LiveControls.cs'
$pageSource=Join-Path $PSScriptRoot 'PageControls.cs'
& $csc /nologo /codepage:65001 /optimize+ /target:library /platform:anycpu /r:System.Windows.Forms.dll "/out:$dll" $xuSource $standardSource $liveSource $pageSource
if($LASTEXITCODE){throw 'SC2336.Uvc library build failed'}
Get-FileHash -LiteralPath $dll | Format-List
if($WithTests){
    Push-Location -LiteralPath (Join-Path $PSScriptRoot '..\..\pc_tools')
    try {
        & $csc /nologo /codepage:65001 /optimize+ /platform:x86 /target:exe /main:UvcSdkTest /define:SC2336_TEST_CONTROLS /r:System.Drawing.dll /r:System.Windows.Forms.dll "/r:$dll" "/out:$exe" NativeUvcCore.cs NativeDeviceDiagnostics.cs NativeFrameSampler.cs IQ\CameraControls.cs ..\tests\UvcSdkTest.cs
        if($LASTEXITCODE){throw 'UvcSdkTest build failed'}
        & $csc /nologo /codepage:65001 /optimize+ /platform:x86 /target:exe /main:StandardControlsTest /r:System.Drawing.dll /r:System.Windows.Forms.dll "/r:$dll" "/out:$std" NativeUvcCore.cs NativeDeviceDiagnostics.cs NativeFrameSampler.cs ..\tests\StandardControlsTest.cs
        if($LASTEXITCODE){throw 'StandardControlsTest build failed'}
        # 实机程序引用交付 DLL。离线程序使用同源内存模拟接口，不链接任何设备枚举代码。
        & $csc /nologo /codepage:65001 /optimize+ /platform:x86 /target:exe /main:LiveControlsTest '/define:SC2336_TEST_CONTROLS,STUDIO' /r:System.Drawing.dll /r:System.Windows.Forms.dll "/r:$dll" "/out:$live" NativeUvcCore.cs NativeDeviceDiagnostics.cs NativeFrameSampler.cs ..\tests\LiveControlsTest.cs
        if($LASTEXITCODE){throw 'LiveControlsTest build failed'}
        & $csc /nologo /codepage:65001 /optimize+ /platform:x86 /target:exe /main:LiveControlsTest /define:LIVE_SIM /r:System.Drawing.dll /r:System.Windows.Forms.dll "/out:$offline" $xuSource $standardSource $liveSource $pageSource ..\tests\LiveControlsTest.cs
        if($LASTEXITCODE){throw 'LiveControlsOffline build failed'}
        & $csc /nologo /codepage:65001 /optimize+ /platform:x86 /target:exe /main:PageControlsTest "/out:$pageTest" $xuSource $standardSource $pageSource ..\tests\PageControlsTest.cs
        if($LASTEXITCODE){throw 'PageControlsOffline build failed'}
        & $csc /nologo /codepage:65001 /optimize+ /platform:x86 /target:exe /main:UvcTemperatureTest "/r:$dll" "/out:$tempTest" ..\tests\UvcTemperatureTest.cs
        if($LASTEXITCODE){throw 'UvcTemperatureOffline build failed'}
    } finally {Pop-Location}
    Get-FileHash -LiteralPath $exe | Format-List
    Get-FileHash -LiteralPath $std | Format-List
    Get-FileHash -LiteralPath $live | Format-List
    Get-FileHash -LiteralPath $offline | Format-List
    Get-FileHash -LiteralPath $pageTest | Format-List
    Get-FileHash -LiteralPath $tempTest | Format-List
}
