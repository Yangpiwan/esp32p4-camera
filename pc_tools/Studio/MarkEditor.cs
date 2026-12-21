// 属性页共用 0～100 整数框，回车或离开时提交，Esc 取消。
// 同一显示数字可能对应多个硬件档位，不改数字时不能重新量化原值。
using System;
using System.Globalization;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;

internal partial class Desk {
    TextBox editing;
    TextBox MarkBox(string label,Func<int> get,Action<int> put){
        var box=new TextBox{
            Width=46,Height=24,MaxLength=3,Padding=new Thickness(0),FontSize=13,
            Foreground=Ink("#202630"),Background=Brushes.White,
            BorderThickness=new Thickness(1),VerticalContentAlignment=VerticalAlignment.Center,
            HorizontalContentAlignment=HorizontalAlignment.Center,TextAlignment=TextAlignment.Center,
            HorizontalAlignment=HorizontalAlignment.Right,VerticalAlignment=VerticalAlignment.Center
        };
        AutomationProperties.SetName(box,label+"，0 到 100");
        ToolTipService.SetShowOnDisabled(box,true);
        box.GotKeyboardFocus+=delegate{editing=box;box.SelectAll();};
        box.PreviewMouseLeftButtonDown+=delegate(object s,MouseButtonEventArgs e){
            if(!box.IsKeyboardFocusWithin){e.Handled=true;box.Focus();}
        };
        Action<bool> finish=delegate(bool commit){
            if(editing!=box)return;
            editing=null;
            int value;
            if(commit&&lens!=null&&box.IsEnabled){
                if(!Int32.TryParse(box.Text,NumberStyles.None,CultureInfo.InvariantCulture,out value)||value<0||value>100)
                    Notice("请输入 0 到 100 的整数，原设置已保留。",true);
                else if(value!=get())put(value);
            }
            if(lens!=null)box.Text=get().ToString();
        };
        box.LostKeyboardFocus+=delegate{finish(true);};
        box.PreviewKeyDown+=delegate(object s,KeyEventArgs e){
            if(e.Key!=Key.Enter&&e.Key!=Key.Escape)return;
            e.Handled=true;finish(e.Key==Key.Enter);Keyboard.ClearFocus();
        };
        return box;
    }

    // 数值框和滑块走同一个写入函数。曝光档位稀疏，写入后只呈现驱动实际回读值。
    void SetMark(int index,int mark){
        Flush();
        if(lens==null||lens.Locked(index))return;
        Dial d=lens.Items[index];
        pending=index;wanted=d.FromMark(mark);
        Flush();
        if(lens!=null&&d.Mark(d.Raw)!=mark)
            Notice(d.Label+"已取最近可用档位 "+d.Mark(d.Raw)+"，悬停可查看设备值。");
    }
}
