// 只为计时验收记录本窗状态，不更改生产预览行为，也不把失焦直接判为遮挡。
using System;
using System.Runtime.InteropServices;
using System.Windows.Forms;

sealed class NativeStreamWindowObservation
{
    public bool Visible, Iconic, Foreground;
    public string WindowState;
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr window, uint flags);
    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)] static extern bool IsIconic(IntPtr window);

    internal static NativeStreamWindowObservation Read(Form window)
    {
        return new NativeStreamWindowObservation {
            Visible = window.Visible, WindowState = window.WindowState.ToString(), Iconic = IsIconic(window.Handle),
            Foreground = GetAncestor(GetForegroundWindow(), 2) == window.Handle
        };
    }
}
