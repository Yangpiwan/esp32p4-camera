param([string]$Zig="zig")
# 仅生成回调控制层。正式发布应用前使用目标 Xcode / NDK 重新编译链接、验证权限和设备。
$ErrorActionPreference="Stop"
Push-Location $PSScriptRoot
try {
    foreach($pair in @("macOS:arm64:aarch64-macos","macOS:x86_64:x86_64-macos","Android:arm64-v8a:aarch64-linux-android","Android:x86_64:x86_64-linux-android")){
        $system,$abi,$triple=$pair.Split(':')
        $folder="09_跨平台/$system/$abi"
        $work=Join-Path ([System.IO.Path]::GetTempPath()) ([Guid]::NewGuid().ToString())
        New-Item -ItemType Directory -Force -Path $folder,$work | Out-Null
        $flags=@()
        if($system -eq "Android"){$flags=@("-ffreestanding","-DSC2336_BARE_HEADERS")}
        $objects=@()
        foreach($file in "core","uvc","demo"){
            $obj="$work/$file.o"
            & $Zig cc -target $triple -std=c++17 -O2 -g0 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -fPIC -fvisibility=hidden -DSC2336_USB_ONLY @flags -I03_Include -c "src/$file.cpp" -o $obj
            if($LASTEXITCODE){throw "compile $triple $file"}
            $objects+=$obj
        }
        & $Zig ar rcs "$folder/libSC2336_Camera.a" @objects
        if($LASTEXITCODE){throw "archive $triple"}
        foreach($obj in $objects){Remove-Item -LiteralPath $obj}
        Remove-Item -LiteralPath $work
        Write-Output "OK $triple"
    }
} finally { Pop-Location }
