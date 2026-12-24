/**
 * @file  AssistTests.cs
 * @brief 用合成的 KEY1 包检查助手读数与提示。
 *
 * 【新人导读】运行入口是 AssistTests.Main。模拟连接只允许读取指定状态，控件在内存中创建，不打开预览。
 */
using System;
using System.IO;
using System.Drawing;

sealed class AssistPacket : IPhotoWire {
    public string Serial { get { return "SC2336-ED6325"; } }
    public uint Word=0xffff0321, Flags=0x348020, Boot=55;
    /** @brief 构造 96 字节的模拟 KEY1 包，复现帧序号回绕和断流时的字段变化。 */
    public void Transfer(byte code, ushort value, ushort index, byte[] data) {
        if (code != 0x66 || data.Length != 96) throw new Exception("出现额外 USB 命令");
        Action<int,uint> put=(n,v)=>Buffer.BlockCopy(BitConverter.GetBytes(v),0,data,n,4);
        put(0,0x31554353); put(4,22); put(8,0x32565750); put(20,Word); put(24,0x3159454b);
        put(28,Flags); put(60,Boot); put(92,PhotoStatus.Crc32(data,92));
    }
}
static class AssistTests {
    /** @brief 断言失败时用 tag 标记发生偏差的步骤。 */
    static void Require(bool condition,string tag) { if(!condition)throw new Exception(tag); }
    /** @brief 在已创建的控件中查找预期文本，验证界面实际渲染结果。 */
    static bool Contains(AssistWindow win,string text) {
        foreach(System.Windows.Forms.Control c in win.Controls)if(c.Text.Contains(text))return true;
        return false;
    }
    /** @brief 检查状态解析、峰值清空、断线提示及增强命令。成功返回 0，异常返回 1。 */
    [STAThread]
    static int Main() {
        try {
            var wire=new AssistPacket();
            var first=new PhotoStatus(wire);
            var field=typeof(PhotoStatus).GetField("AssistWord");
            Require(field!=null && (uint)field.GetValue(first)==wire.Word,"KEY1 偏移 20 的中心纹理字段未读取");
            wire.Word=0x80000064;
            Require(first.ToString()==new PhotoStatus(wire).ToString(),"纹理采样影响控制台状态输出");
            Console.WriteLine("PASS KEY1 offset 20 and stable CLI");
            var model=new AssistModel();
            model.Update(first,0);
            Require(model.Peak==801 && model.Conflicts==255 && !model.Warning,"初始值或冲突解码");
            model.Update(new PhotoStatus(wire),100);
            Require(model.Peak==801 && model.Score==100 && model.Percent==12 && model.Warning,"序号或冲突回绕");
            model.Update(new PhotoStatus(wire),2500);
            Require(!model.Valid && model.Peak==0,"停流仍显示旧值");
            wire.Word=0x81000100; model.Update(new PhotoStatus(wire),3000);
            Require(model.Valid && model.Peak==256,"重新取样");
            wire.Flags=0xffa020; model.Update(new PhotoStatus(wire),3100);
            Require(!model.Valid && model.Peak==0,"增强误用旧样本");
            wire.Word=0x8200000a; model.Update(new PhotoStatus(wire),3300);
            Require(model.Valid && model.Peak==10,"增强后新样本");
            wire.Flags=0x348020; wire.Word=0x83000009; model.Update(new PhotoStatus(wire),3500);
            Require(model.Peak==9,"恢复时未重置");
            wire.Boot++;wire.Word=0x83000002; model.Update(new PhotoStatus(wire),3550);
            Require(model.Peak==2 && !model.Warning,"启动号变化未重置");
            wire.Word=0; model.Update(new PhotoStatus(wire),3600);
            Require(!model.Valid && model.Peak==0,"无效值");
            // 每 100 毫秒给一个新序号，首个高分移出 8 秒窗口后，峰值应回落到 20。
            for(int i=0;i<110;i++) {
                wire.Word=0x80000000u | ((uint)i<<24) | (i==0?500u:20u);
                model.Update(new PhotoStatus(wire),3700+i*100);
            }
            Require(model.Peak==20,"过期峰值未清");
            Console.WriteLine("PASS peak, reset, stale samples, conflicts");
            using(var win=new AssistWindow(".")) {
                wire.Flags=0xffa024; wire.Word=0x80000042;
                win.Publish(new PhotoStatus(wire),1,null,null);win.Render();
                Require(win.TopMost && Contains(win,"已连接") && Contains(win,"增强开启") && Contains(win,"255 / 255") &&
                    Contains(win,"当前 66") && Contains(win,"灯控指令    开"),"增强时窗体状态不完整");
                wire.Word=0x81010021;
                win.Publish(new PhotoStatus(wire),1,"照片已确认",null);win.Render();
                Require(Contains(win,"50%") && Contains(win,"双键冲突") && Contains(win,"照片已确认"),"冲突或百分比丢失");
                win.Publish(null,1,null,"断线模拟");win.Render();
                Require(Contains(win,"等待重连") && !Contains(win,"50%") && !Contains(win,"已连接"),"断线仍显示有效");
                win.Publish(new PhotoStatus(wire),2,null,null);win.Render();
                Require(!Contains(win,"双键冲突") && Contains(win,"100%"),"重连仍使用上次参考");
            }
            var sim=new SimBoard(".",new byte[4]) { ExtraFlags=0x00348000,ClarityReply=0x01ffa000 };
            var after=PhotoProtocol.TestClarity(sim,new PhotoStatus(sim));
            Require(after.ClarityOn && after.Sharpness==255 && sim.Writes==1,"模拟满档增强兼容性");
            Console.WriteLine("PASS window render, disconnect, auto-reconnect, clarity 255, no device access");
            return 0;
        } catch(Exception ex) { Console.Error.WriteLine(ex.Message);return 1; }
    }
}



