/**
 * @file  AssistWindow.cs
 * @brief 旧版取景助手窗口，显示按键、增强与纹理状态，按需接收诊断图。
 *
 * 【新人导读】ReceiveLoop 在后台执行 WinUSB 轮询和文件操作，Publish 交出完整状态，再由界面线程 Render。
 * 1.9.14 的 SW2 只触发 UVC 拍照。本窗口不接收 AMCAP 的静态图，也无法证明它已存盘。
 */
using System;
using System.IO;
using System.Diagnostics;
using System.Drawing;
using System.Windows.Forms;
using System.Threading;

sealed class AssistWindow : Form {
    // 演示程序固定校验这一台设备。换板时不要仅凭窗口标题判断已经连对。
    const string Serial="SC2336-ED6325";
    readonly string folder;
    readonly Color teal=Color.FromArgb(9,111,103), muted=Color.FromArgb(84,102,120), rust=Color.FromArgb(167,70,11);
    readonly Label connection, score, values, lamp, sharp, keys, photo, alert;
    readonly Panel track, fill;
    readonly ManualResetEvent quit=new ManualResetEvent(false);
    readonly Stopwatch watch=Stopwatch.StartNew();
    readonly System.Windows.Forms.Timer tick=new System.Windows.Forms.Timer();
    AssistModel model=new AssistModel();
    // 后台构造完成后一次替换 current，界面记住上次显示的对象，避免读到一半更新的数据。
    volatile Snapshot current;
    Snapshot displayed;
    long received;
    // Session 在重新打开连接后递增。Saved 是最近一次成功提示，可能早于当前轮询。
    sealed class Snapshot {
        public PhotoStatus Status;
        public string Notice, Saved;
        public int Session;
        public bool Retry;
    }

    /**
     * @brief 创建小窗并配置 100 毫秒刷新定时器。真正的连接线程在设备版 OnShown 中启动。
     * @param path 助手输出诊断图的目录，不改变 AMCAP 的保存位置。
     */
    public AssistWindow(string path) {
        folder=path;
        Text="SC2336   ·   取景助手";
        TopMost=true; FormBorderStyle=FormBorderStyle.FixedSingle; MaximizeBox=false;
        AutoScaleMode=AutoScaleMode.None;
        BackColor=Color.White; ForeColor=Color.FromArgb(27,45,62);
        Font=new Font("Microsoft YaHei UI",9.5f,FontStyle.Regular,GraphicsUnit.Point);
        ClientSize=new Size(322,370); StartPosition=FormStartPosition.Manual;
        var area=Screen.PrimaryScreen.WorkingArea;
        Location=new Point(Math.Max(area.Left,area.Right-Width-18),area.Top+30);
        connection=Line(11,290,"正在连接  ·  "+Serial,teal);
        var title=Line(47,185,"中心纹理",ForeColor); title.Font=new Font(Font,FontStyle.Bold);
        score=Line(44,100,"—",teal);score.Left=206; score.TextAlign=ContentAlignment.MiddleRight;
        score.Font=new Font(Font.FontFamily,14,FontStyle.Bold);
        track=new Panel{Bounds=new Rectangle(16,80,290,8),BackColor=Color.FromArgb(227,237,237)};
        fill=new Panel{Height=8,Width=0,BackColor=teal};track.Controls.Add(fill); Controls.Add(track);
        values=Line(91,290,"等待实时画面",muted);
        Line(118,290,"对准同一处，缓慢前后移动，寻找高点。",muted);
        Line(140,290,"仅辅助找距，纹理强弱不代表光学合焦。",muted);
        Controls.Add(new Panel{Bounds=new Rectangle(16,175,290,1),BackColor=track.BackColor});
        lamp=Line(184,290,"SW1    灯控指令    —",ForeColor);
        sharp=Line(210,290,"ISP    增强状态    —",ForeColor);
        keys=Line(236,290,"短按拍照    ·    长按只计数",muted);
        photo=Line(265,290,"诊断目录    图片 ／ SC2336",teal);
        alert=Line(292,290,"",rust);alert.Height=41;
        var open=new LinkLabel{Text="打开照片目录",Bounds=new Rectangle(16,337,127,26),LinkColor=teal,ActiveLinkColor=teal};
        open.LinkClicked+=delegate{
            try{Directory.CreateDirectory(folder);Process.Start("explorer.exe","\""+folder+"\"");}
            catch(Exception ex){MessageBox.Show(this,ex.Message,"无法打开目录");}
        };
        Controls.Add(open);
        var pin=new CheckBox{Text="窗口置顶",Bounds=new Rectangle(217,332,97,28),Checked=true};
        pin.CheckedChanged+=delegate {TopMost=pin.Checked;}; Controls.Add(pin);
        tick.Interval=100; tick.Tick+=delegate{Render();};
    }

    /** @brief 在指定纵坐标放一行文字。y、w 按像素计，长文本用省略号收尾。 */
    Label Line(int y,int w,string text,Color color) {
        var l=new Label{Text=text,Bounds=new Rectangle(16,y,w,26),ForeColor=color,
                        TextAlign=ContentAlignment.MiddleLeft,UseMnemonic=false,AutoEllipsis=true};
        Controls.Add(l);return l;
    }

    /** @brief 把同一次轮询的状态、会话号和提示交给界面。重连时状态可以为空。 */
    internal void Publish(PhotoStatus s, int session, string saved, string error) {
        current=new Snapshot{Status=s,Session=session,Saved=saved,Retry=error!=null,Notice=error};
    }

#if BOARD_LAB
    /**
     * @brief 循环读取 KEY1，只有 Ready 置位时才尝试归档。
     * 异常时先退出 using 块释放连接，再等约 1.8 秒重试。重连后重新查询设备状态。
     */
    void ReceiveLoop() {
        int session=0;
        string saved=null;
        while(!quit.WaitOne(0)) {
            try {
                using(var wire=new WindowsLink(Serial)) {
                    session++;
                    while(!quit.WaitOne(0)) {
                        var s=new PhotoStatus(wire);
                        if(!s.Initialized)throw new IOException("等待板端按键服务就绪");
                        Publish(s,session,saved,null);
                        // 目前只有显式 SHOT 产生这样的可读槽位。下方“实拍”提示兼容旧版记录。
                        if(s.Ready) {
                            PhotoProtocol.Receive(wire,s,folder);
                            saved=DateTime.Now.ToString("HH:mm:ss")+(s.Test?"   测试图":"   实拍")+"已保存，板端已确认";
                        } else if(quit.WaitOne(100))break;
                    }
                }
            } catch(Exception ex) {
                Publish(null,session,saved,ex.Message);
                quit.WaitOne(1800);
            }
        }
    }

    /** @brief 窗口显示后启动界面刷新和单个后台接收线程。 */
    protected override void OnShown(EventArgs args) {
        base.OnShown(args);
        tick.Start();
        new Thread(ReceiveLoop){IsBackground=true,Name="SC2336 receiver"}.Start();
    }

    /** @brief 助手入口。按当前用户及本地会话限制重复启动，并使用用户图片目录下的 SC2336 子目录。 */
    [STAThread]
    static void Main() {
        bool first;
        using(var single=new Mutex(true,@"Local\SC2336_Assist_ED6325_"+System.Security.Principal.WindowsIdentity.GetCurrent().User.Value,out first)) {
            if(!first){MessageBox.Show("取景助手已在运行，请从任务栏打开。","SC2336");return;}
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            string root=Environment.GetFolderPath(Environment.SpecialFolder.MyPictures,Environment.SpecialFolderOption.DoNotVerify);
            if(String.IsNullOrWhiteSpace(root)){MessageBox.Show("未找到用户图片目录。","SC2336");return;}
            using(var form=new AssistWindow(Path.Combine(root,"SC2336")))Application.Run(form);
        }
    }
#endif
    /** @brief 通知接收循环退出并停掉刷新。窗口关闭本身不能证明最后一张已保存。 */
    protected override void OnFormClosed(FormClosedEventArgs args) {
        quit.Set(); tick.Stop(); tick.Dispose();base.OnFormClosed(args);
    }

    /** @brief 只渲染最近一次完整快照。重连或 2.5 秒未更新时隐藏旧读数，保留最近的保存提示。 */
    internal void Render() {
        var n=current;
        if(n==null)return;
        long now=watch.ElapsedMilliseconds;
        if(n!=displayed) {
            if(displayed==null || displayed.Session!=n.Session || n.Retry)model=new AssistModel();
            displayed=n;received=now;
        } else if(n.Retry || now-received<2500)return;
        var s=n.Status;
        if(n.Retry || now-received>=2500) {
            connection.Text=n.Retry?"等待重连  ·  "+Serial:"等待设备或文件写入"; connection.ForeColor=rust;
            lamp.Text="SW1    灯控指令    —"; sharp.Text="ISP    增强状态    —"; keys.Text="等待实时状态";
            score.Text="—";fill.Width=0;values.Text="暂无实时画面";alert.Text=n.Notice??"请保持供电，等待接收完成。";
            photo.Text=n.Saved??"诊断目录    图片 ／ SC2336"; model=new AssistModel();return;
        }
        model.Update(s,now);
        connection.Text="已连接  ·  "+Serial; connection.ForeColor=teal;
        // 这里只能看到 GPIO4 的指令，灯环是否真的点亮还取决于外部开关电路。
        lamp.Text="SW1    灯控指令    "+((s.Flags&4)!=0?"开":"关")+"      ·    "+s.Sw1+" 次";
        sharp.Text="ISP    "+(s.SupportsClarity?((s.ClarityOn?"增强开启":"普通模式")+"    "+s.Sharpness+" / 255"):"无增强状态");
        sharp.ForeColor=s.ClarityOn?teal:ForeColor;
        keys.Text="短按拍照 "+s.Sw2+" 次    ·    长按 "+s.LongPresses+" 次";
        photo.Text=s.Busy?"正在接收照片，请稍候…":n.Saved??"诊断目录    图片 ／ SC2336";
        alert.Text=model.Warning?"双键冲突，请松开两键再操作。":s.ClarityFailed?"上次增强切换失败，请松开后重试。":
            "双键拦截 "+model.Conflicts+"    ·    忙或丢弃 "+s.Drops+"    ·    超时 "+s.Timeouts;
        alert.ForeColor=model.Warning||s.ClarityFailed||s.Drops+s.Timeouts>0?rust:muted;
        fill.Width=track.Width*model.Percent/100;
        score.Text=model.Valid && model.Peak>0?model.Percent+"%":"—";
        values.Text=model.Valid?"当前 "+model.Score+"    ·    近 8 秒峰值 "+model.Peak:"等待纹理采样，请打开 AMCAP 预览。";
    }
}

