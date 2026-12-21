// 仅用合成像素调用预览版的 Render，不加载窗口、USB 或相机。
// 亮度变化按绿通道计，范围 0～255。面积统计任一通道发生变化的像素。
using System;
using System.Globalization;
using System.Windows.Media;
using System.Windows.Media.Imaging;

static class GridSafety {
    const int Width=1920,Height=1080,Pixels=Width*Height;
    static readonly GridPreview preview=new GridPreview();
    static int failures;
    static BitmapSource previous;
    static byte[] previousCopy;

    static void Check(bool ok,string reason){
        if(!ok){failures++;Console.WriteLine("  FAIL "+reason);}
    }
    static byte[] Copy(BitmapSource im){
        if(im.Format!=PixelFormats.Bgr24)
            im=new FormatConvertedBitmap(im,PixelFormats.Bgr24,null,0);
        var result=new byte[Pixels*3];
        im.CopyPixels(result,Width*3,0);
        return result;
    }
    static bool Equal(byte[] left,byte[] right){
        if(left.Length!=right.Length)return false;
        for(int i=0;i<left.Length;i++)if(left[i]!=right[i])return false;
        return true;
    }

    // 用独立像素快照校验本帧的输入和上一帧已提交的输出。两个对象都不允许被下一次 Render 改写。
    static byte[] Render(byte[] input,bool convert){
        BitmapSource source=BitmapSource.Create(Width,Height,96,96,PixelFormats.Bgr24,null,input,Width*3);
        if(convert)source=new FormatConvertedBitmap(source,PixelFormats.Bgr32,null,0);
        source.Freeze();
        var result=preview.Render(source);
        Check(result.PixelWidth==Width&&result.PixelHeight==Height&&result.IsFrozen,"preview size or thread handoff");
        Check(Equal(input,Copy(source)),"source pixels modified");
        if(previous!=null)Check(Equal(previousCopy,Copy(previous)),"previous frame modified");
        previous=result;
        previousCopy=Copy(result);
        return previousCopy;
    }

    // 各类阴性图单独构造。细线及斜边额外计算明暗前景保留率，防止全图均值掩盖局部损失。
    static void Control(string name,Func<int,int,int> sample,double areaLimit,double maeLimit,bool binary=false){
        var input=new byte[Pixels*3];
        for(int y=0,k=0;y<Height;y++)for(int x=0;x<Width;x++,k+=3)
            input[k]=input[k+1]=input[k+2]=(byte)sample(x,y);
        var output=Render(input,false);
        int area=0,peak=0,white=0;
        long error=0;
        for(int k=0;k<input.Length;k+=3){
            int diff=Math.Abs(input[k+1]-output[k+1]);
            if(diff!=0||input[k]!=output[k]||input[k+2]!=output[k+2])area++;
            error+=diff;peak=Math.Max(peak,diff);
            if(input[k+1]==255)white++;
        }
        double percent=area*100.0/Pixels,mae=error/(double)Pixels;
        double loss=binary?100.0*error/(255.0*Math.Min(white,Pixels-white)):0;
        Console.WriteLine("{0,-20} changed={1,7:F4}%  MAE={2:F4}  peak={3,2}  thin/edge loss={4:F3}%",name,percent,mae,peak,loss);
        Check(percent<=areaLimit&&mae<=maeLimit&&loss<=2,name+" excessive change");
    }

    // 两块网纹从不同角向内延伸，边界故意错开 8 像素。叠加弱噪声、底色和一条亮线。
    // 已知干净背景允许同时量化抑制能力、色差、细节和网纹区域以外的误伤。
    static int Patch(int x,int y){
        if(x<429&&y<301)return 1;
        if(x>=1531&&y>=827)return -1;
        return 0;
    }
    static void Positive(int lineValue){
        Console.WriteLine("Grid with vertical line at level "+lineValue);
        var input=new byte[Pixels*3];
        var clean=new byte[Pixels];
        var rng=new Random(127);
        for(int y=0,p=0;y<Height;y++)for(int x=0;x<Width;x++,p++){
            int baseValue=(x==125?lineValue:84+(x+y)/72)+rng.Next(-3,4);
            clean[p]=(byte)baseValue;
            int v=baseValue+Patch(x,y)*((x&1)-(y&1))*24;
            input[p*3]=(byte)(v-14);input[p*3+1]=(byte)v;input[p*3+2]=(byte)(v+18);
        }
        var output=Render(input,true);
        for(int sign=-1;sign<=1;sign++){
            int count=0,area=0,tint=0,lineCount=0;
            long before=0,after=0,drift=0,lineError=0,lineInput=0;
            long cleanContrast=0,processedContrast=0;
            for(int y=0,p=0;y<Height;y++)for(int x=0;x<Width;x++,p++){
                if(Patch(x,y)!=sign)continue;
                int i=p*3+1,g=output[i];
                count++;
                if(g!=input[i]||input[i-1]!=output[i-1]||input[i+1]!=output[i+1])area++;
                if(g-output[i-1]!=14||output[i+1]-g!=18)tint++;
                before+=Math.Abs(input[i]-clean[p]);after+=Math.Abs(g-clean[p]);drift+=g-clean[p];
                if(x==125){
                    // 两侧取同相位像素，避免把叠加网纹本身算进亮线的对比度。
                    lineCount++;
                    lineInput+=Math.Abs(input[i]-clean[p]);
                    lineError+=Math.Abs(g-clean[p]);
                    cleanContrast+=2*clean[p]-clean[p-2]-clean[p+2];
                    processedContrast+=2*g-output[i-6]-output[i+6];
                }
            }
            double percent=100.0*area/count,mae=after/(double)count,bias=drift/(double)count;
            Console.WriteLine("patch {0,2}             changed={1,7:F4}%  MAE={2:F3} -> {3:F3}  bias={4:F3}  tint changes={5}",
                sign,percent,before/(double)count,mae,bias,tint);
            Check(tint==0&&Math.Abs(bias)<1,"color or mean drift");
            if(sign==0)Check(percent<=1&&mae<=.1,"changed surrounding background");
            else Check(after<before*.25,"grid suppression below 75%");
            if(sign==1){
                double lineMae=lineError/(double)lineCount,rawMae=lineInput/(double)lineCount;
                double retained=100.0*processedContrast/cleanContrast;
                Console.WriteLine("1 px line within grid: MAE={0:F3} -> {1:F3}, contrast={2:F2}%",rawMae,lineMae,retained);
                // 允许在强边缘旁路，限制灰度误差增量和线条对比度损失。
                Check(lineMae<=rawMae+1&&retained>=90,"1 px line lost within grid");
            }
        }
    }

    // 这些门槛供合成回归，不能替代传感器实拍或牙色验收。
    [STAThread] static int Main(string[] args){
        System.Threading.Thread.CurrentThread.CurrentCulture=CultureInfo.InvariantCulture;
        Check(IntPtr.Size==4,"expected x86");
        Console.WriteLine("Limits: grid residual MAE <25%, |bias| <1, external changed <=1% and MAE <=0.1");
        Console.WriteLine("Limits: line error <=input+1, contrast >=90%; noise changed <=3%, MAE <=0.2");
        // 扩展测试覆盖中低反差细节和暗线，避免只凭高反差线条下结论。
        bool sweep=args.Length==1&&args[0]=="--line-sweep";
        if(args.Length!=0&&!sweep)throw new ArgumentException("Usage: GridSafety.exe [--line-sweep]");
        foreach(int level in sweep?new[]{120,148,165,170,180,195,30}:new[]{195})Positive(level);
        Control("flat",(x,y)=>128,.01,.01);
        Control("gradient",(x,y)=>(x+y)/12,.01,.01);
        Control("thin lines",(x,y)=>x==211||y==127||x==y+400||x==1850-y/2||y==(x*3+4)/7?255:0,.2,.05,true);
        Control("slanted edge",(x,y)=>7*x+3*y>8401?255:0,.2,.05,true);
        Control("vertical stripes",(x,y)=>(x&1)*255,.01,.01,true);
        Control("horizontal stripes",(x,y)=>(y&1)*255,.01,.01,true);
        Control("checker 1",(x,y)=>((x^y)&1)*255,.01,.01,true);
        Control("checker 8 shifted",(x,y)=>(((x+3)/8^(y+5)/8)&1)*255,.1,.05,true);
        foreach(int radius in new[]{16,32}){
            var rng=new Random(220+radius);
            Control("noise +/-"+radius,(x,y)=>128+rng.Next(-radius,radius+1),3,.2);
        }
        Console.WriteLine(failures==0?"PASS synthetic x86 preview, original pixels and frame isolation":"FAIL checks="+failures);
        return failures==0?0:1;
    }
}

