// 只处理单帧显示副本。输入是解码后的 1080p JPEG，输出供 WPF 取景。
// 不跨帧混合，不写回相机、灰卡、快照和录像使用的原始 JPEG。
using System;
using System.Windows.Media;
using System.Windows.Media.Imaging;

sealed class GridPreview {
    const int Width=1920, Height=1080, Tile=8, Columns=Width/Tile, Rows=Height/Tile;
    const int Pitch=Columns+4;
    // 每个解码线程独享。强度表外圈保持为零，避免左右边缘跨行取样。
    readonly byte[] pixels=new byte[Width*Height*3];
    readonly byte[] green=new byte[Width*Height];
    readonly int[] phase=new int[Pitch*(Rows+4)];

    readonly int[] candidates=new int[Pitch*(Rows+4)];

    // 每个 8×8 小块分别统计四个采样位置。两端使用 1,3,4,4,4,4,3,1 权重，
    // 让奇偶位置的采样重心相同，避免把均匀亮度斜坡当成网纹。
    void Locate(){
        for(int y=0;y<Height;y+=Tile)for(int x=0;x<Width;x+=Tile){
            int a=0,b=0,c=0,d=0;
            for(int j=0;j<Tile;j++){
                int p=(y+j)*Width+x;
                int e=green[p]+4*(green[p+2]+green[p+4])+3*green[p+6];
                int o=3*green[p+1]+4*(green[p+3]+green[p+5])+green[p+7];
                int w=j==0||j==7?1:j==1||j==6?3:4;
                if((j&1)==0){a+=e*w;b+=o*w;}else{c+=e*w;d+=o*w;}
            }
            // 限定横纵两个轴同时反相。单轴细线、普通棋盘及弱信号不处理。
            int diff=b-c,m=Math.Abs(diff);
            int k=(y/Tile+2)*Pitch+x/Tile+2;
            // JPEG 有时只保留一个方向的波纹。这些块可跟随周边处理，但不能自行投票。
            candidates[k]=m>=3*144 && 2*m>=Math.Abs(a+d-b-c) && 5*m>=4*Math.Abs(a-d)?diff:0;
            phase[k]=10*m>=12*Math.Abs(a-d)?Math.Sign(candidates[k])*(m>=20*144?2:1):0;
        }
    }

    // 与相隔两个像素的同相点比较。要求连续三行或三列都比各自两侧均值亮或暗 20 级以上。
    // 目标是保护延续的细边，避免把单个 JPEG 噪点误判为线条。
    bool FineEdge(int p,int axis,int side){
        int d=axis*2;
        int mid=2*green[p]-green[p-d]-green[p+d];
        int lo=2*green[p-side]-green[p-side-d]-green[p-side+d];
        int hi=2*green[p+side]-green[p+side-d]-green[p+side+d];
        return (mid>40 && lo>40 && hi>40) || (mid< -40 && lo< -40 && hi< -40);
    }

    // 在 5×5 块中要求同向证据占优，容许 JPEG 量化导致的断点。只在检出的块内压低交替亮度，
    // RGB 三通道应用同一偏移量，未截断时保留通道差值。高反差边缘限制最大改变量。
    bool Correct(){
        bool changed=false;
        for(int y=0;y<Height;y+=Tile)for(int x=0;x<Width;x+=Tile){
            int k=(y/Tile+2)*Pitch+x/Tile+2;
            int value=candidates[k];if(value==0)continue;
            int count=0,sign=Math.Sign(value),strength=0,neighbors=0;
            for(int j=-2*Pitch;j<=2*Pitch;j+=Pitch)for(int i=-2;i<=2;i++)
            {
                int index=k+j+i;
                int vote=sign*phase[index];
                count+=vote;
                if(vote>0 && k!=index){strength+=candidates[index];neighbors++;}
            }
            if(count<7)continue;
            int magnitude=Math.Abs(value)/144;
            int weight=Math.Min(16,(magnitude-2)*2);
            int limit=Math.Min(64,4+magnitude);
            // 净票数至少 7，每块最多 2 票，必然有其他同向块。
            int bias=Math.Max(-32,Math.Min(32,strength/(neighbors*288)));
            changed=true;
            for(int row=y;row<y+Tile;row++)for(int col=x;col<x+Tile;col++){
                int p=row*Width+col;
                int up=row==0?p+Width:p-Width,down=row==Height-1?p-Width:p+Width;
                int left=col==0?1:-1,right=col==Width-1?-1:1;
                // 用原帧的绿通道估计局部亮度纹波，核为 [1 2 1] 的外积，边界镜像。
                int delta=green[up+left]+green[up+right]+green[down+left]+green[down+right]
                    +2*(green[up]+green[down]+green[p+left]+green[p+right])-12*green[p];
                int change=(delta*weight+128)>>8;
                // 同相位置相隔两个像素。若中心与两侧都明显不同，保留细线，
                // 仅依据相邻块的交替极性修正，不对该点做邻域平滑。
                if(col>=2 && col<Width-2 && row>=2 && row<Height-2 &&
                   (FineEdge(p,1,Width)||FineEdge(p,Width,1))){
                    change=((row&1)-(col&1))*bias;
                }
                if(change==0)continue;
                change=Math.Max(-limit,Math.Min(limit,change));
                for(int i=p*3;i<p*3+3;i++){
                    int v=pixels[i]+change;
                    pixels[i]=(byte)(v<0?0:v>255?255:v);
                }
            }
        }
        return changed;
    }

    // BitmapSource.Create 在返回前复制数据。未检出的帧沿用原始解码结果。
    internal BitmapSource Render(BitmapSource source){
        if(source.PixelWidth!=Width||source.PixelHeight!=Height)return source;
        BitmapSource rgb=source.Format==PixelFormats.Bgr24 ? source :
            new FormatConvertedBitmap(source,PixelFormats.Bgr24,null,0);
        rgb.CopyPixels(pixels,Width*3,0);
        for(int p=0,i=1;p<green.Length;p++,i+=3)green[p]=pixels[i];
        Locate();
        if(!Correct())return source;
        var result=BitmapSource.Create(Width,Height,source.DpiX,source.DpiY,PixelFormats.Bgr24,null,pixels,Width*3);
        result.Freeze();return result;
    }
}


