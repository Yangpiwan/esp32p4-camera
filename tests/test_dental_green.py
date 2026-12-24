"""检查 220D 双绿平衡的边界及通道归属。离线校验配置，实拍另用 grid_metrics.py。"""
import hashlib
import json
import math
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT/"tools"))
import scenes


def check():
    """用同一份官方表生成口内标准与未作双绿调整的对照。核对每个色温的全部节点。"""
    data = scenes.SRC.read_bytes()
    assert hashlib.sha256(data).hexdigest() == scenes.SHA
    active = (ROOT/"cfg/sc2336_dental_standard.json").read_bytes()
    assert active == scenes.render(data, "dental")
    current = json.loads(active)["SC2336"]["acc"]
    control = json.loads(scenes.render(data, "detail"))["SC2336"]["acc"]
    # 去掉两张绿色表后，红蓝增益、色彩矩阵、饱和度等均须不变。
    key_gr, key_gb = "calibrations_gr_tbl", "calibrations_gb_tbl"
    total = changed = 0
    for new, ref in zip(current["lsc"]["table"], control["lsc"]["table"], strict=True):
        gr, gb = new.pop(key_gr), new.pop(key_gb)
        gr0, gb0 = ref.pop(key_gr), ref.pop(key_gb)
        assert len(gr) == len(gb) == len(gr0) == len(gb0) == 31*18
        for i, (a, b, r, s) in enumerate(zip(gr, gb, gr0, gb0)):
            assert math.isclose(a+b, r+s, rel_tol=0, abs_tol=1e-12), (new["ct"], i)
            # 新调节点限制在 1～2.9，原厂中心点存在 0.99734，原值必须按位保留。
            if (a, b) != (r, s):
                assert 1.0 <= a <= 2.9 and 1.0 <= b <= 2.9
            assert abs(a-b) <= (a+b)*0.125 + 1e-12
            if i % 31 >= 12:
                assert (a, b) == (r, s), i
            changed += (a, b) != (r, s)
            total += 1
    assert changed > 0 and current == control
    print("PASS", total, "nodes,", changed, "changed. Green mean and other color controls preserved.")


if __name__ == "__main__":
    check()
