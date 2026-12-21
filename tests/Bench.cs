// 仅工程台试验用。中断、拒绝试运行、正常升级均走真实传输，随后重新查询固件身份。
using System;
using System.IO;
using System.Diagnostics;
using System.Threading;

class Bench {
 static int Main(string[] args){
  var clock=Stopwatch.StartNew();
  Action<string> log=s=>Console.WriteLine(clock.ElapsedMilliseconds+" ms  "+s);
  try{
   if(args.Length==0)return Lens.Inspect(log)?0:1;
   if(args.Length!=3 || args[0]!="ED6325"||Array.IndexOf(new[]{"abort","reject","upgrade","timeout"},args[1])<0)return 2;
   string mode=args[1];byte[] b=File.ReadAllBytes(args[2]);
   using(var wire=new WindowsLink()){
    var client=new Client(wire);
    string before=Client.VersionOf(client.Status());
    log("High speed="+wire.Speed+" from "+before+" to "+Client.ImageName(b)+" "+mode);
    int old=-1;
    client.Changed=(pct,s)=>{if(pct/10!=old||pct>76){log(pct+" "+s);old=pct/10;}
      if(mode=="abort"&&pct>=36)throw new OperationCanceledException("abort");
      if(mode=="timeout"&&pct==90)throw new OperationCanceledException("timeout");};
    try{
     client.Update(b,delegate{return mode!="reject"&&Lens.Inspect(log);});
     if(mode!="upgrade")throw new Exception("unexpected acceptance");
    }catch(Exception e){
     if(!((mode=="abort"&&e.Message=="abort")||(mode=="reject"&&e.Message=="REVERT requested")||
           (mode=="timeout"&&e.Message=="timeout")))throw;
     log(e.Message); if(mode=="timeout")Thread.Sleep(122000);
     wire.Reconnect();
    }
    var end=client.Status();string current=Client.VersionOf(end);
    log("after "+current+" flags="+Client.FlagsOf(end)+" state="+Client.StateOf(end));
    if(current!=(mode=="upgrade"?Client.ImageName(b):before)||Client.StateOf(end)!=0||!Lens.Inspect(log))return 3;
    log("PASS "+mode);
   }return 0;
  }catch(Exception e){Console.Error.WriteLine(e);return 1;}
 }
}
