@echo off
rem 编译旧版 Studio。只生成本地程序，当前 UVC 预览和拍照无需运行它。
setlocal
cd /d "%~dp0"
set "FX=%SystemRoot%\Microsoft.NET\Framework\v4.0.30319"
set "REF=/r:System.Xaml.dll /r:WindowsBase.dll /r:PresentationCore.dll /r:PresentationFramework.dll /r:System.Drawing.dll /r:System.Windows.Forms.dll /r:System.Web.Extensions.dll"
set "BUILD=/nologo /codepage:65001 /platform:x86 /optimize+ /resource:Studio.xaml,Studio.xaml /resource:Properties.xaml,Properties.xaml"
set "SRC=*.cs ..\Native*.cs ..\IQ\CameraControls.cs ..\J15\*.cs"
if not exist bin mkdir bin
"%FX%\csc.exe" %BUILD% /target:winexe /main:Desk /lib:"%FX%\WPF" %REF% /define:SC2336_TEST_CONTROLS,STUDIO,BOARD_LAB /out:bin\Classic.exe %SRC%
exit /b %ERRORLEVEL%
