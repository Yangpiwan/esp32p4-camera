// 读取实际交付的 EXE 或界面 DLL，构造两个窗口但不显示，避免触发相机和 USB 初始化。
using System;
using System.IO;
using System.Reflection;
using System.Collections.Generic;
using System.Windows;
using System.Windows.Controls;
class CheckInstalled {
    [STAThread] static int Main(string[] args) {
        try {
            var library=Assembly.LoadFrom(args[0]);
            var app=new Application();
            var t=library.GetType("Desk",true);
            var desk=Activator.CreateInstance(t,true);
            const BindingFlags instance=BindingFlags.NonPublic|BindingFlags.Instance;
            const BindingFlags stat=BindingFlags.NonPublic|BindingFlags.Static;
            var main=(Window)t.GetField("win",instance).GetValue(desk);
            var props=(Window)t.GetField("props",instance).GetValue(desk);
            if(library.GetName().Version.ToString()!="2.4.3.0"||((Menu)main.FindName("mainMenu")).Items.Count!=6||
                ((TabControl)props.FindName("tabs")).Items.Count!=3||((Button)props.FindName("usbStart")).IsEnabled||
                main.IsLoaded||props.IsLoaded||main.FindName("native")!=null)throw new Exception("Unexpected UI");
            if(((MenuItem)main.FindName("gridFilter")).IsChecked || !main.Title.Contains("相机原图"))throw new Exception("Original preview required");
            var tabs=(TabControl)props.FindName("tabs");
            tabs.SelectedIndex=1;
            if(((Button)props.FindName("reset")).Visibility!=Visibility.Collapsed||props.FindName("fit")==null||
                main.FindName("grayRegion")==null)throw new Exception("Unexpected F3 controls");
            tabs.SelectedIndex=0;
            if(((Button)props.FindName("reset")).Visibility!=Visibility.Visible)throw new Exception("Missing defaults");
            // 让正式 EXE 通过场景目录解析，不允许仅检查显式传入的目录而放过其他路径。
            string expectedFolder=Path.GetFullPath(args[1]).TrimEnd(Path.DirectorySeparatorChar);
            string actualFolder=(string)t.GetMethod("FirmwareDirectory",stat).Invoke(null,null);
            if(!String.Equals(actualFolder,expectedFolder,StringComparison.OrdinalIgnoreCase))
                throw new Exception("Wrong catalog path: "+actualFolder+" expected "+expectedFolder);
            Console.WriteLine("Firmware path "+actualFolder);
            // 保留旧版经典 EXE 的十镜像验收。含 SDK 目录的构建须同时交付 50 和 60 Hz。
            bool sdk=t.GetField("Sdk50Id",stat)!=null;
            if(((ComboBox)main.FindName("catalog")).Items.Count!=(sdk?8:7))throw new Exception("Unexpected catalog entries");
            var versions=new HashSet<string>();
            foreach(string path in Directory.GetFiles(actualFolder,"*.bin")){
                byte[] blob=File.ReadAllBytes(path);
                string ver=(string)library.GetType("Client",true).GetMethod("ImageName").Invoke(null,new object[]{blob});
                t.GetMethod("PrepareCatalog",instance).Invoke(desk,new object[]{ver});
                byte[] loaded=(byte[])t.GetField("image",instance).GetValue(desk);
                if((string)t.GetField("selected",instance).GetValue(desk)!=ver || loaded==null ||
                    !System.Linq.Enumerable.SequenceEqual(blob,loaded))throw new Exception("Image not loaded by catalog: "+path);
                bool fixed50=ver=="sc2336-j15-v1.7.2-dental"||ver=="sc2336-j15-v1.7.3-dental";
                var hz=(ComboBox)main.FindName("selectHz");
                if(hz.IsEnabled==fixed50||hz.SelectedIndex!=(ver.Contains("f60-")?1:0))throw new Exception("Wrong frequency: "+ver);
                Console.WriteLine("PASS "+ver);
                if(!versions.Add(ver))throw new Exception("Duplicate image version "+ver);
            }
            var flags=t.GetMethod("ReadTemperature",instance);
            if(flags==null)throw new Exception("no thermal decoder");
            flags.Invoke(desk,new object[]{0xA11ABF67u});
            if(!((TextBlock)main.FindName("dieTemp")).Text.Contains("42"+System.Globalization.CultureInfo.CurrentCulture.NumberFormat.NumberDecimalSeparator+"7"))throw new Exception("temperature wrong");
            if(versions.Count!=(sdk?12:10)||sdk&&(!versions.Contains("sc2336-j15-v1.7.4-dental")||
                !versions.Contains("sc2336-j15-v1.7.4f60-dental")))throw new Exception("Incomplete firmware collection");
            Console.WriteLine("PASS SC2336 Classic v2.4.3 "+Path.GetFileName(args[0])+" original default, 6 menus, 3 tabs, temperature, "+versions.Count+" APP images. No window loaded or camera opened.");
            return 0;
        }catch(Exception ex){Console.Error.WriteLine(ex);return 1;}
    }
}
