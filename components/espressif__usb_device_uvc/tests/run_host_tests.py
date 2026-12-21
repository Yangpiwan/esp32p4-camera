"""运行同一份生产C策略；可通过--cc选择TinyCC/GCC等本机C编译器。"""
import argparse
from pathlib import Path
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--cc', required=True)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    output = root / 'tests' / 'stream_clock_test.exe'
    build = subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', '-I', str(root),
                            str(root / 'tests' / 'test_stream_clock.c'),
                            str(root / 'uvc_stream_clock.c'), '-o', str(output)])
    if build.returncode:
        print('FAIL: production stream clock did not compile', file=sys.stderr)
        return build.returncode
    try:
        return subprocess.call([str(output)])
    finally:
        output.unlink(missing_ok=True)


if __name__ == '__main__':
    sys.exit(main())
