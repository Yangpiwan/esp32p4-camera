package example.sc2336;

import android.hardware.usb.UsbConstants;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbDeviceConnection;
import android.hardware.usb.UsbInterface;
import android.hardware.usb.UsbManager;
import java.io.IOException;

// 宿主先完成用户授权和选机。每次调用独占一次控制连接，在同一工作线程内归还。
public final class Sc2336 {
    static { System.loadLibrary("sc2336_jni"); }
    private Sc2336() {}

    public static final int BRIGHTNESS = 0, CONTRAST = 1, HUE = 2, SATURATION = 3,
            SHARPNESS = 4, GAMMA = 5, WHITE_BALANCE = 6, BACKLIGHT = 7, GAIN = 8,
            EXPOSURE = 9, ZOOM = 10, PAN = 11, TILT = 12, ROLL = 13, FREQUENCY = 14,
            LOW_LIGHT = 15;
    public static final int IMAGE_PAGE = 0, CAMERA_PAGE = 1;

    public static final class Failure extends IOException {
        private static final long serialVersionUID = 1L;
        public final int code, state;
        private Failure(int code, int state) {
            super("SC2336 rc=" + code + " state=" + state);
            this.code = code;
            this.state = state;
        }
    }

    private static native int control(UsbDeviceConnection connection, byte[] descriptors,
                                      int vc, int operation, int id, int value, int extra, int[] output);

    // 返回值依次为实际值、自动标志 0/1。曝光单位是 log2 秒，白平衡单位是 K。
    public static int[] read(UsbManager manager, UsbDevice device, int id) throws IOException {
        return run(manager, device, 0, id, 0);
    }

    // 温度无效时抛出包含状态的异常，避免把 0 当作有效测量。
    public static double temperatureC(UsbManager manager, UsbDevice device) throws IOException {
        return run(manager, device, 1, 0, 0)[0] / 10.0;
    }

    // 只在用户明确操作时写入。可用范围和编号见 C 头文件及配套固件。
    public static void setManual(UsbManager m, UsbDevice d, int id, int value) throws IOException {
        run(m, d, 2, id, value);
    }

    public static void setAuto(UsbManager m, UsbDevice d, int id, boolean enabled) throws IOException {
        run(m, d, 3, id, enabled ? 1 : 0);
    }

    // 最小值、最大值、步长、默认值、支持自动标志。
    public static int[] range(UsbManager m, UsbDevice d, int id) throws IOException {
        return run(m, d, 4, id, 0);
    }

    public static void setColorEnabled(UsbManager m, UsbDevice d, boolean enabled) throws IOException {
        run(m, d, 5, 0, enabled ? 1 : 0);
    }

    public static int lastSaturation(UsbManager m, UsbDevice d) throws IOException {
        return run(m, d, 6, 0, 0)[0];
    }

    public static int[] rgb(UsbManager m, UsbDevice d) throws IOException {
        return run(m, d, 7, 0, 0);
    }

    // 自动白平衡开启时只能将三个通道全部归中。
    public static void setRgb(UsbManager m, UsbDevice d, int r, int g, int b) throws IOException {
        run(m, d, 8, r, g, b);
    }

    // 两次独立采样，分别返回 [mV, 状态] 或 [mA, 状态]。
    public static int[] voltage(UsbManager m, UsbDevice d) throws IOException {
        return run(m, d, 9, 0, 0);
    }

    public static int[] current(UsbManager m, UsbDevice d) throws IOException {
        return run(m, d, 10, 0, 0);
    }

    public static long persistence(UsbManager m, UsbDevice d) throws IOException {
        return run(m, d, 11, 0, 0)[0] & 0xffffffffL;
    }

    public static int[] notificationCounts(UsbManager m, UsbDevice d) throws IOException {
        return run(m, d, 12, 0, 0);
    }

    // 只重置当前页手动控制。多项依次写入，失败后应重读当前状态。
    public static void resetPage(UsbManager m, UsbDevice d, int page) throws IOException {
        run(m, d, 13, page, 0);
    }

    // 设备级复位会改变两页和模式，应用应只在用户明确确认时调用。
    public static void restoreDefaults(UsbManager m, UsbDevice d) throws IOException {
        run(m, d, 14, 0, 0);
    }

    public static int toSlider(UsbManager m, UsbDevice d, int id, int value) throws IOException {
        return run(m, d, 15, id, value)[0];
    }

    public static int fromSlider(UsbManager m, UsbDevice d, int id, int position) throws IOException {
        return run(m, d, 16, id, position)[0];
    }

    private static int[] run(UsbManager m, UsbDevice d, int op, int id, int value)
            throws IOException {
        return run(m, d, op, id, value, 0);
    }

    // 只选择 alt 0 的视频控制接口。拒绝多配置、多 VC 和没有权限的设备。
    private static int[] run(UsbManager manager, UsbDevice device, int op, int id, int value, int extra)
            throws IOException {
        if (device.getVendorId() != 0x303a || device.getProductId() != 0x8000
                || device.getConfigurationCount() != 1) throw new IOException("Unexpected USB device");
        if (!manager.hasPermission(device)) throw new SecurityException("USB permission required");
        UsbInterface vc = null;
        for (int i = 0; i < device.getInterfaceCount(); ++i) {
            UsbInterface candidate = device.getInterface(i);
            if (candidate.getInterfaceClass() == UsbConstants.USB_CLASS_VIDEO
                    && candidate.getInterfaceSubclass() == 1 && candidate.getAlternateSetting() == 0) {
                if (vc != null) throw new IOException("Ambiguous VC");
                vc = candidate;
            }
        }
        if (vc == null) throw new IOException("No VideoControl interface");
        UsbDeviceConnection connection = manager.openDevice(device);
        if (connection == null) throw new IOException("USB open failed");
        try {
            if (!connection.claimInterface(vc, false)) throw new IOException("Cannot claim VC");
            try {
                int[] output = new int[op == 4 ? 5 : op == 7 ? 3 : 2];
                int rc = control(connection, connection.getRawDescriptors(), vc.getId(),
                                 op, id, value, extra, output);
                if (rc != 0) throw new Failure(rc,
                        op == 1 || op == 9 || op == 10 ? output[1] : -1);
                return output;
            } finally {
                connection.releaseInterface(vc);
            }
        } finally {
            connection.close();
        }
    }
}
