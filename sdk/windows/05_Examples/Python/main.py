"""默认模拟，--device 在配套系统只读真机。"""
import argparse
import sc2336 as sc


def main():
    parser = argparse.ArgumentParser()
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--device', action='store_true')
    mode.add_argument('--self-test', action='store_true')
    args = parser.parse_args()
    sdk, h = sc.API(), sc.H()
    sdk.check(sdk.Open(None, sc.byref(h)) if args.device else sdk.OpenDemo(sc.byref(h)))
    try:
        if sdk.IsDemo(h) != int(not args.device):
            raise RuntimeError("wrong source")
        print("DEVICE" if args.device else "SIMULATION", "WB, auto", sdk.read(h, sc.WB),
              "exposure, auto", sdk.read(h, sc.EXPOSURE))
        t, status = sc.I(), sc.I()
        rc = sdk.GetTemperature(h, sc.byref(t), sc.byref(status))
        if rc == -12 and args.device:
            print("temperature unavailable", status.value)
        else:
            sdk.check(rc)
            print("P4", t.value / 10.0, "C")
        if not args.device:
            sdk.check(sdk.Set(h, sc.SATURATION, 137))
            sdk.check(sdk.SetColorEnabled(h, 0))
            sdk.check(sdk.SetColorEnabled(h, 1))
            if sdk.read(h, sc.SATURATION) != (137, False) or t.value != 367:
                raise RuntimeError("demo mismatch")
            print("PASS Python simulation")
    finally:
        sdk.check(sdk.Close(h))


if __name__ == '__main__':
    main()
