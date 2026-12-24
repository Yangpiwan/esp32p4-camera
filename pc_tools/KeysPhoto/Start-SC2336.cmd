@echo off
rem 旧版助手联合启动脚本。1.9.11 日常使用请直接打开原版 AMCAP。
rem 加 --check 仅检查历史交付目录中的程序路径，不启动窗口或验证拍照。
setlocal
set "SC2336_HOME=%~dp0"
set "SC2336_DRY="
if /I "%~1"=="--check" set "SC2336_DRY=yes"
rem 后续命令按历史目录层级定位程序。控制接口忙或程序缺失时请检查终端提示。
powershell.exe -NoLogo -NoProfile -NonInteractive -Command ^
  "$ErrorActionPreference='Stop'; $homeDir=$env:SC2336_HOME; $a=Get-Item -LiteralPath (Join-Path $homeDir 'SC2336_Assist.exe');" ^
  "$path=Join-Path $homeDir '..\..\..\camera test\amcap v3.0.9.exe'; $am=Get-Process -Name 'amcap*' -ErrorAction SilentlyContinue; $helper=Get-Process -Name 'SC2336_Assist' -ErrorAction SilentlyContinue;" ^
  "if($env:SC2336_DRY){$a.FullName; (Get-Item -LiteralPath $path).FullName; exit 0};" ^
  "if(Get-Process -Name 'SC2336_KeysPhoto','SC2336_KeysCheck','J15UvcProof' -ErrorAction SilentlyContinue){Write-Host 'Close KeysPhoto, KeysCheck or J15UvcProof first.'; exit 2};" ^
  "if((-not $am) -and (Test-Path -LiteralPath $path)){ $p=Get-Item -LiteralPath $path; Start-Process -FilePath $p.FullName -WorkingDirectory $p.DirectoryName -WindowStyle Normal };" ^
  "if(-not $helper){ Start-Process -FilePath $a.FullName -WorkingDirectory $a.DirectoryName -WindowStyle Normal };" ^
  "if((-not $am) -and (-not (Test-Path -LiteralPath $path))){Write-Host 'Please open your original AMCAP and enable Preview.'; exit 3};exit 0"
if errorlevel 1 (
  if not defined SC2336_DRY pause
  exit /b 1
)
exit /b 0
