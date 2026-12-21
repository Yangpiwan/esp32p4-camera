// 将驱动原始量转换为上位机滑条位置，分页面恢复手动参数。不会接管 Windows 的系统属性页。
// 所有操作使用调用方在当前 COM 线程绑定的源，自动模式只读实时值。
using System;
using System.IO;

namespace SC2336.Uvc
{
    public sealed class SliderState
    {
        public readonly double Position; // 0～100，可有小数。自动时停在 50。
        public readonly int Value;       // 实际驱动值，包括自动状态下的实时值。
        public readonly bool Automatic;  // 增益跟随自动曝光。
        internal SliderState(double position,int value,bool automatic)
        { Position=position; Value=value; Automatic=automatic; }
    }

    public static class PageControls
    {
        // 宿主在视频流启动、应用自身预设后调用一次。已开启则只读，保留当前白平衡模式。
        public static ControlReading AfterStreamStarted(StandardControls controls)
        {
            if(controls==null)throw new ArgumentNullException("controls");
            return controls.SetAutomatic(ControlId.Exposure,true);
        }

        // 双向参数用驱动默认值分割左右区间。仅单向可调的增益和逆光用整个区间。
        public static double ToPosition(ControlRange range,int value)
        {
            if(range==null)throw new ArgumentNullException("range");
            if(!range.Allows(value))throw new ArgumentOutOfRangeException("value");
            double lo=range.Minimum,mid=range.DefaultValue,hi=range.Maximum;
            if(mid==lo || mid==hi)return 100*(value-lo)/(hi-lo);
            return value<=mid ? 50*(value-lo)/(mid-lo) : 50+50*(value-mid)/(hi-mid);
        }

        // 反向映射先得到原始数值，再对齐到以最小值为起点的有效档位。
        public static int FromPosition(ControlRange range,double position)
        {
            if(range==null)throw new ArgumentNullException("range");
            if(!(position>=0 && position<=100))throw new ArgumentOutOfRangeException("position");
            double lo=range.Minimum,mid=range.DefaultValue,hi=range.Maximum;
            double raw=mid==lo || mid==hi ? lo+(hi-lo)*position/100 :
                       position<=50 ? lo+(mid-lo)*position/50 : mid+(hi-mid)*(position-50)/50;
            double index=Math.Round((raw-lo)/range.Step,MidpointRounding.AwayFromZero);
            return checked((int)(lo+index*range.Step));
        }

        // 自动值可以超出手动范围，例如慢快门 −4。只在手动时把真实值换算为滑条位置。
        public static SliderState ReadSlider(StandardControls controls,ControlId id)
        {
            if(controls==null)throw new ArgumentNullException("controls");
            var range=controls.GetRange(id);
            var current=controls.Read(id,range);
            bool auto=current.Automatic || (id==ControlId.Gain && controls.Get(ControlId.Exposure).Automatic);
            return new SliderState(auto?50:ToPosition(range,current.Value),current.Value,auto);
        }

        // 单项不支持时跳过，断线和写入失败由调用方处理。复位不改变自动开关、工频和低照度。
        static void Reset(StandardControls controls,ControlId[] ids)
        {
            if(controls==null)throw new ArgumentNullException("controls");
            bool ae=controls.Get(ControlId.Exposure).Automatic;
            bool awb=controls.Get(ControlId.WhiteBalance).Automatic;
            foreach(var id in ids) {
                if((ae && (id==ControlId.Exposure || id==ControlId.Gain)) ||
                   (awb && id==ControlId.WhiteBalance))continue;
                ControlRange range;
                if(!controls.TryGetRange(id,out range))continue;
                var current=controls.Read(id,range);
                if(current.Automatic || current.Value==range.DefaultValue)continue;
                if(id==ControlId.Saturation && current.Value==0)continue; // 保留黑白开关。
                if(id==ControlId.Gain && controls.Get(ControlId.Exposure).Automatic)
                    throw new IOException("复位期间曝光模式改变，已停止设置增益。");
                controls.SetManual(id,range.DefaultValue);
            }
            if(ae!=controls.Get(ControlId.Exposure).Automatic ||
               awb!=controls.Get(ControlId.WhiteBalance).Automatic)
                throw new IOException("复位后自动模式已改变，请重读设备状态。");
        }

        // 视频 Proc Amp 的手动滑条。与自动曝光联动的增益留给 AE。
        public static void ResetProcAmp(StandardControls controls)
        {
            Reset(controls,new[]{ControlId.Brightness,ControlId.Contrast,ControlId.Hue,
                ControlId.Saturation,ControlId.Sharpness,ControlId.Gamma,ControlId.WhiteBalance,
                ControlId.BacklightCompensation,ControlId.Gain});
        }

        // 照相机控制页只还原手动曝光和取景。缩放先复位，防止平移再次触发自动放大。
        public static void ResetCamera(StandardControls controls)
        {
            Reset(controls,new[]{ControlId.Exposure,ControlId.Zoom,ControlId.Pan,ControlId.Tilt,ControlId.Roll});
        }
    }
}
