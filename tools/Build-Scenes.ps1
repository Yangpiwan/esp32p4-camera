# 本试验只编译和核对口内标准 50 Hz，保留以往批量编译脚本的调用入口。
param([string]$Python = 'python')
$ErrorActionPreference='Stop'
$source=Split-Path -Parent $PSScriptRoot
$stage=Join-Path $source 'build/scene-checks'
Push-Location -LiteralPath $source
try {
    & "$PSScriptRoot/Build-Flash-Camera.ps1" -BuildOnly -Scene dental
    if ($LASTEXITCODE) {throw '口内标准编译失败'}
    & $Python -B tools/archive_scene.py dental $stage
    if ($LASTEXITCODE) {throw '口内标准核验失败'}
    Write-Output "口内标准核验完成，结果保存在 $stage"
} finally { Pop-Location }
