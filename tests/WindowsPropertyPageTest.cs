// 仅在本进程的隐藏 Form 内加载源筛选器提供的原生 DirectShow 属性页。
// --output 全新目录 默认只读。--exercise 测手动基准、自动框应用、清晰度和取景滑条并恢复。
// --live 改测 8300 K、-10、低亮度、颜色和 1° 旋转。原窗自动更新单独判定，重开后读对不能替代。
// --defaults 实际点击原生两页的默认值，比较点击前后的驱动模式、值及页面开关。只在测试时写非默认值。
// 编译参数 /platform:x86 /define:STUDIO,SC2336_TEST_CONTROLS，链接 NativeUvcCore、NativeDeviceDiagnostics、
// NativeFrameSampler 和 sdk/uvc/StandardControls 源码。只开实收图表，不启动 AMCAP、渲染窗口或写图像。
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Windows.Forms;
using SC2336.Uvc;

static class FramePump
{
    // STUDIO 回调只需 NativeCapture 自带的收帧计数。此处不持有图像。
    public static void Capture(IntPtr p,int n) {}
}

[ComVisible(true),Guid("B196B28C-BAB4-101A-B69C-00AA00341D07"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface IPropertyPageSite
{
    [PreserveSig] int OnStatusChange(uint status);
    [PreserveSig] int GetLocaleID(out uint locale);
    [PreserveSig] int GetPageContainer(out IntPtr container);
    [PreserveSig] int TranslateAccelerator(IntPtr message);
}
[ComVisible(true),ClassInterface(ClassInterfaceType.None)]
public sealed class PageSite : IPropertyPageSite
{
    public uint Status;
    public int OnStatusChange(uint flags) { Status=flags;return 0; }
    public int GetLocaleID(out uint locale) { locale=(uint)CultureInfo.CurrentUICulture.LCID;return 0; }
    public int GetPageContainer(out IntPtr container) { container=IntPtr.Zero;return unchecked((int)0x80004002); }
    public int TranslateAccelerator(IntPtr message) { return 1; }
}

static class WindowsPropertyPageTest
{
    const string Board=@"USB\VID_303A&PID_8000\SC2336-ED6325";
    const ControlId Wb=ControlId.WhiteBalance,Ae=ControlId.Exposure,Sharp=ControlId.Sharpness;
    const ControlId Zoom=ControlId.Zoom,Roll=ControlId.Roll;
    static readonly Stopwatch clock=Stopwatch.StartNew();
    static readonly List<object> events=new List<object>();
    static readonly List<string> errors=new List<string>(),cleanup=new List<string>();
    static readonly Dictionary<ControlId,Guid> pages=new Dictionary<ControlId,Guid>();
    static readonly Dictionary<ControlId,ControlReading> initial=new Dictionary<ControlId,ControlReading>();
    static readonly List<string> stale=new List<string>();
    static readonly Dictionary<string,object> liveResults=Obj();
    static readonly List<string> liveFailures=new List<string>();
    static readonly IntPtr zero=IntPtr.Zero;
    static bool initialLight,exercise,live,defaults,attempted,ptzAttempted,restored;
    static PowerLineFrequency initialFrequency;
    static volatile bool cancelled;
    static string output;
    static NativeCapture graph;
    static StandardControls sdk;
    static StreamWriter log;

    [StructLayout(LayoutKind.Sequential)] struct Rect { public int left,top,right,bottom; }
    [StructLayout(LayoutKind.Sequential)] struct Uuids { public uint count;public IntPtr values; }
    [StructLayout(LayoutKind.Sequential)] struct Info
    {
        public uint size;
        public IntPtr title;
        public int width,height;
        public IntPtr doc,help;
        public uint helpContext;
    }
    [ComImport,Guid("B196B28B-BAB4-101A-B69C-00AA00341D07"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface ISpecifyPropertyPages { [PreserveSig] int GetPages(out Uuids list); }
    [ComImport,Guid("B196B28D-BAB4-101A-B69C-00AA00341D07"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IPropertyPage
    {
        [PreserveSig] int SetPageSite([MarshalAs(UnmanagedType.Interface)] IPropertyPageSite site);
        [PreserveSig] int Activate(IntPtr parent,ref Rect area,int modal);
        [PreserveSig] int Deactivate();
        [PreserveSig] int GetPageInfo(ref Info data);
        [PreserveSig] int SetObjects(uint count,IntPtr array);
        [PreserveSig] int Show(int command);
        [PreserveSig] int Move(ref Rect area);
        [PreserveSig] int IsPageDirty();
        [PreserveSig] int Apply();
        [PreserveSig] int Help(IntPtr directory);
        [PreserveSig] int TranslateAccelerator(IntPtr message);
    }
    [DllImport("ole32.dll")] static extern int CoCreateInstance(ref Guid clsid,IntPtr outer,uint contexts,ref Guid iid,
        [MarshalAs(UnmanagedType.Interface)] out IPropertyPage page);
    [DllImport("cfgmgr32.dll",CharSet=CharSet.Unicode,ExactSpelling=true)]
    static extern uint CM_Locate_DevNodeW(out uint node,string id,uint flags);
    [DllImport("cfgmgr32.dll",ExactSpelling=true)]
    static extern uint CM_Get_Parent(out uint parent,uint node,uint flags);
    [DllImport("cfgmgr32.dll",CharSet=CharSet.Unicode,ExactSpelling=true)]
    static extern uint CM_Get_Device_IDW(uint node,StringBuilder id,uint size,uint flags);
    [DllImport("kernel32.dll")] static extern uint GetCurrentThreadId();
    [DllImport("kernel32.dll")] static extern uint GetCurrentProcessId();
    delegate bool EnumCallback(IntPtr hwnd,IntPtr param);
    [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr root,EnumCallback callback,IntPtr param);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd,out uint pid);
    [DllImport("user32.dll")] static extern bool IsChild(IntPtr root,IntPtr hwnd);
    [DllImport("user32.dll")] static extern bool IsWindowEnabled(IntPtr hwnd);
    [DllImport("user32.dll")] static extern IntPtr GetParent(IntPtr hwnd);
    [DllImport("user32.dll")] static extern int GetDlgCtrlID(IntPtr hwnd);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr hwnd,out Rect rect);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr hwnd,StringBuilder text,int capacity);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetWindowText(IntPtr hwnd,StringBuilder text,int capacity);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetWindowLong(IntPtr hwnd,int index);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern IntPtr SendMessage(IntPtr hwnd,int message,IntPtr wParam,IntPtr lParam);

    static Dictionary<string,object> Obj(params object[] pairs) { return NativeJson.Object(pairs); }
    static void Record(string action,object data)
    {
        var item=Obj("utc",DateTime.UtcNow.ToString("o"),"ms",clock.ElapsedMilliseconds,"action",action,"data",data);
        events.Add(item);
        log.WriteLine(NativeJson.Encode(item));
    }
    static void Check(int hr,string action)
    {
        if(hr!=0)throw new COMException(action+" HRESULT 0x"+hr.ToString("X8"),hr);
    }
    static void Guard()
    {
        if(cancelled)throw new OperationCanceledException("Cancelled");
        foreach(var p in Process.GetProcesses())using(p)
            if(p.ProcessName.StartsWith("amcap",StringComparison.OrdinalIgnoreCase))
                throw new IOException("AMCAP is running. Close it before testing.");
    }
    static NativeDevice Select(List<NativeDevice> devices)
    {
        var matches=devices.FindAll(d=>d.IsP4x);
        if(matches.Count!=1)throw new IOException("Expected exactly one P4 camera.");
        var target=matches[0];
        string[] path=target.Path.Split('#');
        uint node,parent;
        var id=new StringBuilder(512);
        if(path.Length<4 || target.Name.IndexOf("SC2336",StringComparison.OrdinalIgnoreCase)<0 ||
           !String.Equals(path[1],"vid_303a&pid_8000&mi_00",StringComparison.OrdinalIgnoreCase) ||
           CM_Locate_DevNodeW(out node,@"USB\"+path[1]+@"\"+path[2],0)!=0 || CM_Get_Parent(out parent,node,0)!=0 ||
           CM_Get_Device_IDW(parent,id,(uint)id.Capacity,0)!=0 || !String.Equals(id.ToString(),Board,StringComparison.OrdinalIgnoreCase))
            throw new IOException("ED6325 identity mismatch.");
        Record("device",Obj("name",target.Name,"path",target.Path,"parent",id.ToString()));
        return target;
    }
    static void Wait(int ms)
    {
        long deadline=clock.ElapsedMilliseconds+ms;
        do {
            if(cancelled)throw new OperationCanceledException();
            Application.DoEvents();
            string issue=graph.PollError();
            if(!String.IsNullOrEmpty(issue))throw new IOException(issue);
            Thread.Sleep(5);
        } while(clock.ElapsedMilliseconds<deadline);
    }

    // 所有窗口读写只接受本次隐藏 Form 的后代且必须属于当前进程的当前 STA 线程。
    sealed class Child
    {
        public readonly IntPtr root,handle;
        public readonly string kind;
        public readonly int id,style,x,y,height;
        public Child(IntPtr owner,IntPtr hwnd)
        {
            root=owner;handle=hwnd;Ensure();
            Rect rect;
            var buffer=new StringBuilder(256);
            if(!GetWindowRect(handle,out rect) || GetClassName(handle,buffer,buffer.Capacity)==0)
                throw new IOException("Invalid child window");
            id=GetDlgCtrlID(handle);style=GetWindowLong(handle,-16);
            x=rect.left;y=(rect.top+rect.bottom)/2;height=rect.bottom-rect.top;
            kind=buffer.ToString().ToLowerInvariant();
        }
        public void Ensure()
        {
            uint pid;
            if(root==zero || handle==zero || !IsChild(root,handle) ||
               GetWindowThreadProcessId(handle,out pid)!=GetCurrentThreadId() || pid!=GetCurrentProcessId())
                throw new IOException("The child must belong to our own hidden STA form.");
        }
        public string Text {
            get { Ensure();var s=new StringBuilder(512);GetWindowText(handle,s,s.Capacity);return s.ToString(); }
        }
        public bool Enabled { get { Ensure();return IsWindowEnabled(handle); } }
        public bool Slider { get { return kind=="msctls_trackbar32"; } }
        public bool CheckBox { get { return kind=="button" && new[]{2,3,5,6}.Contains(style&15); } }
        public int Send(int msg,int w=0,int l=0)
        {
            Ensure();
            return SendMessage(handle,msg,new IntPtr(w),new IntPtr(l)).ToInt32();
        }
        public object Describe()
        {
            var d=Obj("id",id,"class",kind,"text",Text,"enabled",Enabled,"x",x,"y",y,"height",height,"style",style.ToString("X8"));
            if(Slider) { d["min"]=Send(0x401);d["max"]=Send(0x402);d["pos"]=Send(0x400); }
            if(CheckBox)d["check"]=Send(0xF0);
            return d;
        }
        public void Drag(int pos,int maximum)
        {
            if(!Enabled || !Slider || (style&2)!=0 || Send(0x401)!=0 || Send(0x402)!=maximum || pos<0 || pos>maximum)
                throw new IOException("Unexpected trackbar range or position.");
            var owner=new Child(root,GetParent(handle));
            Send(0x405,1,pos); // TBM_SETPOS 不会通知父窗口，补发同一控件的 WM_HSCROLL。
            foreach(int action in new[]{5,4,8}) {
                owner.Ensure();Ensure();
                if(GetParent(handle)!=owner.handle)throw new IOException("Trackbar parent changed");
                SendMessage(owner.handle,0x114,new IntPtr(action==8 ? 8 : action|(pos<<16)),handle);
            }
        }
    }

    sealed class Row
    {
        public Child label,number,slider,toggle;
        public object Describe()
        {
            return Obj("label",label.Describe(),"number",number.Describe(),"slider",slider.Describe(),
                       "checkbox",toggle==null?null:toggle.Describe());
        }
    }
    // 按属性名称和同一行的唯一控件识别，避免使用特定 Windows 语言环境下猜测的 ID。
    static Row FindRow(List<Child> items,ControlId id)
    {
        string[] keys=id==Zoom ? new[]{"zoom","缩放","縮放"} : id==Roll ? new[]{"roll","滚动","滾動","旋转","旋轉"} :
            id==Sharp ? new[]{"sharpness","清晰度","锐度","锐利度","清晰","鮮明度","銳利度"} :
            id==Wb ? new[]{"whitebalance","白平衡","白色平衡","色温","色溫"} : new[]{"exposure","曝光"};
        foreach(var label in items.Where(c=>c.kind=="static")) {
            string title=label.Text.ToLowerInvariant().Replace("&","").Replace(" ","").Trim();
            if(!keys.Any(k=>title.StartsWith(k)) || title.Contains("优先") || title.Contains("priority"))continue;
            var peers=items.Where(c=>c.x>label.x && GetParent(c.handle)==GetParent(label.handle) &&
                                 Math.Abs(c.y-label.y)<=Math.Max(5,Math.Max(c.height,label.height)*2/3)).ToList();
            var bar=peers.Where(c=>c.Slider).ToList();
            var edit=peers.Where(c=>c.kind=="edit").ToList();
            if(edit.Count==0)edit=peers.Where(c=>{int n;return c.kind=="static" && Int32.TryParse(c.Text,out n);}).ToList();
            var box=peers.Where(c=>c.CheckBox).ToList();
            bool hasAuto=id==Wb || id==Ae;
            if(bar.Count==1 && edit.Count==1 && (!hasAuto || box.Count==1))
                return new Row {label=label,slider=bar[0],number=edit[0],toggle=hasAuto?box[0]:null};
        }
        return null;
    }
    static List<Guid> GetPages()
    {
        Uuids data;
        Check(((ISpecifyPropertyPages)graph.ControlSource).GetPages(out data),"ISpecifyPropertyPages.GetPages");
        try {
            if(data.count==0 || data.count>32 || data.values==zero)throw new IOException("No valid pages.");
            var result=new List<Guid>();
            for(int i=0;i<data.count;i++)
                result.Add((Guid)Marshal.PtrToStructure(IntPtr.Add(data.values,i*16),typeof(Guid)));
            Record("property_pages",result.Select(v=>v.ToString()).ToList());
            return result;
        } finally { Marshal.FreeCoTaskMem(data.values); }
    }
    static void ReleasePage(string label,Func<int> call)
    {
        try { Check(call(),label); } catch(Exception e) { cleanup.Add(label+" "+e.Message); }
    }
    // 子窗口按页重建。RCW 所在的源图表保持运行，SetObjects 只传入当前源的一项 IUnknown 指针。
    static void WithPage(Guid clsid,Action<List<Child>,IPropertyPage,PageSite> visit)
    {
        using(var host=new Form { ShowInTaskbar=false,ClientSize=new Size(1200,1000) }) {
            var site=new PageSite();
            Guid iid=typeof(IPropertyPage).GUID;
            IPropertyPage page;
            Check(CoCreateInstance(ref clsid,zero,1,ref iid,out page),"In-process CoCreateInstance "+clsid);
            bool attached=false,connected=false,active=false;
            try {
                Check(page.SetPageSite(site),"SetPageSite");attached=true;
                IntPtr source=Marshal.GetIUnknownForObject(graph.ControlSource);
                try {
                    IntPtr slot=Marshal.AllocCoTaskMem(IntPtr.Size);
                    try {
                        Marshal.WriteIntPtr(slot,source);
                        Check(page.SetObjects(1,slot),"SetObjects");connected=true;
                    } finally { Marshal.FreeCoTaskMem(slot); }
                } finally { Marshal.Release(source); }
                var info=new Info{size=(uint)Marshal.SizeOf(typeof(Info))};
                try {
                    Check(page.GetPageInfo(ref info),"GetPageInfo");
                    Record("open",Obj("guid",clsid.ToString(),"title",Marshal.PtrToStringUni(info.title),
                           "width",info.width,"height",info.height));
                } finally {
                    Marshal.FreeCoTaskMem(info.title);Marshal.FreeCoTaskMem(info.doc);Marshal.FreeCoTaskMem(info.help);
                }
                if(info.width<=0 || info.height<=0)throw new IOException("Invalid page size");
                var area=new Rect {right=info.width,bottom=info.height};
                IntPtr root=host.Handle;
                Check(page.Activate(root,ref area,0),"Activate");active=true;
                Check(page.Show(5),"Show child on hidden form");
                Wait(270);
                if(host.Visible)throw new IOException("Expected a hidden host.");
                var windows=new List<IntPtr>();
                EnumChildWindows(root,delegate(IntPtr child,IntPtr unused){windows.Add(child);return true;},zero);
                var children=windows.Select(h=>new Child(root,h)).ToList();
                visit(children,page,site);
            } finally {
                if(active) {
                    ReleasePage("Hide",()=>page.Show(0));
                    ReleasePage("Deactivate",()=>page.Deactivate());
                }
                if(connected)ReleasePage("Disconnect",()=>page.SetObjects(0,zero));
                if(attached)ReleasePage("Detach",()=>page.SetPageSite(null));
                NativeCom.Release(page);
                GC.KeepAlive(site);
            }
        }
    }
    static void Inspect()
    {
        foreach(var guid in GetPages()) {
            WithPage(guid,delegate(List<Child> items,IPropertyPage page,PageSite site) {
                Record("inventory",Obj("guid",guid.ToString(),"children",items.Select(c=>c.Describe()).ToList()));
                foreach(var id in new[]{Wb,Ae,Sharp,Zoom,Roll}) {
                    var row=FindRow(items,id);
                    if(row==null)continue;
                    pages.Add(id,guid);
                    Record("matched",Obj("control",id.ToString(),"guid",guid.ToString(),"row",row.Describe()));
                }
            });
        }
        if(pages.Count!=5 || cleanup.Count>0)throw new IOException("Expected WB, AE, Sharpness, Zoom and Roll rows. Check inventory.");
    }
    // 只把打开的同一页、点击后且尚未 Apply 的 1.8 s、3.5 s 两次读数用作实时判据。
    // 两次均须已离开手动值，勾选、IAM 模式、页面数值同时正确。无法形成对照单列，不能计通过。
    sealed class Follow
    {
        public int changed,matched,samples;
        public bool? afterApply,afterReopen;
        public void Sample(string phase,bool differs,bool ok)
        {
            if(phase=="auto_1800ms" || phase=="auto_3500ms") {
                ++samples;
                if(differs) { ++changed;if(ok)++matched; }
            }
            if(phase=="applied_plus_1s")afterApply=ok;
            if(phase=="reopened_plus_1s")afterReopen=ok;
        }
        public void Finish(ControlId id)
        {
            string reason=samples!=2 ? "incomplete" : changed<2 ? "insufficient_contrast" :
                          matched!=2 ? "display_or_mode_mismatch" : "matched";
            bool pass=reason=="matched";
            var result=Obj("control",id.ToString(),"same_page_passed",pass,"reason",reason,
                "samples",samples,"changed_readings",changed,"display_matches",matched,
                "match_after_apply",afterApply,"match_after_reopen",afterReopen);
            liveResults.Add(id.ToString(),result);
            if(!pass)liveFailures.Add(id+" same page "+reason);
            Record("live_display",result);
        }
    }
    static Follow follow;
    static int liveManual;
    static bool Observe(Row row,ControlId id,string phase,IPropertyPage page,PageSite site,bool auto,int? target)
    {
        // 连续取得 UI 文字和同一源的 IAM.Get 读数。自动值可在两次调用间变化，单次差异不能证明缓存。
        string text=row.number.Text;
        int shown;
        bool parsed=Int32.TryParse(text,out shown);
        int check=row.toggle==null?-1:row.toggle.Send(0xF0);
        var actual=sdk.Get(id);
        bool matches=parsed && shown==actual.Value;
        bool controlOk=actual.Automatic==auto && (row.toggle==null || check==(auto?1:0)) &&
                       (!target.HasValue || actual.Value==target.Value);
        if(follow!=null && auto)follow.Sample(phase,actual.Value!=liveManual,controlOk && matches);
        Record("sample",Obj("phase",phase,"control",id.ToString(),"display",text,"display_enabled",row.number.Enabled,
            "slider",row.slider.Send(0x400),"slider_enabled",row.slider.Enabled,"checkbox",check,
            "iam_value",actual.Value,"iam_flags",actual.Automatic?1:2,"display_matches_get",matches,
            "mode_and_target_ok",controlOk,"dirty_hr",page.IsPageDirty(),"site_status",site.Status));
        Console.WriteLine("{0} {1}: edit='{2}' checked={3} IAM.Get={4}/{5} match={6}",
            id,phase,text,check,actual.Value,actual.Automatic?1:2,matches);
        if(!matches)stale.Add(id+" "+phase);
        return controlOk;
    }
    static Row RequireRow(List<Child> items,ControlId id)
    {
        Row r=FindRow(items,id);
        if(r==null)throw new IOException("Row unavailable "+id);
        return r;
    }
    static void TestAuto(ControlId id,int manual)
    {
        follow=new Follow();
        liveManual=manual;
        try { ClickAuto(id,manual); }
        finally {
            var result=follow;
            follow=null;
            result.Finish(id);
        }
    }
    static void ClickAuto(ControlId id,int manual)
    {
        Guard();
        attempted=true;
        sdk.SetManual(id,manual);
        Wait(280);
        WithPage(pages[id],delegate(List<Child> items,IPropertyPage page,PageSite site) {
            var r=RequireRow(items,id);
            if(!Observe(r,id,"manual",page,site,false,manual) || !r.toggle.Enabled ||
               r.number.Text.Trim()!=manual.ToString(CultureInfo.InvariantCulture))
                throw new IOException("Unexpected manual baseline "+id);
            Guard();
            r.toggle.Send(0xF5); // BM_CLICK，只发给这里刚创建的同一行复选框。禁止用 IAM.Set 代替页面点击。
            long start=clock.ElapsedMilliseconds;
            bool mode=false;
            foreach(int delay in new[]{0,150,700,1800,3500}) {
                if(delay>0)Wait(Math.Max(1,delay-(int)(clock.ElapsedMilliseconds-start)));
                mode=Observe(r,id,"auto_"+delay+"ms",page,site,true,null);
            }
            if(!mode)errors.Add(id+" checkbox failed to enable auto.");
            // 未 Apply 就释放会触发系统页的取消处理。分别保留点击、应用、重开后的读数。
            Guard();
            int before=page.IsPageDirty();
            int hr=page.Apply();
            Record("apply",Obj("control",id.ToString(),"dirty_before",before,"hr",hr,"dirty_after",page.IsPageDirty()));
            Check(hr,"Apply "+id);
            Observe(r,id,"applied",page,site,true,null);
            Wait(1000);
            if(!Observe(r,id,"applied_plus_1s",page,site,true,null))errors.Add(id+" not automatic after Apply.");
        });
        WithPage(pages[id],delegate(List<Child> items,IPropertyPage page,PageSite site) {
            var r=RequireRow(items,id);
            Observe(r,id,"reopened",page,site,true,null);
            Wait(1000);
            if(!Observe(r,id,"reopened_plus_1s",page,site,true,null))errors.Add(id+" not automatic on reopen.");
        });
    }
    // 系统页将负区间平移到非负滑块位置。滚动 0/180/360 实际对应 -180/0/+180 度。
    static void TestSlider(ControlId id,int minimum,int maximum,int step,int[] values)
    {
        var range=sdk.GetRange(id);
        if(range.Minimum!=minimum || range.Maximum!=maximum || range.Step!=step)
            throw new IOException("Unexpected DirectShow range "+id);
        WithPage(pages[id],delegate(List<Child> items,IPropertyPage page,PageSite site) {
            var r=RequireRow(items,id);
            Record("slider_range",Obj("control",id.ToString(),"iam_min",minimum,"iam_max",maximum,"iam_step",step,
                "slider_min",r.slider.Send(0x401),"slider_max",r.slider.Send(0x402),"offset",-minimum));
            int current=sdk.Get(id).Value;
            if(!Observe(r,id,"initial",page,site,false,current) || r.slider.Send(0x400)!=current-minimum)
                throw new IOException("Unexpected slider baseline "+id);
            foreach(int value in values) {
                Guard();
                if(!range.Allows(value))throw new IOException("Unexpected test step "+id);
                attempted=true;
                if(id==Zoom || id==Roll)ptzAttempted=true;
                int position=value-minimum;
                r.slider.Drag(position,maximum-minimum);
                Wait(300);
                if(!Observe(r,id,"drag_"+value,page,site,false,value) || r.slider.Send(0x400)!=position ||
                   r.number.Text.Trim()!=value.ToString(CultureInfo.InvariantCulture))
                    errors.Add(id+" slider mismatch "+value);
            }
        });
    }

    // 只旁听本次创建的页对话框中指定滑块发出的 WM_HSCROLL，原消息不作任何改写。
    sealed class ScrollLog : NativeWindow, IDisposable
    {
        readonly IntPtr source;
        public int tracks;
        public readonly List<object> messages=new List<object>();
        public ScrollLog(Child bar)
        {
            bar.Ensure();
            var dialog=new Child(bar.root,GetParent(bar.handle));
            source=bar.handle;
            AssignHandle(dialog.handle);
        }
        protected override void WndProc(ref Message m)
        {
            if(m.Msg==0x114 && m.LParam==source) {
                int w=m.WParam.ToInt32(),code=w&65535;
                if(code==5)++tracks;
                messages.Add(Obj("code",code,"pos",code==4 || code==5?(object)((w>>16)&65535):null));
            }
            base.WndProc(ref m);
        }
        public void Dispose() { if(Handle!=zero)ReleaseHandle(); }
    }
    static Rect TrackRect(Child bar,int msg)
    {
        IntPtr memory=Marshal.AllocCoTaskMem(Marshal.SizeOf(typeof(Rect)));
        try {
            Marshal.StructureToPtr(new Rect(),memory,false);
            bar.Ensure();
            SendMessage(bar.handle,msg,zero,memory);
            var result=(Rect)Marshal.PtrToStructure(memory,typeof(Rect));
            if(result.left>=result.right || result.top>=result.bottom)throw new IOException("Invalid trackbar bounds");
            return result;
        } finally { Marshal.FreeCoTaskMem(memory); }
    }
    // 只向自有隐藏滑块发送客户区鼠标消息。让系统控件生成通知，不移动系统光标，不伪造 WM_HSCROLL。
    static int PointAt(int x,int y) { return (x & 65535) | (y<<16); }
    static bool DragRoll(Row row,int degrees,IPropertyPage page,PageSite site)
    {
        Guard();
        var bar=row.slider;
        Rect thumb=TrackRect(bar,0x419),channel=TrackRect(bar,0x41a);
        int x=(thumb.left+thumb.right)/2,y=(thumb.top+thumb.bottom)/2;
        int target=degrees+180;
        int half=(thumb.right-thumb.left)/2;
        int dest=channel.left+half+(int)Math.Round((channel.right-channel.left-2*half-1)*target/360.0);
        int before=bar.Send(0x400);
        if(target==0)dest=channel.left;
        if(target==360)dest=channel.right-1;
        if(!bar.Enabled || !bar.Slider || (bar.style&2)!=0 || bar.Send(0x401)!=0 || bar.Send(0x402)!=360)
            throw new IOException("Unexpected roll slider.");
        attempted=ptzAttempted=true;
        using(var scroll=new ScrollLog(bar)) {
            try {
                bar.Send(0x201,1,PointAt(x,y));
                bar.Send(0x200,1,PointAt((x+dest)/2,y));
                bar.Send(0x200,1,PointAt(dest,y));
            } finally { bar.Send(0x202,0,PointAt(dest,y)); }
            Wait(280);
            int at=bar.Send(0x400);
            bool accepted=Observe(row,Roll,"mouse_target_"+degrees,page,site,false,at-180);
            bool moved=scroll.tracks>0 && at!=before;
            int steps=0;
            // 360° 可能映射到不足 360 个物理像素。记录纯拖动值后，才允许用滑块原生方向键补到精确角度。
            while(at!=target && Math.Abs(at-target)<=24 && steps<24) {
                int key=at<target?0x27:0x25;
                bar.Send(0x100,key,1);
                bar.Send(0x101,key,unchecked((int)0xc0000001));
                ++steps;
                int next=bar.Send(0x400);
                if(Math.Abs(next-target)>=Math.Abs(at-target))break;
                at=next;
            }
            if(steps!=0)Wait(280);
            bool exact=Observe(row,Roll,"target_"+degrees,page,site,false,degrees) &&
                bar.Send(0x400)==target && row.number.Text.Trim()==degrees.ToString(CultureInfo.InvariantCulture);
            bool ok=accepted && moved && exact;
            Record("roll_drag",Obj("requested",degrees,"from_x",x,"to_x",dest,"from_degrees",before-180,
                "wm_hscroll",scroll.messages,"thumbtrack_count",scroll.tracks,"mouse_get_matches_slider",accepted,
                "arrow_steps",steps,"exact_get_and_edit",exact,"passed",ok));
            if(!ok)liveFailures.Add("Roll "+degrees+" drag, tracking or GET mismatch.");
            return ok;
        }
    }
    static void TestLiveRoll()
    {
        var range=sdk.GetRange(Roll);
        var result=Obj("min",range.Minimum,"max",range.Maximum,"step",range.Step,"passed",false);
        liveResults.Add("Roll",result);
        if(range.Minimum!=-180 || range.Maximum!=180 || range.Step!=1) {
            Record("roll_range_unavailable",result);
            liveFailures.Add("Windows does not report 1-degree steps.");
            return;
        }
        WithPage(pages[Roll],delegate(List<Child> items,IPropertyPage page,PageSite site) {
            var row=RequireRow(items,Roll);
            var current=sdk.Get(Roll);
            if(!Observe(row,Roll,"initial",page,site,false,current.Value) || row.slider.Send(0x400)!=current.Value+180)
                throw new IOException("Roll baseline mismatch");
            int[] targets={-180,-90,-81,0,81,90,180,0};
            bool ok=true;
            if(current.Value==targets[0])ok=DragRoll(row,0,page,site);
            foreach(int angle in targets)ok=DragRoll(row,angle,page,site) && ok;
            result["targets"]=targets;result["passed"]=ok;
            Record("roll_result",result);
        });
    }
    static Child Option(List<Child> items,params string[] text)
    {
        return items.SingleOrDefault(c=>c.CheckBox && text.Any(t=>c.Text.Replace("&","").Replace(" ","")
              .StartsWith(t,StringComparison.OrdinalIgnoreCase)));
    }
    // IAMVideoProcAmp(6) 只检测真实的 ColorEnable 能力。不拿饱和度或页面上灰色的未选中框推断颜色已关闭。
    const int ColorEnable=6;
    static int originalColor,originalColorFlags;
    static bool colorAttempted;
    // 独立声明原生 IAMVideoProcAmp，避免依赖已发布 DLL 内部测试用 COM 类型。
    [ComImport,Guid("C6E13360-30AC-11D0-A18C-00A0C9118956"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IColorAmp
    {
        [PreserveSig] int GetRange(int id,out int min,out int max,out int step,out int initial,out int caps);
        [PreserveSig] int Set(int id,int value,int flags);
        [PreserveSig] int Get(int id,out int value,out int flags);
    }
    static IColorAmp ColorAmp {
        get { return (IColorAmp)graph.ControlSource; }
    }
    static void TestColor()
    {
        WithPage(pages[Wb],delegate(List<Child> items,IPropertyPage page,PageSite site) {
            var c=Option(items,"启用颜色","啟用色彩","啟用顏色","enablecolor","colorenable");
            int lo,hi,step,def,caps;
            int hr=ColorAmp.GetRange(ColorEnable,out lo,out hi,out step,out def,out caps);
            int read=ColorAmp.Get(ColorEnable,out originalColor,out originalColorFlags);
            bool ready=c!=null && c.Enabled && hr==0 && read==0 && lo==0 && hi==1 && step==1 && (caps&2)!=0 &&
                originalColorFlags==2 && (originalColor==0 || originalColor==1) && c.Send(0xf0)==originalColor;
            var info=Obj("control",c==null?null:c.Describe(),"iam_property",ColorEnable,
                "get_range_hr",hr.ToString("X8"),"get_hr",read.ToString("X8"),
                "range",hr==0?Obj("min",lo,"max",hi,"step",step,"default",def,"caps",caps):null,
                "current",read==0?Obj("value",originalColor,"flags",originalColorFlags):null,"clickable_and_restorable",ready);
            Record("color_probe",info);
            liveResults.Add("ColorEnable",info);
            info["toggle_passed"]=false;
            if(!ready) {
                liveFailures.Add("ColorEnable unavailable or disabled. See color_probe.");
                return;
            }
            bool both=true;
            foreach(int requested in new[]{1-originalColor,originalColor}) {
                Guard();
                if(!c.Enabled) { both=false;break; }
                colorAttempted=attempted=true;
                c.Send(0xf5);
                Wait(300);
                int value,flags;
                int current=ColorAmp.Get(ColorEnable,out value,out flags);
                int check=c.Send(0xf0);
                Record("color_click",Obj("requested",requested,"check",check,"get_hr",current.ToString("X8"),
                    "value",current==0?(object)value:null,"flags",current==0?(object)flags:null));
                if(current!=0 || value!=requested || check!=requested || flags!=originalColorFlags) { both=false;break; }
            }
            info["toggle_passed"]=both;
            if(!both)liveFailures.Add("ColorEnable checkbox GET mismatch.");
        });
    }
    static void RestoreColor()
    {
        int value,flags;
        int hr=ColorAmp.Get(ColorEnable,out value,out flags);
        if(hr!=0 || value!=originalColor || flags!=originalColorFlags) {
            Check(ColorAmp.Set(ColorEnable,originalColor,originalColorFlags),"restore ColorEnable");
            Thread.Sleep(250);
        }
        Check(ColorAmp.Get(ColorEnable,out value,out flags),"verify ColorEnable");
        if(value!=originalColor || flags!=originalColorFlags)throw new IOException("ColorEnable mismatch.");
    }
    // 手动 -10 下点击低亮度只发给系统复选框，同步记录 KS 优先级、页面和 IAM 的实际反应。
    static void TestManualPriority()
    {
        Guard();
        attempted=true;
        sdk.SetManual(Ae,-10);
        Wait(350);
        WithPage(pages[Ae],delegate(List<Child> items,IPropertyPage page,PageSite site) {
            var r=RequireRow(items,Ae);
            var c=Option(items,"低亮度补偿","低亮度補償","低光补偿","lowlightcompensation","low-lightcompensation");
            if(!Observe(r,Ae,"manual_before_low_light",page,site,false,-10) || sdk.GetLowLight())
                throw new IOException("Manual -10 baseline for low light missing.");
            var initialGain=sdk.Get(ControlId.Gain);
            var result=Obj("before",c==null?null:c.Describe(),"clicked",false,"gain_before",Reading(initialGain));
            liveResults.Add("LowLightAtMinus10",result);
            if(c==null || !c.Enabled || c.Send(0xf0)!=0) {
                result["result"]="not_clickable_or_initial_mismatch";
                liveFailures.Add("Manual -10 low-light checkbox unavailable or already checked.");
                Record("low_light_result",result);return;
            }
            Guard();
            result["clicked"]=true;
            c.Send(0xf5);
            long start=clock.ElapsedMilliseconds;
            foreach(int ms in new[]{0,150,700,1800}) {
                if(ms>0)Wait(Math.Max(1,ms-(int)(clock.ElapsedMilliseconds-start)));
                var v=sdk.Get(Ae);
                var gain=sdk.Get(ControlId.Gain);
                bool low=sdk.GetLowLight();
                int shown=c.Send(0xf0),aeShown=r.toggle.Send(0xf0);
                Record("low_light_click",Obj("delay_ms",ms,"checkbox",shown,"enabled",c.Enabled,"ks_priority",low,
                    "ae_checkbox",aeShown,"exposure_display",r.number.Text,"iam_exposure",Reading(v),
                    "gain",Reading(gain),"dirty_hr",page.IsPageDirty()));
                result["result"]=low ? (v.Automatic?"ae_low_light":"manual_low_light") :
                    (!v.Automatic && v.Value==-10?"manual_unchanged":"mode_changed_without_low_light");
                result["checkbox_matches_ks"]=shown==(low?1:0);
                result["ae_check_matches_iam"]=aeShown==(v.Automatic?1:0);
                result["ks_priority"]=low;
                result["manual_exposure_and_gain_held"]=!v.Automatic && v.Value==-10 && gain.Value==initialGain.Value && gain.Automatic==initialGain.Automatic;
            }
            if(!(bool)result["ks_priority"] || !(bool)result["checkbox_matches_ks"] || !(bool)result["ae_check_matches_iam"] || !(bool)result["manual_exposure_and_gain_held"])
                liveFailures.Add("Low light click from manual -10 unavailable or display mismatch.");
            Record("low_light_result",result);
            // 已成功打开才执行关，避免把失败后的错误勾选反复提交。
            if((bool)result["ks_priority"] && c.Enabled && c.Send(0xf0)==1) {
                Guard();
                c.Send(0xf5);
                Wait(450);
                var current=sdk.Get(Ae);
                var finalGain=sdk.Get(ControlId.Gain);
                bool off=c.Send(0xf0)==0 && !sdk.GetLowLight() && !current.Automatic && current.Value==-10 &&
                    finalGain.Value==initialGain.Value && finalGain.Automatic==initialGain.Automatic;
                Record("low_light_off",Obj("checkbox",c.Send(0xf0),"ks_priority",sdk.GetLowLight(),"exposure",Reading(current),
                    "gain",Reading(finalGain),"passed",off));
                result["off_passed"]=off;
                if(!off)liveFailures.Add("Low light off mismatch or manual exposure/gain changed.");
            }
        });
        Record("low_light_after_close",Obj("ks_priority",sdk.GetLowLight(),"exposure",Reading(sdk.Get(Ae))));
    }
    static object Reading(ControlReading r) { return Obj("value",r.Value,"flags",r.Automatic?1:2); }

    // 不依赖原窗口的旧显示。驱动全部值和自动模式在同一阶段顺序采样。
    sealed class State
    {
        public readonly Dictionary<ControlId,ControlReading> values=new Dictionary<ControlId,ControlReading>();
        public readonly bool light;
        public readonly PowerLineFrequency frequency;
        public State()
        {
            foreach(ControlId id in Enum.GetValues(typeof(ControlId)))values[id]=sdk.Get(id);
            light=sdk.GetLowLight();
            frequency=sdk.GetPowerLine();
        }
        public object Describe()
        {
            var d=Obj("low_light",light,"frequency",(int)frequency);
            foreach(var p in values)d.Add(p.Key.ToString(),Reading(p.Value));
            return d;
        }
    }
    static readonly ControlId[] imageSettings={ControlId.Brightness,ControlId.Contrast,ControlId.Hue,
        ControlId.Saturation,Sharp,ControlId.Gamma,ControlId.BacklightCompensation};
    static bool CameraId(ControlId id) { return (int)id>=(int)Ae; }

    // 两类测试各覆盖双自动、双手动，另测常用的手动白平衡＋自动曝光。
    // 让能独立控制的项目离开默认值，便于发现跨页复位。自动接管的读数不当作固定值。
    static State SetBaseline(bool ae,bool awb)
    {
        Guard();
        attempted=ptzAttempted=true;
        sdk.SetLowLight(false);
        sdk.SetManual(Ae,-9);
        sdk.SetManual(ControlId.Gain,41);
        sdk.SetManual(Wb,8300);
        int[] values={7,135,600,131,73,104,1};
        for(int i=0;i<values.Length;i++)sdk.SetManual(imageSettings[i],values[i]);
        sdk.SetPowerLine(PowerLineFrequency.Hz60);
        sdk.SetManual(Zoom,150);
        sdk.SetManual(ControlId.Pan,2);
        sdk.SetManual(ControlId.Tilt,-2);
        sdk.SetManual(Roll,-90);
        if(awb)sdk.SetAutomatic(Wb,true);
        if(ae)sdk.SetAutomatic(Ae,true);
        sdk.SetLowLight(true);
        Wait(600);
        var s=new State();
        if(s.values[Ae].Automatic!=ae || s.values[Wb].Automatic!=awb || !s.light ||
           (!ae && (s.values[Ae].Value!=-9 || s.values[ControlId.Gain].Value!=41)) ||
           (!awb && s.values[Wb].Value!=8300))throw new IOException("Could not prepare default-button baseline");
        return s;
    }
    // 按当前页上确切的中英文标签定位，并限定只能点击当前 STA 的子按钮。
    static Child DefaultsButton(List<Child> items)
    {
        var matches=items.Where(c=>c.kind=="button" && !c.CheckBox && c.Enabled && (c.style&15)<=1 &&
            new[]{"默认值","預設值","default","defaults"}.Contains(c.Text.Trim().Replace("&","").Split('(')[0].Trim().ToLowerInvariant())).ToList();
        if(matches.Count!=1)throw new IOException("No unique Defaults button");
        return matches[0];
    }
    static State SampleDefaults(string key,string phase,Row row,IPropertyPage page)
    {
        int check=row.toggle.Send(0xF0);
        string display=row.number.Text;
        var s=new State();
        Record("defaults_sample",Obj("case",key,"phase",phase,"checkbox",check,"edit",display,
            "dirty_hr",page.IsPageDirty(),"state",s.Describe()));
        Console.WriteLine("{0} {1} AE={2}/{3} AWB={4}/{5} gain={6} low={7} f={8} checked={9}",
            key,phase,s.values[Ae].Value,s.values[Ae].Automatic,s.values[Wb].Value,s.values[Wb].Automatic,
            s.values[ControlId.Gain].Value,s.light,s.frequency,check);
        return s;
    }
    static void TestDefaults(bool camera,bool ae,bool awb)
    {
        ControlId rowId=camera?Ae:Wb;
        string key=(camera?"camera":"proc")+(ae?"_ae":"_manualExp")+(awb?"_awb":"_manualWB");
        var before=SetBaseline(ae,awb);
        Record("defaults_preopen",Obj("case",key,"state",before.Describe()));
        State after=null;
        WithPage(pages[rowId],delegate(List<Child> items,IPropertyPage page,PageSite site) {
            var button=DefaultsButton(items);
            var row=RequireRow(items,rowId);
            Record("defaults_button",Obj("case",key,"button",button.Describe()));
            SampleDefaults(key,"before",row,page);
            Guard();
            button.Send(0xF5); // BM_CLICK。这里不能用 SDK 逐个写默认值替代系统页行为。
            SampleDefaults(key,"click",row,page);
            Wait(650);
            SampleDefaults(key,"settled",row,page);
            Guard();
            Check(page.Apply(),"Apply "+key);
            Wait(350);
            SampleDefaults(key,"applied",row,page);
        });
        Record("defaults_closed",Obj("case",key,"state",new State().Describe()));
        WithPage(pages[rowId],delegate(List<Child> items,IPropertyPage page,PageSite site) {
            after=SampleDefaults(key,"reopened",RequireRow(items,rowId),page);
        });
        var mismatch=new List<string>();
        foreach(var p in before.values) {
            ControlId id=p.Key;
            var a=p.Value;
            var b=after.values[id];
            if(a.Automatic!=b.Automatic)mismatch.Add(id+" mode");
            if(a.Automatic || (id==ControlId.Gain && ae))continue;
            int target=CameraId(id)==camera?sdk.GetRange(id).DefaultValue:a.Value;
            if(b.Value!=target)mismatch.Add(id+" expected "+target+" got "+b.Value);
        }
        if(camera && before.frequency!=after.frequency)mismatch.Add("cross-page frequency");
        if(!camera && before.light!=after.light)mismatch.Add("cross-page low light");
        var details=Obj("ae_held",after.values[Ae].Automatic==ae,"awb_held",after.values[Wb].Automatic==awb,
            "frequency_after",(int)after.frequency,"low_light_after",after.light,"mismatches",mismatch);
        liveResults.Add(key,details);
        foreach(string reason in mismatch)liveFailures.Add(key+" "+reason);
        Record("defaults_verdict",Obj("case",key,"details",details));
    }
    static void Save()
    {
        var state=Obj();
        foreach(ControlId id in Enum.GetValues(typeof(ControlId))) {
            var value=sdk.Get(id);
            initial.Add(id,value);
            state.Add(id.ToString(),Reading(value));
        }
        initialLight=sdk.GetLowLight();
        initialFrequency=sdk.GetPowerLine();
        state.Add("low_light",initialLight);
        state.Add("frequency",(int)initialFrequency);
        NativeJson.WriteNew(Path.Combine(output,"initial.json"),state);
        Record("initial",state);
        if(!sdk.GetRange(Wb).Allows(live?8300:10000) || !sdk.GetRange(Ae).Allows(live?-10:-8) ||
           !sdk.GetRange(Wb).SupportsAuto || !sdk.GetRange(Ae).SupportsAuto ||
           (!defaults && initialLight && !initial[Ae].Automatic) || sdk.GetRange(Sharp).Maximum!=255)
            throw new IOException("Unexpected control range or mode.");
    }
    static void Recover(string label,Action action)
    {
        try { action(); } catch(Exception ex) { cleanup.Add(label+" "+ex.Message); }
    }
    static void RestoreOne(ControlId id)
    {
        Recover("restore "+id,delegate {
            var before=initial[id];
            if(before.Automatic)sdk.SetAutomatic(id,true);
            else sdk.SetManual(id,before.Value);
        });
    }
    // 先退出全部属性页，再恢复手动档位或自动模式。AE 接管后不能再写增益，否则会再次关闭 AE。
    static void Restore()
    {
        if(colorAttempted)Recover("color",RestoreColor);
        if(ptzAttempted) {
            // 缩至全幅或以下会重新居中，先留出平移余量，再恢复两轴和原始缩放。
            if(defaults || initial[ControlId.Pan].Value!=0 || initial[ControlId.Tilt].Value!=0) {
                Recover("temporarily zoom in",delegate { sdk.SetManual(Zoom,200); });
                RestoreOne(ControlId.Pan);
                RestoreOne(ControlId.Tilt);
            }
            RestoreOne(Zoom);
            RestoreOne(Roll);
        }
        if(defaults) {
            foreach(var id in imageSettings)RestoreOne(id);
            Recover("frequency",delegate { sdk.SetPowerLine(initialFrequency); });
        } else RestoreOne(Sharp);
        RestoreOne(Wb);
        RestoreOne(Ae);
        if(!initial[Ae].Automatic)RestoreOne(ControlId.Gain);
        Recover("low_light",delegate { sdk.SetLowLight(initialLight); });
        Thread.Sleep(1900);
        var state=Obj();
        foreach(var id in initial.Keys)Recover("verify "+id,delegate {
            var current=sdk.Get(id);
            var before=initial[id];
            state.Add(id.ToString(),Reading(current));
            if(current.Automatic!=before.Automatic ||
               (!before.Automatic && !(id==ControlId.Gain && initial[Ae].Automatic) && current.Value!=before.Value))
                throw new IOException("readback mismatch.");
        });
        Recover("verify low_light",delegate {
            bool value=sdk.GetLowLight();
            state.Add("low_light",value);
            if(value!=initialLight)throw new IOException("readback mismatch.");
        });
        Recover("verify frequency",delegate {
            var value=sdk.GetPowerLine();
            state.Add("frequency",(int)value);
            if(value!=initialFrequency)throw new IOException("readback mismatch.");
        });
        restored=cleanup.Count==0;
        Record("final",state);
    }
    static void Run()
    {
        Guard();
        var devices=NativeDevice.Enumerate();
        try {
            var target=Select(devices);
            graph=new NativeCapture {FrameSampler=null};
            try {
                graph.Start(target,30,zero,new Size(1920,1080));
                Wait(1100);
                using(sdk=StandardControls.Attach(graph.ControlSource)) {
                    Save();
                    long first=graph.ReadReceiveCounters().Frames;
                    try {
                        Inspect();
                        if(defaults) {
                            TestDefaults(false,true,true);
                            TestDefaults(true,true,true);
                            TestDefaults(false,true,false);
                            TestDefaults(true,true,false);
                            TestDefaults(false,false,false);
                            TestDefaults(true,false,false);
                        } else if(live) {
                            TestColor();
                            TestAuto(Wb,8300);
                            TestAuto(Ae,-10);
                            TestManualPriority();
                            TestLiveRoll();
                        } else if(exercise) {
                            TestAuto(Wb,10000);
                            TestAuto(Ae,-8);
                            TestSlider(Sharp,0,255,1,new[]{0,52,128,192,255});
                            TestSlider(Zoom,0,200,25,new[]{0,25,50,75,100,125,150,175,200});
                            if(sdk.GetRange(Roll).Step==1)TestSlider(Roll,-180,180,1,new[]{-180,-90,-81,0,81,90,180});
                            else TestSlider(Roll,-180,180,90,new[]{-180,-90,0,90,180});
                        }
                    } finally { if(attempted)Restore(); }
                    var last=graph.ReadReceiveCounters();
                    Record("receive",Obj("frames",last.Frames-first,"rejected",last.Rejected,"last_age_s",last.LastFrameAgeSeconds));
                    if(last.Frames==first || last.Rejected>0 || last.LastFrameAgeSeconds>0.5)
                        errors.Add("No recent video or rejected MJPEG");
                }
            } finally {
                Recover("graph release",delegate { graph.Dispose(); });
                if(!String.IsNullOrEmpty(graph.CleanupError))cleanup.Add(graph.CleanupError);
            }
        } finally { foreach(var device in devices)Recover("moniker release",delegate {device.Dispose();}); }
    }
    [STAThread] static int Main(string[] args)
    {
        if((args.Length!=2 && args.Length!=3) || args[0]!="--output" || (args.Length==3 && args[2]!="--exercise" && args[2]!="--live" && args[2]!="--defaults")) {
            Console.Error.WriteLine("PageLive --output NEW_DIRECTORY [--exercise|--live|--defaults]");return 2;
        }
        try {
            exercise=args.Length==3;
            live=exercise && args[2]=="--live";
            defaults=exercise && args[2]=="--defaults";
            Thread.CurrentThread.CurrentCulture=CultureInfo.InvariantCulture;
            Console.CancelKeyPress+=delegate(object sender,ConsoleCancelEventArgs e){e.Cancel=true;cancelled=true;};
            if(Application.OleRequired()!=ApartmentState.STA)throw new IOException("STA required");
            Application.SetUnhandledExceptionMode(UnhandledExceptionMode.ThrowException);
            output=Path.GetFullPath(args[1]);
            if(File.Exists(output) || Directory.Exists(output))throw new IOException("Use a new output directory.");
            Directory.CreateDirectory(output);
            using(log=new StreamWriter(new FileStream(Path.Combine(output,"events.jsonl"),FileMode.CreateNew,FileAccess.Write,FileShare.Read),new UTF8Encoding(false))) {
                log.AutoFlush=true;
                try { Run(); } catch(Exception ex) { errors.Add(ex.ToString()); }
            }
            if(cancelled)errors.Add("Cancelled");
            // --live 的 3 表示测试已执行，但存在未达到的显示或功能目标。旧模式保留原退出码。
            int exit=cleanup.Count!=0 ? 2 : errors.Count!=0 ? 1 : (live || defaults) && liveFailures.Count!=0 ? 3 : 0;
            NativeJson.WriteNew(Path.Combine(output,"report.json"),Obj("source","DirectShow in-process IPropertyPage on a hidden form",
                "exercise",exercise,"set_attempted",attempted,"restoration_verified",restored,"exit_code",exit,"errors",errors,
                "live",live,"defaults",defaults,"checks",liveResults,"unmet_checks",liveFailures,
                "restore_or_cleanup_errors",cleanup,"display_differences",stale,"events",events,
                "scope",defaults?"System Defaults buttons. Check modes and manual settings on reopen. Same-page frequency and low-light recorded separately. No AMCAP.":
                "--live exit 3 means an unmet check. Same-page auto display requires both 1.8s and 3.5s values to differ from manual and match IAM.Get before Apply. No AMCAP. Exposure is Windows log2 seconds."));
            foreach(string line in errors.Concat(cleanup))Console.Error.WriteLine(line);
            foreach(string line in liveFailures)Console.WriteLine("UNMET {0}",line);
            Console.WriteLine("exit={0} restored={1} display_differences={2} report={3}",exit,restored,stale.Count,Path.Combine(output,"report.json"));
            return exit;
        } catch(Exception ex) { Console.Error.WriteLine(ex);return 2; }
    }
}
