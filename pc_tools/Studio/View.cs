// 只在预览图像上做数字取景。变换围绕画面中心，所有倍率都能拖动。
// 相机原帧、灰卡取样、拍照和录像都不经过这里。
using System;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;

internal partial class Desk {
    readonly Slider[] viewBars=new Slider[4];
    readonly TextBlock[] viewLabels=new TextBlock[4];
    Point dragOrigin;
    double dragX,dragY,rangeX,rangeY;
    bool transforming;
    void SetupView(){
        string[] names={"数字缩放","水平平移","垂直平移","画面旋转"};
        var panel=Find<StackPanel>("viewBars");
        for(int i=0;i<4;i++){
            var bar=Bar();bar.IsSnapToTickEnabled=true;bar.TickFrequency=1;
            var label=new TextBlock();
            panel.Children.Add(Line(names[i],bar,label,null));
            viewBars[i]=bar;viewLabels[i]=label;
            bar.ValueChanged+=delegate{UpdateView();};
        }
        B("fit").Click+=delegate{ResetView();};
        B("sample").MouseEnter+=delegate{ShowGrayRegion();};
        B("sample").MouseLeave+=delegate{Find<Border>("grayRegion").Visibility=Visibility.Collapsed;};
        props.IsVisibleChanged+=delegate{ShowGrayRegion();};
        var live=Find<Grid>("Live");
        live.SizeChanged+=delegate{UpdateView();};
        live.MouseLeftButtonDown+=delegate(object s,MouseButtonEventArgs e){
            if(lens==null||lastJpeg==null)return;
            if(e.ClickCount==2){ResetView();return;}
            if(rangeX<=0&&rangeY<=0)return;
            dragOrigin=e.GetPosition(live);dragX=viewBars[1].Value;dragY=viewBars[2].Value;
            live.CaptureMouse();
        };
        live.MouseMove+=delegate(object s,MouseEventArgs e){
            if(!live.IsMouseCaptured)return;
            Vector delta=e.GetPosition(live)-dragOrigin;
            PanBy(delta);
        };
        live.MouseLeftButtonUp+=delegate{live.ReleaseMouseCapture();};
        live.MouseWheel+=delegate(object s,MouseWheelEventArgs e){
            if(lens!=null)viewBars[0].Value=Math.Max(0,Math.Min(100,viewBars[0].Value+5*Math.Sign(e.Delta)));
        };
        ResetView();
    }
    // 按屏幕方向移动，旋转后的水平拖动仍然是横向移动。
    void PanBy(Vector delta){
        if(rangeX>0)viewBars[1].Value=Math.Max(0,Math.Min(100,Math.Round(dragX+50*delta.X/rangeX)));
        if(rangeY>0)viewBars[2].Value=Math.Max(0,Math.Min(100,Math.Round(dragY+50*delta.Y/rangeY)));
    }
    void ResetView(){
        transforming=true;
        try{foreach(var bar in viewBars)bar.Value=50;}
        finally{transforming=false;}
        UpdateView();
    }

    // 正常取景时至少预留四分之一窗口供平移。放大后可继续移到图像边缘。
    // 在大角度旋转时限制同时拖到两轴极端的位置，避免取景区只剩空白。
    static Vector PanRange(double width,double height,double w,double h,double c,double s){
        double dx=Math.Max(width*.25,(w*c+h*s-width)*.5);
        double dy=Math.Max(height*.25,(w*s+h*c-height)*.5);
        double outsideX=Math.Max(0,dx-width*.5),outsideY=Math.Max(0,dy-height*.5);
        double factor=1;
        if(c*outsideX+s*outsideY>w*.45)factor=w*.45/(c*outsideX+s*outsideY);
        if(s*outsideX+c*outsideY>h*.45)factor=Math.Min(factor,h*.45/(s*outsideX+c*outsideY));
        return new Vector(dx-outsideX*(1-factor),dy-outsideY*(1-factor));
    }

    bool grayInView;
    void ShowGrayRegion(){
        var btn=B("sample");
        Find<Border>("grayRegion").Visibility=grayInView&&btn.IsMouseOver&&btn.IsEnabled&&btn.IsVisible&&
            !frozen&&lastJpeg!=null?Visibility.Visible:Visibility.Collapsed;
    }
    // 框随原图的中心区域变换，保持描边宽度不变，绝不写入图像或录像。
    void PositionGrayRegion(Grid host,double w,double h,double angle,double x,double y,double c,double s){
        var box=Find<Border>("grayRegion");
        box.Width=w*.1;box.Height=h*.1;
        var tr=new TransformGroup();
        tr.Children.Add(new RotateTransform(angle));
        tr.Children.Add(new TranslateTransform(x,y));
        box.RenderTransform=tr;
        grayInView=w>0&&h>0&&Math.Abs(x)+(w*c+h*s)*.05<=host.ActualWidth*.5&&
          Math.Abs(y)+(w*s+h*c)*.05<=host.ActualHeight*.5;
        ShowGrayRegion();
    }
    void UpdateView(){
        if(transforming)return;
        transforming=true;
        try{
            var host=Find<Grid>("Live");
            double m=viewBars[0].Value,scale=m<=50?0.5+m/100:1+(m-50)*.06;
            double angle=(viewBars[3].Value-50)*3.6;
            double r=angle*Math.PI/180,c=Math.Abs(Math.Cos(r)),s=Math.Abs(Math.Sin(r));
            double h=Math.Min(host.ActualWidth*9/16,host.ActualHeight),w=h*16/9;
            var range=PanRange(host.ActualWidth,host.ActualHeight,w*scale,h*scale,c,s);
            rangeX=range.X;rangeY=range.Y;
            double x=rangeX*(viewBars[1].Value-50)/50,y=rangeY*(viewBars[2].Value-50)/50;
            host.Cursor=lens==null?Cursors.Arrow:Cursors.SizeAll;
            var transform=new TransformGroup();
            transform.Children.Add(new ScaleTransform(scale,scale));
            transform.Children.Add(new RotateTransform(angle));
            transform.Children.Add(new TranslateTransform(x,y));
            Find<Image>("frame").RenderTransform=transform;
            PositionGrayRegion(host,w*scale,h*scale,angle,x,y,c,s);
            T("viewInfo").Text=String.Format("{0:0.00}×    {1:0.#}°",scale,angle);
            for(int i=0;i<4;i++)viewLabels[i].Text=Math.Round(viewBars[i].Value).ToString();
            viewBars[0].ToolTip=scale.ToString("0.00")+" ×";viewBars[3].ToolTip=angle.ToString("0.#")+"°";
            for(int i=1;i<3;i++){viewBars[i].ToolTip="可在预览上直接拖动，双击复位";ToolTipService.SetShowOnDisabled(viewBars[i],true);}
        }finally{transforming=false;}
    }
}
