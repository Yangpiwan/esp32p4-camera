"""对多张原始 JPEG 的分块结果取交集，检查相同位置的交替方向。"""
from pathlib import Path
import csv
import collections
import sys


def main(folder):
    with (folder / "summary.csv").open(encoding="utf-8-sig") as stream:
        samples = list(csv.DictReader(stream))
    if len(set(row["sha256"] for row in samples)) != len(samples) or len(samples) < 3:
        raise ValueError("请提供三张以上不重复的 JPEG")
    signs = collections.defaultdict(list)
    for n, sample in enumerate(samples, 1):
        name = f"tiles_{n:02}.csv"
        if sample["tiles"] != name:
            raise ValueError("分块文件序号不匹配")
        with (folder / name).open(encoding="utf-8-sig") as stream:
            rows = list(csv.DictReader(stream))
        if len(rows) != 3600:
            raise ValueError("每张 JPEG 应有 3600 个分块")
        for i, row in enumerate(rows):
            xy = int(row["x"]), int(row["y"])
            if xy != ((i % 80)*24, (i // 80)*24):
                raise ValueError("分块坐标不匹配")
            d = float(row["delta"])
            if 20 < float(row["mean"]) < 230 and abs(d) >= 5:
                signs[xy].append(1 if d > 0 else -1)
    repeated = {xy: s for xy,s in signs.items() if len(s) >= 3}
    agreement = {xy: s for xy,s in repeated.items() if len(set(s)) == 1}
    print(f"样本 {len(samples)} 张，共 3600 个固定 24×24 坐标。")
    print("保留平均亮度在 (20,230)、绝对交替差至少 5 级的块。")
    print(f"其中至少三张满足条件的坐标有 {len(repeated)} 个。"
          f"这些坐标中，所有满足条件的样本方向均一致的有 {len(agreement)} 个。")
    regions = collections.Counter(("左" if x < 960 else "右")
                                  + ("上" if y < 540 else "下")
                                  + ("正" if s[0] > 0 else "负")
                                  for (x,y),s in agreement.items())
    for name in sorted(regions):
        print(name, regions[name])
    print("同一位置方向一致只能说明空间相关，不能鉴定哪一级处理产生网纹。")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("需要一个 grid_metrics.py 结果目录")
    main(Path(sys.argv[1]))
