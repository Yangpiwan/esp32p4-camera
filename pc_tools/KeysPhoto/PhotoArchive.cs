/**
 * @file  PhotoArchive.cs
 * @brief 把诊断接收器取得的 JPEG 原样保存到指定目录。
 *
 * 【新人导读】Commit 先调用 Validate 校验图像，再用 Verify 比对磁盘字节。
 * 本文件只负责本地归档。用户在 AMCAP 手动保存的照片由 AMCAP 自行处理。
 */
using System;
using System.IO;
using System.Drawing;
using System.Drawing.Imaging;
using System.Linq;

static class PhotoArchive {
    /** @brief 校验 JPEG 首尾标记和 1920×1080 尺寸，并尝试完整解码。解码用的位图不参与归档。 */
    static void Validate(byte[] jpeg) {
        int n = jpeg.Length;
        if (n < 4 || jpeg[0] != 0xff || jpeg[1] != 0xd8 || jpeg[n-2] != 0xff || jpeg[n-1] != 0xd9)
            throw new InvalidDataException("JPEG 首尾不完整。");
        using (var stream = new MemoryStream(jpeg, false))
        using (var image = Image.FromStream(stream, false, true)) {
            if (!image.RawFormat.Equals(ImageFormat.Jpeg) || image.Width != 1920 || image.Height != 1080)
                throw new InvalidDataException("预期为 1920×1080 的 JPEG。");
            using (var bitmap = new Bitmap(image)) bitmap.GetPixel(1919, 1079);
        }
    }

    // 先排除长度冲突，避免读取同名的大文件。已有不同内容时保留原件及板端待收照片。
    /** @brief 逐字节核对同名文件。内容不同则抛出异常，避免后续误发确认。 */
    static void Verify(string path, byte[] expected) {
        using (var input = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read)) {
            if (input.Length == expected.Length) {
                using (var reader = new BinaryReader(input)) {
                    if (reader.ReadBytes(expected.Length).SequenceEqual(expected)) return;
                }
            }
        }
        throw new IOException("文件内容冲突，未覆盖，请检查 " + path);
    }

    /**
     * @brief 把校验合格的 JPEG 写入同目录临时文件并改名，或复核上次已经保存的文件。
     * @param serial 已核对的设备串号。结合启动号、帧号、票号及校验值区分不同诊断帧。
     * @return 回读校验通过的路径。板端确认由 PhotoProtocol.Receive 后续发送。
     */
    public static string Commit(string dir, string serial, PhotoStatus photo, byte[] jpeg) {
        Validate(jpeg);
        Directory.CreateDirectory(dir);
        // TEST 是显式诊断请求。文件名中的 SW2 分支仅为历史固件和离线模拟保留。
        string name = String.Format("{0}_{1}_{2:X8}_F{3:D10}_T{4:D5}_{5:X8}.jpg",
            serial, photo.Test ? "TEST" : "SW2", photo.Boot, photo.Frame, photo.Ticket, photo.Crc);
        string path = Path.Combine(dir, name);
        if (!File.Exists(path)) {
            string tmp = Path.Combine(dir, Guid.NewGuid().ToString("N") + ".part");
            bool created = false;
            try {
                using (var output = new FileStream(tmp, FileMode.CreateNew, FileAccess.Write, FileShare.None)) {
                    created = true;
                    output.Write(jpeg, 0, jpeg.Length);
                    output.Flush(true);
                }
                // 同名文件若在写入期间出现，Move 会失败。清理只针对本次创建的 .part。
                Verify(tmp, jpeg);
                File.Move(tmp, path);
                created = false;
            } finally {
                if (created) File.Delete(tmp);
            }
        }
        Verify(path, jpeg);
        return path;
    }
}
