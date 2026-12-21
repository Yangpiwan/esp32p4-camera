using System;
using System.IO;
using System.Diagnostics;
// 只连接已核实序号的 J15。输出设备自己给出的运行版本、试用状态和速率。
class BoardProbe {
 public static int Main(string[] args) {
  try{
   using(var l=new WindowsLink(true)){
    var c=new Client(l);var v=c.Status();
    Console.WriteLine("J15 speed={0} version={1} state={2} health={3} elf={4}",l.Speed,Client.VersionOf(v),Client.StateOf(v),Client.FlagsOf(v),BitConverter.ToString(v,56,32).Replace("-",""));
    return 0;
   }
  }catch(Exception ex){Console.Error.WriteLine(ex);return 1;}
 }
}
