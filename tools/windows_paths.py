"""让 Windows 工具链通过相对路径访问本工程里的库，始终使用原始库文件。"""
import os
from pathlib import Path
import subprocess
import sys


def relative_paths(text):
    """参数中的路径由 CMake 用正斜杠生成。先处理构建目录，再处理源码目录。"""
    for folder in (Path.cwd(), Path(__file__).resolve().parents[1]):
        text = text.replace(folder.as_posix() + '/', Path(os.path.relpath(folder)).as_posix() + '/')
    return text


def prepare_ldgen():
    """ldgen 从构建根目录运行。保持库的顺序和重复项，避免改动实际的链接关系。"""
    manifest = Path('ldgen_libraries')
    original = manifest.read_text(encoding='utf-8')
    updated = relative_paths(original)
    if updated != original:
        manifest.write_text(updated, encoding='utf-8', newline='\n')


def run_compiler(command):
    """原样运行 GCC，只在成功后统一 .d 依赖文件的编码，源码和目标文件保持原样。"""
    status = subprocess.call(command)
    if status or '-MF' not in command:
        return status
    depfile = Path(command[command.index('-MF') + 1])
    data = depfile.read_bytes()
    try:
        data.decode('utf-8')
    except UnicodeDecodeError:
        depfile.write_bytes(data.decode('mbcs').encode('utf-8'))
    return 0


def link(command):
    """为 GCC 单独生成响应文件，保留 Ninja 原件，失败时原样返回链接器退出码。"""
    args = []
    for arg in command:
        if arg.startswith('@'):
            rsp = Path(arg[1:])
            local = rsp.with_suffix('.local.rsp')
            local.write_text(relative_paths(rsp.read_text(encoding='utf-8')), encoding='utf-8')
            args.append('@' + str(local))
        else:
            args.append(relative_paths(arg))
    return subprocess.call(args)


if __name__ == '__main__':
    if sys.argv[1:] == ['ldgen']:
        prepare_ldgen()
    elif sys.argv[1:2] == ['compile'] and len(sys.argv) > 2:
        sys.exit(run_compiler(sys.argv[2:]))
    elif sys.argv[1:2] == ['link'] and len(sys.argv) > 2:
        sys.exit(link(sys.argv[2:]))
    else:
        sys.exit('Expected ldgen, compile <command> or link <command>')
