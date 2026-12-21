// 工程台通过真实 UVC 和 J15 检查九项、白平衡开关、曝光开关、RGB 校色和复电回读。
using System;
using System.Threading;
using System.Linq;
using System.IO;
using System.Drawing;
using System.Diagnostics;
class ProfileProbe {
 static int[] desired={17,135,146,96,1200,116,5500,-7,8};
 static byte[] test={58,45,53};
 static void Sample(Lens l,string name){
    Thread.Sleep(850);
    var data=FramePump.Next();if(data==null)throw new Exception("no JPEG");
    using(var s=new MemoryStream(data))using(var im=new Bitmap(s)){
        long r=0,g=0,b=0,n=0;
        for(int y=5;y<im.Height;y+=8)for(int x=5;x<im.Width;x+=8){
            var p=im.GetPixel(x,y);r+=p.R;g+=p.G;b+=p.B;n++;
        }
        Console.WriteLine("{0}  {1}x{2} mean R={3:F2} G={4:F2} B={5:F2} bytes={6}",name,im.Width,im.Height,r*1.0/n,g*1.0/n,b*1.0/n,data.Length);
    }
 }
 [STAThread] static int Main(string[] args){
  try{
   string mode=args.Length==0?"read":args[0];
   using(var w=new WindowsLink()){
    var c=new Client(w);byte[] st=c.Status();uint f=Client.FlagsOf(st);
    Console.WriteLine(DateTime.Now.ToString("s")+" "+mode+" "+Client.VersionOf(st)+" flags="+f+" state="+Client.StateOf(st));
    if((f&4)==0||Client.StateOf(st)!=0)throw new Exception("unavailable");
    if(mode=="wifi"||mode=="chip"){
        Console.WriteLine("wifi flags="+c.Control(13,new byte[0]).ToString("X8"));
        if(mode=="chip"){
            c.Control(15,new byte[0]);
            for(int t=0;t<40;t++){Thread.Sleep(850);uint z=c.Control(13,new byte[0]);Console.WriteLine("probe="+z.ToString("X8"));if((z&255)>=10)break;}
        }
        return 0;
    }
    string version=Client.VersionOf(st);
    bool oral=version.EndsWith("-dental")||version.EndsWith("-detail");
    var rgb=c.Rgb(null);
    Console.WriteLine("RGB initial="+String.Join(",",rgb));
    using(var l=new Lens()){
      l.Start(mode!="test"&&mode!="rgb");
      var d=l.Items;
      if(mode=="test"||mode=="rgb"){
          l.Restore(oral);l.Set(6,5700,false);l.Set(7,-7,false);l.Set(8,8,false);
          foreach(var b in new[]{new byte[]{50,50,50},new byte[]{85,50,50},new byte[]{50,85,50},new byte[]{50,50,85},new byte[]{50,50,50}}) {
             c.Rgb(b);Sample(l,String.Join(",",b));
          }
          var rx=l.graph.ReadReceiveCounters();
          Console.WriteLine("RX "+rx.Frames+" bad="+rx.Rejected+" maxGapMs="+1000*rx.MaxInterFrameGapSeconds);
      }
      if(mode=="set"||mode=="test"){
          for(int i=0;i<9;i++)l.Set(i,desired[i],false);
          c.Rgb(test);
      }
      if(mode=="reset"){l.Restore(oral);c.Rgb(new byte[]{50,50,50});}
      if(mode=="test"||mode=="reset"||mode=="set"||mode=="rgb"){
          for(int i=0;i<30;i++){Thread.Sleep(150);f=Client.FlagsOf(c.Status());if((f&0x58)==64)break;}
      }
      foreach(var v in d)l.Read(v);rgb=c.Rgb(null);
      Console.WriteLine("values "+String.Join(" ",d.Select(v=>v.Label+"="+v.Raw+(v.Auto?"Auto":"")))+" RGB="+String.Join(",",rgb)+" flags="+f);
      if((f&24)!=0)return 3;
      if(mode=="test"||mode=="set"||mode=="verify"){
        if((f&64)==0 || (mode=="verify"&&(f&32)==0)||!desired.SequenceEqual(d.Select(v=>v.Raw))||d[6].Auto||d[7].Auto||!test.SequenceEqual(rgb))return 4;
      }
      if(mode=="reset"&&(d[6].Auto==oral||(oral&&d[6].Raw!=5700)||!d[7].Auto||d.Take(6).Any(v=>v.Raw!=v.Default)||rgb.Any(b=>b!=50)||(f&64)==0))return 5;
    }
    Console.WriteLine("PASS "+mode);
   } return 0;
  }catch(Exception e){Console.WriteLine(e);return 1;}
 }
}
