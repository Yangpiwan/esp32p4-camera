# 仅做离线配置或编译。两种操作都不访问开发板。
param([switch]$BuildOnly, [ValidateSet('dental')][string]$Scene='dental', [ValidateSet(50,60)][int]$Frequency=50, [switch]$ConfigureOnly)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$source = $root
$build = Join-Path $source 'build'
if ($BuildOnly.IsPresent -eq $ConfigureOnly.IsPresent) { throw '请单独指定 -BuildOnly 或 -ConfigureOnly。' }
$previousEncoding = $null
$previousInput = $null
try {
    # Ninja 生成的批处理含 UTF-8 中文目录。只在本次编译切换终端编码，退出时还原。
    if ($source -match '[^ -~]') {
        $previousEncoding = [Console]::OutputEncoding
        $previousInput = [Console]::InputEncoding
        [Console]::InputEncoding = [System.Text.UTF8Encoding]::new($false)
        [Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
    }
    # 优先使用已经激活的 5.5.3；否则从 ESP-IDF 安装器读取本机配置。
    $sdk = $env:IDF_PATH
    $python = if ($env:IDF_PYTHON_ENV_PATH) { Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts/python.exe' }
    if (!$sdk -or !$python -or !(Test-Path -LiteralPath $python)) {
        $eim = Join-Path ($env:SystemDrive + '\') 'Espressif/tools/eim_idf.json'
        if (!(Test-Path -LiteralPath $eim)) { throw '请先在 VS Code 配置 ESP-IDF 5.5.3，再打开 ESP-IDF 终端。' }
        $install = @((Get-Content -LiteralPath $eim -Raw -Encoding UTF8 | ConvertFrom-Json).idfInstalled | Where-Object { $_.name -eq 'v5.5.3' })
        if ($install.Count -ne 1) { throw 'ESP-IDF 5.5.3 安装不唯一或缺失。' }
        $sdk = $install[0].path
        $python = $install[0].python
        $inheritedPath = $env:Path
        foreach ($line in @(& $install[0].activationScript -e 6>&1)) {
            if ([string]$line -match '^([A-Z_][A-Z0-9_]*)=(.*)$') {
                if ($Matches[1] -eq 'PATH') { $env:Path = $Matches[2] + ';' + $inheritedPath }
                elseif ($Matches[1] -in @('IDF_PATH','IDF_TOOLS_PATH','IDF_PYTHON_ENV_PATH',
                          'IDF_COMPONENT_LOCAL_STORAGE_URL','ESP_ROM_ELF_DIR','OPENOCD_SCRIPTS',
                          'IDF_CCACHE_ENABLE','ESP_IDF_VERSION','IDF_VERSION')) {
                    [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], 'Process')
                }
            }
        }
    }
    $env:PYTHONUTF8 = '1'
    $idf = Join-Path $sdk 'tools/idf.py'
    $version = (& $python $idf --version) -join ' '
    if ($LASTEXITCODE -or $version -notmatch '^ESP-IDF v5\.5\.3$') { throw "需要 ESP-IDF 5.5.3，当前：$version" }
    if (!(Get-Command git.exe -ErrorAction SilentlyContinue)) { throw 'Git 未进入 PATH。' }
    if ($ConfigureOnly) {
        # 让乐鑫工具生成真实的头文件和编译参数。保留现有工频、功能开关及编译产物。
        & $python $idf -C $source -B $build -D IDF_TARGET=esp32p4 -D CMAKE_EXPORT_COMPILE_COMMANDS=ON reconfigure
        if ($LASTEXITCODE) { exit $LASTEXITCODE }
        foreach ($file in 'config/sdkconfig.h','compile_commands.json') {
            if (!(Test-Path -LiteralPath (Join-Path $build $file) -PathType Leaf)) { throw "缺少编译配置文件 $file" }
        }
        Write-Host 'ESP32-P4 配置已生成。若编辑器仍显示旧诊断，执行 Developer: Reload Window。'
    } else {
        & $python $idf -C $source -B $build -D IDF_TARGET=esp32p4 -D "SC2336_SCENE=$Scene" -D "SC2336_HZ=$Frequency" build
    }
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
    exit 0
} catch { Write-Host $_.Exception.Message; exit 1 }
finally {
    if ($null -ne $previousInput) { [Console]::InputEncoding = $previousInput }
    if ($null -ne $previousEncoding) { [Console]::OutputEncoding = $previousEncoding }
}
