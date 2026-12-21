param([string]$Zig="zig")
# 从本目录源码编译 Windows 原生库，Zig 0.13.0 自带交叉编译工具链。
$ErrorActionPreference="Stop"
Push-Location $PSScriptRoot
try {
    foreach($pair in @("x64:x86_64","x86:x86")){
        $arch,$cpu=$pair.Split(':')
        $dll="02_Dll/$arch"
        $lib="04_Lib/$arch"
        New-Item -ItemType Directory -Force -Path $dll,$lib | Out-Null
        & $Zig cc -std=c++17 -DSC2336_BUILD -fno-exceptions -fno-rtti -Wall -Wextra -I03_Include -target "$cpu-windows-gnu" -O2 -s -shared src/core.cpp src/uvc.cpp src/demo.cpp src/win_transport.cpp -lole32 -loleaut32 -lc -o "$dll/SC2336_Camera.dll"
        if ($LASTEXITCODE) {throw "build failed $arch"}
        Move-Item -LiteralPath "$dll/core.lib" -Destination "$lib/SC2336_Camera.lib" -Force
    }
} finally { Pop-Location }
