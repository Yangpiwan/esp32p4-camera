"""只枚举 Serial/JTAG 接口并按完整序列号筛选，不打开串口。"""
import sys
from serial.tools import list_ports

expected = sys.argv[1].upper()
ports = [p.device for p in list_ports.comports()
         if p.vid == 0x303A and p.pid == 0x1001
         and (p.serial_number or "").upper() == expected]
for port in ports:
    print(port)
