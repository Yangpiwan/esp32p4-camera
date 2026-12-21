// 仅用于台架。对同一景物固定曝光档位、增益、WB，记录 JPEG 解码后的信号指标。
// 每组取五帧。只保留统计值，不把图像落盘。非标准靶的相邻差分不能当作分辨率。
using System;
using System.IO;
using System.Drawing;
using System.Diagnostics;
using System.Threading;
using System.Linq;
using System.Runtime.InteropServices;
using System.Drawing.Imaging;
class SceneProbe {
    // 内存按 BGR 顺序取样，亮度是解码后 8 位近似 Y'，每隔四个像素取一个差分。
    static double[] Measure(){
        byte[] jpeg=FramePump.Next();
        if(jpeg==null)throw new Exception("no fresh frame");
        using(var ms=new MemoryStream(jpeg))
        using(var im=new Bitmap(ms)){
            if(im.Width!=1920||im.Height!=1080)throw new Exception("invalid size");
            var data=im.LockBits(new Rectangle(0,0,im.Width,im.Height),ImageLockMode.ReadOnly,PixelFormat.Format24bppRgb);
            var bytes=new byte[data.Stride*data.Height];
            try{Marshal.Copy(data.Scan0,bytes,0,bytes.Length);}finally{im.UnlockBits(data);}
            double r=0,g=0,b=0,y=0,yy=0,cl=0,delta=0,c=0,n=0;
            for(int row=0;row<im.Height;row+=4)for(int i=0;i<im.Width-1;i+=4){
                int at=row*data.Stride+i*3;
                double rb=bytes[at+2],gb=bytes[at+1],bb=bytes[at],l=rb*.299+gb*.587+bb*.114;
                n++;r+=rb;g+=gb;b+=bb;y+=l;yy+=l*l;
                if(Math.Max(rb,Math.Max(gb,bb))>=250)cl++;
                delta+=Math.Abs(l-(bytes[at+5]*.299+bytes[at+4]*.587+bytes[at+3]*.114));
                c+=Math.Sqrt((rb-gb)*(rb-gb)+(bb-gb)*(bb-gb));
            }
            return new[]{y/n,r/n,g/n,b/n,Math.Sqrt(Math.Max(0,yy/n-y*y/(n*n))),c/n,delta/n,cl*100/n};
        }
    }
    static void Sample(string name){
        Thread.Sleep(700);
        var series=new double[5][];
        for(int i=0;i<5;i++){Thread.Sleep(105);series[i]=Measure();}
        Console.WriteLine(name+","+String.Join(",",Enumerable.Range(0,8).Select(k=>series.Select(s=>s[k]).OrderBy(x=>x).ElementAt(2).ToString("F4"))));
    }
    [STAThread] static int Main(string[] argv){
        try{
            if(argv.Length!=2||argv[0]!="ED6325"||!new[]{"base","dental","face","detail"}.Contains(argv[1]))return 2;
            using(var link=new WindowsLink())using(var lens=new Lens()){
                var dev=new Client(link);
                var st=dev.Status();
                if(Client.VersionOf(st)!="sc2336-j15-v1.7.3-"+argv[1]||Client.StateOf(st)!=0||(Client.FlagsOf(st)&28)!=4)return 3;
                bool oral=argv[1]=="dental"||argv[1]=="detail";
                lens.Start(false);
                var d=lens.Items;
                if(dev.Rgb(null).Any(b=>b!=50)||d.Take(6).Any(x=>x.Raw!=x.Default)||!d[7].Auto||oral==d[6].Auto||(oral&&d[6].Raw!=5700))throw new Exception("expected defaults");
                Console.WriteLine("state,Y,R,G,B,sdY,chroma,absDx,clipPercent");
                try{
                    Sample("default");
                    lens.Set(6,5700,false);lens.Set(7,-5,false);lens.Set(8,20,false);
                    Sample("fixed");
                    if(argv[1]=="dental"){
                        int[][] settings={new[]{-16,16},new[]{96,160},new[]{80,176},new[]{0,96},new[]{-2000,2000},new[]{80,120},new[]{4500,6500},new[]{-6,-5},new[]{8,32}};
                        string[] names={"light","contrast","sat","sharp","hue","gamma","wb","exposure","gain"};
                        for(int i=0;i<9;i++){
                            int before=d[i].Raw;
                            foreach(int v in settings[i]){lens.Set(i,v,false);Sample(names[i]+"_"+v);}
                            lens.Set(i,before,false);
                        }
                        foreach(byte[] t in new[]{new byte[]{85,50,50},new byte[]{50,85,50},new byte[]{50,50,85},new byte[]{50,50,50}}){
                            dev.Rgb(t);Sample("trim_"+String.Join("_",t));
                        }
                    }
                }finally{dev.Rgb(new byte[]{50,50,50});lens.Restore(oral);}
                uint f=0;
                for(int i=0;i<35;i++){Thread.Sleep(100);f=Client.FlagsOf(dev.Status());if((f&88)==64)break;}
                var rx=lens.graph.ReadReceiveCounters();
                foreach(var x in d)lens.Read(x);
                if(rx.Rejected>0||(f&88)!=64||d.Take(6).Any(x=>x.Raw!=x.Default)||d[6].Auto==oral||(oral&&d[6].Raw!=5700)||!d[7].Auto||dev.Rgb(null).Any(x=>x!=50))return 4;
                Console.Error.WriteLine("PASS "+argv[1]+" frames="+rx.Frames+" bad="+rx.Rejected+" flags="+f);
            }
            return 0;
        }catch(Exception ex){Console.Error.WriteLine(ex);return 1;}
    }
}
