"""原生 C 接口的 ctypes 封装。只加载本包匹配架构的库或开发者指定的绝对路径。"""
from ctypes import (CDLL, CFUNCTYPE, POINTER as P, Structure, byref,
                    c_int32 as I, c_uint32 as U, c_uint8, c_uint16, c_void_p as H,
                    c_char_p, sizeof)
from pathlib import Path
import platform
import sys

BRIGHTNESS, CONTRAST, HUE, SATURATION, SHARPNESS, GAMMA, WB, BACKLIGHT, GAIN, EXPOSURE, ZOOM, PAN, TILT, ROLL, FREQUENCY, LOW_LIGHT = range(16)


class Range(Structure):
    _fields_ = [(s, I) for s in ('minimum','maximum','step','default','supports_auto')]


# 调用者须在 Close 前持有 Transfer 和 user 的引用，回调内捕获异常并返回负数。
Transfer = CFUNCTYPE(I, H, c_uint8, c_uint8, c_uint16, c_uint16, P(c_uint8), c_uint16, U)


def default_library():
    root = Path(__file__).resolve().parents[2]
    if sys.platform == "win32":
        return root / "02_Dll" / ("x64" if sizeof(H)==8 else "x86") / "SC2336_Camera.dll"
    if sys.platform == "linux":
        return root / "09_跨平台" / "Linux" / platform.machine() / "libSC2336_Camera.so"
    raise OSError("Build a shared library for your OS and pass its absolute path")


class API:
    def __init__(self, path=None):
        path = Path(path) if path else default_library()
        if not path.is_absolute():
            raise ValueError("absolute path required")
        self.lib = CDLL(str(path))

        def bind(name, result, *params):
            entry = getattr(self.lib, "Camera_" + name)
            entry.argtypes = list(params)
            entry.restype = result
            setattr(self, name, entry)

        bind("Version", U)
        bind("ErrorText", c_char_p, I)
        bind("LastNativeError", I, H)
        bind("Open", I, c_char_p, P(H))
        bind("AttachDirectShow", I, H, P(H))
        bind("OpenUvc", I, Transfer, H, c_uint8, P(H))
        bind("OpenDemo", I, P(H))
        bind("IsDemo", I, H)
        bind("Close", I, H)
        bind("GetRange", I, H, I, P(Range))
        bind("Get", I, H, I, P(I), P(I))
        bind("Set", I, H, I, I)
        bind("SetAuto", I, H, I, I)
        bind("SetColorEnabled", I, H, I)
        bind("GetLastSaturation", I, H, P(I))
        bind("GetRGB", I, H, P(I), P(I), P(I))
        bind("SetRGB", I, H, I, I, I)
        bind("GetTemperature", I, H, P(I), P(I))
        bind("GetVoltage", I, H, P(I), P(I))
        bind("GetCurrent", I, H, P(I), P(I))
        bind("GetPersistence", I, H, P(U))
        bind("GetNotificationCounts", I, H, P(I), P(I))
        bind("ResetPage", I, H, I)
        bind("RestoreDefaults", I, H)
        bind("ToSlider", I, H, I, I, P(I))
        bind("FromSlider", I, H, I, I, P(I))
        if self.Version() >> 16 != 1:
            raise RuntimeError("ABI mismatch")

    def check(self, rc):
        if rc:
            raise RuntimeError(rc, self.ErrorText(rc).decode('ascii'))

    def read(self, h, control):
        value, auto = I(), I()
        self.check(self.Get(h, control, byref(value), byref(auto)))
        return value.value, bool(auto.value)
