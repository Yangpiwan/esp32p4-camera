"""在 RV32 模拟器运行 USB 事件和相机编码策略，绝不访问实板。"""
# 先按当前工程编译控制逻辑，再向通知端点注入成功和失败结果，确认重试不会重复消费同一次事件。
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).parent))
from run_offline import execute,dest
execute("vc_status", ["-Icomponents/espressif__usb_device_uvc/tusb", "components/espressif__usb_device_uvc/tests/test_vc_status.c"])
