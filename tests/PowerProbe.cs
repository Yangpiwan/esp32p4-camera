// 仅用于 J15 工程验收。镜头出图时连续读 ADC 状态，未连接检测板不应生成数值或新记录。
using System;
using System.Linq;
using System.Threading;
class PowerProbe {
    [STAThread] static int Main(string[] args){
        if(args.Length!=3||args[0]!="ED6325")return 2;
        try{
            using(var w=new WindowsLink(true))
            using(var l=new Lens()){
                var c=new Client(w);
                var st=c.Status();
                string version=Client.VersionOf(st);
                Console.WriteLine(DateTime.Now.ToString("s")+" "+version+" flags="+Client.FlagsOf(st));
                if(version!="sc2336-j15-v1.7.3-"+args[1]||Client.StateOf(st)!=0||(Client.FlagsOf(st)&1024)==0)throw new Exception("version");
                if(!w.UsesPreviewControl)throw new Exception("expected EP0 control");
                Console.WriteLine("EP0 preview controls");
                l.Start(false);
                if(l.Items.Length!=9)throw new Exception("dials");
                Console.WriteLine(String.Join(" ",l.Items.Select(i=>i.Label+"="+i.Raw+(i.Auto?"Auto":"")))+" RGB="+String.Join(",",c.Rgb(null)));
                int times=int.Parse(args[2]);
                for(int i=0;i<times;i++){
                    Thread.Sleep(255);
                    var p=c.Supply(0);
                    if(i==0||i+1==times)Console.WriteLine("LIVE "+String.Join(",",p));
                    if(p[1]!=1||p[2]!=1||p[3]!=0||p[4]!=0||p.Skip(5).Take(10).Any(z=>z!=0)||p[15]>1500)
                        throw new Exception("expected calibrated ADC, no board, no history");
                }
                if(c.Supply(1)[1]!=6||c.Supply(uint.MaxValue)[1]!=6)throw new Exception("missing key");
                var rx=l.graph.ReadReceiveCounters();
                Console.WriteLine("RX="+rx.Frames+" rejected="+rx.Rejected+" longestGapMs="+1000*rx.MaxInterFrameGapSeconds);
                if(rx.Frames<times*5||rx.Rejected!=0||c.Rgb(null).Length!=3)throw new Exception("rx");
                Console.WriteLine("PASS "+times+" live replies; no frontend; no voltage/current published; unknown sequences rejected");
                return 0;
            }
        }catch(Exception ex){Console.WriteLine(ex);return 1;}
    }
}
