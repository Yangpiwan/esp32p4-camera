"""通用离线验收。仅使用显式模拟句柄和本地 USB 回调，不枚举设备。"""
import ctypes
from pathlib import Path
import sys
import threading
import unittest

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"05_Examples/Python"))
from sc2336 import API,H,I,U,Range,Transfer,byref
import sc2336 as s

class HostTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.api=API()

    def test_session(self):
        a=self.api
        self.assertEqual(a.Version(),0x10600)
        self.assertEqual(a.Open(b"",byref(H())),-1)
        self.assertEqual(a.OpenDemo(None),-1)
        self.assertEqual(a.AttachDirectShow(None,byref(H())),-1)
        sessions=[H() for i in range(32)]
        for h in sessions:
            self.assertEqual(a.OpenDemo(byref(h)),0)
        self.assertEqual(a.OpenDemo(byref(H())),-10)
        self.assertEqual(len(set(h.value for h in sessions)),32)
        other=[]
        t=threading.Thread(target=lambda:other.append(a.Close(sessions[0])))
        t.start()
        t.join()
        self.assertEqual(other,[-9])
        for h in sessions:
            self.assertEqual(a.Close(h),0)
        h2=H()
        self.assertEqual(a.OpenDemo(byref(h2)),0)
        self.assertEqual(a.Close(sessions[0]),-1)
        self.assertEqual(a.Close(h2),0)

    def test_controls_and_sliders(self):
        a,h=self.api,H()
        a.check(a.OpenDemo(byref(h)))
        self.addCleanup(a.Close,h)
        r,v=Range(),I()
        for i in range(16):
            a.check(a.GetRange(h,i,byref(r)))
            self.assertEqual(a.read(h,i)[0],r.default)
            self.assertEqual(a.Set(h,i,r.minimum-1),-6)
            self.assertEqual(a.Set(h,i,r.maximum+1),-6)
            before=r.minimum
            for p in range(101):
                a.check(a.FromSlider(h,i,p,byref(v)))
                self.assertTrue(before<=v.value<=r.maximum)
                self.assertEqual((v.value-r.minimum)%r.step,0)
                before=v.value
            self.assertEqual(before,r.maximum)
            for end,pos in [(r.minimum,0),(r.maximum,100)]:
                a.check(a.ToSlider(h,i,end,byref(v)))
                self.assertEqual(v.value,pos)
            if r.minimum<r.default<r.maximum:
                a.check(a.ToSlider(h,i,r.default,byref(v)))
                self.assertEqual(v.value,50)
            self.assertEqual(a.SetAuto(h,i,1),0 if r.supports_auto else -4)
        self.assertEqual(a.GetRange(h,16,byref(r)),-1)
        self.assertEqual(a.Set(h,s.WB,5701),-6)
        self.assertEqual(a.SetAuto(h,s.EXPOSURE,2),-1)
        self.assertEqual(a.SetRGB(h,52,50,50),-7)
        self.assertEqual(a.SetRGB(h,101,50,50),-6)
        self.assertEqual(a.FromSlider(h,s.HUE,-1,byref(v)),-6)
        a.check(a.Set(h,s.GAIN,0))
        self.assertFalse(a.read(h,s.EXPOSURE)[1])
        a.check(a.Set(h,s.SATURATION,137))
        a.check(a.SetColorEnabled(h,0))
        a.check(a.ResetPage(h,0))
        a.check(a.ResetPage(h,1))
        self.assertEqual(a.read(h,s.SATURATION),(0,False))
        self.assertTrue(a.read(h,s.WB)[1])
        self.assertFalse(a.read(h,s.EXPOSURE)[1])
        a.check(a.SetColorEnabled(h,1))
        self.assertEqual(a.read(h,s.SATURATION),(137,False))

    def test_usb_failures_and_units(self):
        a,h=self.api,H()
        data={(4,4):0,(4,5):0,(1,4):625,(1,2):8,(3,7):128,(3,11):1,(3,10):5700}
        failed={}
        writes=[]
        reentrant=[]
        faults=[]
        @Transfer
        def usb(user,bm,q,w,index,buf,n,timeout):
            key=index>>8,w>>8
            if bm!=(0x21 if q==1 else 0xa1) or index%256!=7 or w%256 or timeout!=1000:
                faults.append("request fields")
                return -99
            if q==1:
                writes.append((key,int.from_bytes(ctypes.string_at(buf,n),'little')))
                return n  # 故意丢掉写入，不能自动重发
            if q==0x86:
                buf[0]=3
                return 1
            if key in failed:return failed[key]
            if q!=0x81 or key not in data:
                faults.append(key)
                return -98
            if key==(4,1):reentrant.append(a.Close(h))
            ctypes.memmove(buf,data[key].to_bytes(n,"little"),n)
            return n

        self.assertEqual(a.OpenUvc(usb,None,7,byref(h)),-8)
        self.assertFalse(h.value)
        data[4,5]=100
        a.check(a.OpenUvc(usb,None,7,byref(h)))
        self.assertFalse(writes)
        v,st=I(),I()
        for fn,k,raw,state,rc in [
            (a.GetTemperature,1,0,1,0),(a.GetTemperature,1,412,3,-12),
            (a.GetTemperature,1,1001,1,-8),(a.GetVoltage,2,5100,7,0),
            (a.GetVoltage,2,5100,1,-12),(a.GetCurrent,6,200,8,-12),
            (a.GetCurrent,6,0,2,0),(a.GetCurrent,6,3001,2,-8)]:
            data[4,k]=(state<<16)|raw
            v.value=999
            self.assertEqual(fn(h,byref(v),byref(st)),rc)
            self.assertEqual((v.value,st.value),(0 if rc else raw,state))
        self.assertEqual(reentrant,[-10]*3)
        self.assertEqual(a.read(h,s.EXPOSURE),(-4,True))
        data[3,10]=8500
        self.assertEqual(a.read(h,s.WB),(8500,True))
        for result,code in [(3,-8),(5,-8),(-17,-5)]:
            failed[4,1]=result
            self.assertEqual(a.GetTemperature(h,byref(v),byref(st)),code)
            self.assertEqual(a.LastNativeError(h),result)
            self.assertEqual((v.value,st.value),(0,0))
        failed[1,13]=-9
        self.assertEqual(a.Set(h,s.PAN,4),-5)
        self.assertFalse(writes)
        self.assertEqual(a.Set(h,s.SATURATION,129),-13)
        self.assertEqual(writes,[((3,7),129)])
        self.assertFalse(faults)
        a.check(a.Close(h))

if __name__=="__main__":
    unittest.main(verbosity=2)
