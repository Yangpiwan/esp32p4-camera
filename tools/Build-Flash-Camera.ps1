# 单口版只提供离线编译。原板的分区和引导器不能直接沿用。
param([switch]$BuildOnly, [ValidateSet('dental')][string]$Scene='dental', [ValidateSet(50,60)][int]$Frequency=50)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$source = $root
$build = Join-Path $source 'build'
if (!$BuildOnly) { throw '此工程仅允许 -BuildOnly。请先完成迁移评审。' }
try {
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
    & $python $idf -C $source -B $build -D IDF_TARGET=esp32p4 -D "SC2336_SCENE=$Scene" -D "SC2336_HZ=$Frequency" build
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
    exit 0
} catch { Write-Host $_.Exception.Message; exit 1 }
