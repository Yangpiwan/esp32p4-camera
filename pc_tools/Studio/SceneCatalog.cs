// 场景选择只预读对应的应用镜像。选择后须核对版本并确认，才会通过 J15 写入。
// 固定清单用于本次配套检查。其它批次仍可从文件选择器打开，由工程人员核对来源。
using System;
using System.Collections.Generic;
using System.IO;
using System.Windows.Controls;
internal partial class Desk {
    static readonly string[] SceneIds={"base","dental","detail","face"};
    static readonly string[] SceneNames={"ECO5 基线","口内标准","口内细节","面部观察"};
    static readonly string[] SceneFiles={"01_ECO5_Reference_v1.7.1.bin","02_220D_Standard_v1.7.1.bin","03_220D_Detail_v1.7.1.bin","04_Face_Observation_v1.7.1.bin"};
    static readonly Dictionary<string,string> SceneHashes=new Dictionary<string,string>{
        {"base","A50AC91288F57F2FD86563BB7AA046EFA6CA0F0AAEDDB06D54CC683CE56E9CF4"},
        {"dental","6043C4394A3508AD3083B9D03802232B12A36DC826F14B41C3767180EAB3954B"},
        {"detail","40F67753CFB8D40AAA92AA62F91F9CA7176CF07113B7330F58638D7A4A6615C6"},
        {"face","4482D21B4863314D0AEA1BDB05645C2C08F4D93601312DA54E45A2DCE01F34D9"}
    };
    // 50 Hz 是现有的 v1.7.1，60 Hz 是仅改变 AGC 市电频率的独立构建。
    static readonly string[] SixtyHashes={
        "9E74177352DBCB1F4D4C2BCA2DC8DA7953C530C48F575A0E0B23FBC0CEF1D254",
        "E0A170E012FBE24BEAFE0D3BF6057FFC25F728F35610EB232B429C5BD0A05749",
        "F75D3ECC1ED045DF32B5285F64519CDF796C786B34756C9FEC7A387C0C1BFC79",
        "B07B608EDF1A865A6003C361CB3C7BB090EDCC904B986EB8BA9C4518AF0478DA"};
    const string Build50="sc2336-j15-v1.7.1-",Build60="sc2336-j15-v1.7.1f60-";
    // 口内标准的测温版和 ISP 版都只有 50 Hz。保留前八份镜像供同机切换。
    const string ThermalId="sc2336-j15-v1.7.2-dental";
    const string ThermalFile="05_220D_Temperature_v1.7.2.bin";
    const string ThermalHash="95F095C48B407D520AFBFA1167296CDE87AC63633EC28ACC049BDDE0DE65140F";
    const string IspId="sc2336-j15-v1.7.3-dental";
    const string IspFile="06_220D_ISP_v1.7.3.bin";
    const string IspHash="CB885E077D32A377DCFE12F70909FAB43C46003633CEA4E8C3C5E833F71FA93F";
    // SDK 场景提供两个独立版本，50/60 Hz 使用同一场景项和不同镜像。
    const string Sdk50Id="sc2336-j15-v1.7.4-dental";
    const string Sdk60Id="sc2336-j15-v1.7.4f60-dental";
    const string Sdk50File="07_220D_SDK_v1.7.4.bin";
    const string Sdk60File="07_220D_SDK_v1.7.4f60.bin";
    const string Sdk50Hash="52830C16D284F1BF64AD861C10BBAA229C9900161D6DA7AD5AFED1EC43B3AA53";
    const string Sdk60Hash="18DCE1C8C246E5F4956DF2ECBFF6E63F8977C787AB5FBFD6AE13C98A6A1CC132";
    bool Fixed50Hz{
        get{
            int selectedIndex=Find<ComboBox>("catalog").SelectedIndex;
            return selectedIndex==SceneIds.Length+1 || selectedIndex==SceneIds.Length+2;
        }
    }
    // 以经典 EXE 或界面 DLL 所在位置确定唯一目录。缺失时不向旧交付包回退。
    static string FirmwareDirectory(){
#if CLASSIC_OFFLINE
        // 离线 UI 测试编译到测试副本的 04_Test，固件与它同级。
        return Path.GetFullPath(Path.Combine(here,"..","01_Firmware"));
#else
        if(String.Equals(Path.GetFileName(here),"02_PC",StringComparison.OrdinalIgnoreCase))
            return Path.GetFullPath(Path.Combine(here,"..","01_Firmware"));
        return Path.Combine(here,"SC2336_Current","01_Firmware");
#endif
    }
    static int SceneIndex(string ver){
        if(ver==ThermalId)return SceneIds.Length;
        if(ver==IspId)return SceneIds.Length+1;
        if(ver==Sdk50Id||ver==Sdk60Id)return SceneIds.Length+2;
        for(int i=0;i<SceneIds.Length;i++)
            if(ver==Build50+SceneIds[i]||ver==Build60+SceneIds[i])return i;
        return -1;
    }
    static bool KnownScene(string ver){return SceneIndex(ver)>=0;}
    static bool Uses60Hz(string ver){return ver==Sdk60Id || (ver!=null && ver.StartsWith(Build60));}
    static string SceneDigest(string ver){
        if(ver==ThermalId)return ThermalHash;
        if(ver==IspId)return IspHash;
        if(ver==Sdk50Id)return Sdk50Hash;
        if(ver==Sdk60Id)return Sdk60Hash;
        int i=SceneIndex(ver);
        if(i<0)throw new InvalidDataException("未识别的场景固件。");
        return ver.StartsWith(Build60)?SixtyHashes[i]:SceneHashes[SceneIds[i]];
    }
    static string HzLabel(string ver){
        return !KnownScene(ver)?"未识别":(Uses60Hz(ver)?"60":"50")+" Hz · 自动曝光防闪烁";
    }
    static string SceneLabel(string ver){
        int i=SceneIndex(ver);
        if(ver==ThermalId)return "口内标准 · P4 测温   /   v1.7.2 · 50 Hz";
        if(ver==IspId)return "口内标准 · ISP + 测温   /   v1.7.3 · 50 Hz";
        if(ver==Sdk50Id)return "口内标准 · SDK + 测温   /   v1.7.4 · 50 Hz";
        if(ver==Sdk60Id)return "口内标准 · SDK + 测温   /   v1.7.4f60 · 60 Hz";
        return i<0?(ver??"未读取"):SceneNames[i]+"   /   "+(ver.StartsWith(Build60)?"v1.7.1f60 · 60 Hz":"v1.7.1 · 50 Hz");
    }
    bool preparing;
    void PrepareCatalog(string was){
        preparing=true;
        Find<ComboBox>("catalog").SelectedIndex=SceneIndex(was)+1;
        Find<ComboBox>("selectHz").SelectedIndex=KnownScene(was)&&Uses60Hz(was)?1:0;
        preparing=false;
        SelectScene();
    }
    void SetupCatalog(){
        var list=Find<ComboBox>("catalog");
        list.Items.Add("请选择场景");
        foreach(string name in SceneNames)list.Items.Add(name);
        list.Items.Add("口内标准 · P4 测温 v1.7.2");
        list.Items.Add("口内标准 · ISP + P4 测温 v1.7.3");
        list.Items.Add("口内标准 · SDK + P4 测温 v1.7.4");
        list.SelectedIndex=0;
        list.SelectionChanged+=delegate{SelectScene();};
        Find<ComboBox>("selectHz").SelectionChanged+=delegate{SelectScene();};
    }
    void SelectScene(){
        if(preparing||busy||checking)return;
        int index=Find<ComboBox>("catalog").SelectedIndex-1;
        bool sixty=Find<ComboBox>("selectHz").SelectedIndex==1;
        T("freqHelp").Text=sixty?"60 Hz 工程版仅经过离线测试。需确认升级并重启，在自动曝光下验证。":
            "50 Hz 配套固件。频率在自动曝光下起作用，切换需确认升级并重启。";
        if(index<0){
            image=null;selected=null;
            T("package").Text="选择配套的 SC2336 应用固件（.bin）";
            T("hash").Text="会检查型号、版本和文件完整性。";T("hash").ToolTip=null;
            Report(0,"等待选择固件");Buttons();return;
        }
        string dir=FirmwareDirectory();
        if(index==SceneIds.Length+2){
            SelectImage(Path.Combine(dir,sixty?Sdk60File:Sdk50File),sixty?Sdk60Id:Sdk50Id);
            return;
        }
        if(Fixed50Hz){
            preparing=true;
            try{Find<ComboBox>("selectHz").SelectedIndex=0;}
            finally{preparing=false;}
            bool isp=index==SceneIds.Length+1;
            T("freqHelp").Text=isp?"相机端 ISP 验证版 · 50 Hz，支持 P4 测温。检查 JPEG 原图时请关闭电脑网纹抑制。":
                "P4 片内测温验证版 · 仅 50 Hz。网纹抑制由电脑完成，原图参数沿用口内标准。";
            SelectImage(Path.Combine(dir,isp?IspFile:ThermalFile),isp?IspId:ThermalId);
            return;
        }
        string file=sixty?SceneFiles[index].Replace("v1.7.1.","v1.7.1f60."):SceneFiles[index];
        SelectImage(Path.Combine(dir,file),(sixty?Build60:Build50)+SceneIds[index]);
    }
}
