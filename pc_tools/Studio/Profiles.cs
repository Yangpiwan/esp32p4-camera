// 相机端按固件保存设置。这里只显示 J15 返回的状态，不能用主机计时器代替提交成功。
// 视频经 DirectShow 收取，三路增益经同一台相机的 WinUSB 接口送给 P4 的 CCM。
using System;
using System.IO;
using System.Linq;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;


internal partial class Desk {
    WindowsLink profileLink;
    Client profile;
    string running;
    bool hasProfile,paintRGB;
    byte[] trims=new byte[]{50,50,50};
    readonly Slider[] rgbBars=new Slider[3];
    readonly TextBox[] rgbNumbers=new TextBox[3];
    long lastProfile;
    // 采集回调每帧独立复制。直接记录要跳过的帧，避免 FPS 计数清零导致误判。
    byte[] grayBlockedJpeg;
    const string GrayHelp="让中性灰卡覆盖取样框并避开反光。R、G、B 越接近，灰色越中性。";
    const string GrayAuto="请先锁定白平衡，再用中性灰卡检查偏色。";
    bool Oral{get{return running!=null&&(running.EndsWith("-dental")||running.EndsWith("-detail"));}}

    void SetTrim(byte[] values){
        if(lens==null||!hasProfile||lens.Items[6].Auto)return;
        try{
            trims=profile.Rgb(values);Edited();PaintChannels();
            Notice("RGB 已回读   ·   "+String.Join("   /   ",trims));
        }
        catch(Exception ex){ProfileError(ex);}
    }
    void RestoreScene(){
        if(lens==null)return;
        CancelEdit();
        try{
            lens.Restore(Oral);Edited();previousColor=128;previousGamma=100;
            if(hasProfile)trims=profile.Rgb(new byte[]{50,50,50});
            PaintDials();
            Notice(Oral?"已恢复口内默认值，白平衡锁定 5700 K，自动曝光。":"已恢复默认值，白平衡与曝光为自动。");
        }catch(Exception ex){if(hasProfile)ProfileError(ex);else Resync(ex);}
    }

    void OpenProfile(){
        try{
            profileLink=new WindowsLink(true);
            profile=new Client(profileLink);
            var st=profile.Status();
            running=Client.VersionOf(st);
            if(Client.StateOf(st)!=0)throw new IOException("请等待设备完成试运行。");
            T("scene").Text="SC2336    /    "+SceneLabel(running);T("scene").ToolTip=running;
            hasProfile=(Client.FlagsOf(st)&4)!=0;
            if(hasProfile)trims=profile.Rgb(null);
            if(KnownScene(running))lens.Items[6].Default=Oral?5700:5000;
            Find<WrapPanel>("rgbTools").IsEnabled=hasProfile;
            Find<StackPanel>("channels").IsEnabled=hasProfile;
            T("frequency").Text="电力线频率    "+HzLabel(running);
            B("changeHz").IsEnabled=KnownScene(running);
            B("reset").IsEnabled=true;
            DisplaySave(Client.FlagsOf(st));
            ReadSupply(Client.FlagsOf(st));
            T("sampleText").Text=GrayHelp;
        }catch(Exception e){ProfileError(e);}
    }
    void CloseProfile(){
        ClearSupply();
        hasProfile=false;lastProfile=0;profile=null;running=null;
        if(profileLink!=null){profileLink.Dispose();profileLink=null;}
        Find<StackPanel>("channels").IsEnabled=Find<WrapPanel>("rgbTools").IsEnabled=false;
        T("frequency").Text="电力线频率    尚未确认";B("changeHz").IsEnabled=false;
        T("wbState").Text="未读取";T("sampleText").Text="连接相机后可检查中心灰卡。";
        T("saved").Text="未读取相机设置";T("saved").Foreground=Ink("#597084");
        T("scene").Text="SC2336    /    FUNCTION EV";T("scene").ToolTip=null;
    }
    void ProfileError(Exception ex){
        CloseProfile();B("reset").IsEnabled=false;
        T("saved").Text="保存状态未知，请重新连接";
        T("saved").Foreground=Ink("#AA3726");
        Notice("J15 未确认设置。"+ex.Message,true);
    }
    void DisplaySave(uint flags){
        bool error=(flags&16)!=0,dirty=(flags&8)!=0;
        T("saved").Text=!hasProfile?"当前固件未提供机内保存":error?"保存异常，请保持供电并检查":dirty?"写入相机中，请保持供电":(flags&64)!=0?"已保存到相机   ·   断电保留":"当前使用场景默认值";
        T("saved").Foreground=Ink(error?"#AA3726":dirty?"#865117":"#007568");
    }
    void Edited(){
        if(hasProfile){
            DisplaySave(8);
            grayBlockedJpeg=lastJpeg;T("sampleText").Text=GrayHelp;
        }
    }
    void PollProfile(){
        if(!hasProfile||voltageTick.IsEnabled||time.ElapsedMilliseconds-lastProfile<640)return;
        lastProfile=time.ElapsedMilliseconds;
        try{
            if(Find<StackPanel>("powerBar").Visibility==Visibility.Visible)ReadSupply(1024);
            else {
                uint flags=Client.FlagsOf(profile.Status());
                DisplaySave(flags);ReadTemperature(flags);
            }
        }
        catch(Exception ex){ProfileError(ex);}
    }

    // 取解码后图像中间 10% × 10% 的像素。仅供中性灰卡快速检查，不能据此判定牙色。
    void CheckGray(){
        if(lens==null||!hasProfile||lens.Items[6].Auto){T("sampleText").Text=GrayAuto;return;}
        if(frozen){T("sampleText").Text="预览已冻结。请先恢复实时预览，再检查灰卡。";return;}
        if(lens.Items[2].Raw==0){T("sampleText").Text="请先在视频参数页勾选“启用颜色”，再检查灰卡。";return;}
        if(!grayInView){T("sampleText").Text="取样框已移出画面。请点“画面复位”，再对准灰卡。";return;}
        if(lastJpeg==null||time.ElapsedMilliseconds-lastDraw>500||Object.ReferenceEquals(lastJpeg,grayBlockedJpeg)){
            T("sampleText").Text="请等待新的实时画面，待画面稳定后再检查。";return;
        }
        try{
            using(var stream=new MemoryStream(lastJpeg))
            using(var image=new System.Drawing.Bitmap(stream)){
                int n=0,clip=0;double r=0,g=0,b=0,y2=0;
                for(int j=image.Height*45/100;j<image.Height*55/100;j+=2)
                for(int i=image.Width*45/100;i<image.Width*55/100;i+=2){
                    var p=image.GetPixel(i,j);n++;r+=p.R;g+=p.G;b+=p.B;
                    if(p.R>=250||p.B>=250||p.G>=250)clip++;
                    double y=(p.R+2*p.G+p.B)/4.0;y2+=y*y;
                }
                r/=n;g/=n;b/=n;double y0=(r+2*g+b)/4;
                double high=Math.Max(r,Math.Max(g,b)),low=Math.Min(r,Math.Min(g,b));
                // 仅提示输出通道相对高低。不能用单块灰卡判定色彩准确度。
                string top=high==r?"红":high==g?"绿":"蓝";
                string bottom=low==r?"红":low==g?"绿":"蓝";
                string reading=high-low<1?"三色均值接近。":String.Format("{0}最高，{1}最低，相差 {2:F1}。",top,bottom,high-low);
                string hint=(clip>n*.01||y0>220)?"亮部过多，请减少曝光。":y0<40?"取样偏暗，请增加照明。":
                 Math.Sqrt(Math.Max(0,y2/n-y0*y0))>10?"亮度不均，请让灰卡覆盖中心。":reading+"仅检查，未更改参数。";
                T("sampleText").Text=String.Format("原图中心（0–255）   R {0:F1}  G {1:F1}  B {2:F1}\n{3}",r,g,b,hint);
            }
        }catch(Exception ex){Notice("取样失败，"+ex.Message,true);}
    }
}
