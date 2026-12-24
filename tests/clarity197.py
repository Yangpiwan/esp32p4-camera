"""离线编译并执行 SW2 增强回归，复用 run_offline.py 生成的 ECO5 表与模拟器。"""
# 用测试替身记录 ISP 参数。增强期间读到的是当前档位，快照里应当保留可恢复的原值。
from pathlib import Path
import runpy
import sys
import tempfile

# 在测试替身里模拟 Gamma SET 已应用但 GET 失败，覆盖普通、撤销和手调三条路径。
CHECKS = r"""
int main(void)
{
    static esp_video_isp_t isp;
    s_esp_video_isp=&isp;
    isp.isp_fd=11; isp.cam_fd=12; isp.sensor_attr.exposure=1; isp.sensor_attr.gain=1;
    isp.sensor_tline_ns=27777; isp.sensor.cur_exposure=15555;
    CHECK(camera_iq_start());
    const esp_ipa_config_t *cfg=esp_ipa_pipeline_get_config("SC2336");
    esp_video_isp_gamma_ext_t base=gamma_buffer;
    int32_t snap[IQ_COUNT]; uint8_t trims[3];
    CHECK(camera_clarity_toggle());
    CHECK(GET(IQ_SHARP,0x81,255) && GET(IQ_GAMMA,0x81,100));
    CHECK(gamma_buffer.green_points[2].y >= base.green_points[2].y+14);
    CHECK(gamma_buffer.red_points[7].y > base.red_points[7].y);
    CHECK(gamma_buffer.blue_points[15].y==base.blue_points[15].y);
    camera_snapshot(snap,trims);
    CHECK(snap[IQ_SHARP]==52 && snap[IQ_GAMMA]==100);
    CHECK(camera_clarity_toggle() && !memcmp(&gamma_buffer,&base,sizeof(base)));

    // 暗部、单通道 IPA 重算、手动 Gamma 及快照。复用同一原始数据时不能逐次累加。
    esp_ipa_metadata_t raw={.flags=IPA_METADATA_FLAGS_GAMMA};
    raw.gamma=cfg->aen->gamma->gamma_table[1].gamma;
    raw.gamma.flags=IPA_GAMMA_FLAGS_GREEN;
    CHECK(camera_clarity_toggle());
    int y=raw.gamma.green.y[2];
    for(int i=0;i<4;i++) {
        const esp_ipa_gamma_t *g=&camera_iq_filter(&raw)->gamma;
        CHECK(g->green.y[2]>y && g->green.y[2]<=y+18 && raw.gamma.green.y[2]==y);
        CHECK(g->red.y[2]==raw.gamma.red.y[2]);
    }
    CHECK(!PUT(IQ_GAMMA,124) && GET(IQ_GAMMA,0x81,124));
    camera_snapshot(snap,trims);
    CHECK(snap[IQ_SHARP]==52 && snap[IQ_GAMMA]==124);
    CHECK(!PUT(IQ_SHARP,75) && camera_clarity_flags()==(75u<<16));
    CHECK(gamma_buffer.green_points[2].y==iq_gamma_lut[123][y]);
    base=gamma_buffer;
    CHECK(camera_clarity_toggle() && camera_clarity_toggle());
    CHECK(!memcmp(&gamma_buffer,&base,sizeof(base)));

    // 先在柔化档失败，须连 BF 一起恢复。增强状态下手调失败应保留原模式。
    CHECK(!PUT(IQ_SHARP,28));
    int bf=bayer.level;
    fail_gamma_reads=1;
    CHECK(!camera_clarity_toggle() && GET(IQ_SHARP,0x81,28));
    CHECK(!memcmp(&gamma_buffer,&base,sizeof(base)) && bayer.level==bf && !tuning.uncertain);
    CHECK(camera_clarity_toggle());
    esp_video_isp_gamma_ext_t active=gamma_buffer;
    fail_gamma_reads=1;
    CHECK(PUT(IQ_SHARP,12)==IQ_BUSY && GET(IQ_SHARP,0x81,255) && tuning.enhanced);
    CHECK(!memcmp(&gamma_buffer,&active,sizeof(active)) && !tuning.uncertain);
    fail_gamma_reads=1;
    CHECK(!camera_clarity_toggle() && GET(IQ_SHARP,0x81,255) && tuning.enhanced);
    CHECK(!memcmp(&gamma_buffer,&active,sizeof(active)) && !tuning.uncertain);
    fail_gamma_reads=2;
    CHECK(!camera_clarity_toggle() && transfer(IQ_GAMMA,0x81,0,0)==IQ_BUSY);
    CHECK(!PUT(IQ_GAMMA,124) && camera_clarity_toggle());
    CHECK(!memcmp(&gamma_buffer,&base,sizeof(base)) && bayer.level==bf && !tuning.uncertain);

    // 用单通道原始曲线逐码覆盖 0..255。检查最大提亮、高光、单调性和普通档。
    CHECK(!PUT(IQ_GAMMA,100) && !PUT(IQ_SHARP,255) && camera_clarity_toggle());
    int last=-1;
    for(int i=0;i<256;i++){
        raw.gamma.green.y[2]=i;
        int z=camera_iq_filter(&raw)->gamma.green.y[2];
        CHECK(z>=last && z>=i && z<=i+18 && raw.gamma.green.y[2]==i);
        if(i>=224 || !i) CHECK(z==i);
        last=z;
    }
    CHECK(camera_clarity_toggle() && GET(IQ_SHARP,0x81,255));
    return 0;
}
"""

if __name__ == "__main__":
    tests = Path(__file__).resolve().parent
    # 第一个参数为已有 run_offline 结果目录。可选第二参数为同硬件标定的历史工程。
    fixture = Path(sys.argv[1]).resolve()
    project = Path(sys.argv[2]).resolve() if len(sys.argv)>2 else tests.parent
    del sys.argv[2:]
    suite = runpy.run_path(str(project/"tests"/"run_offline.py"))
    prefix = (tests/"uvc_pipeline.c").read_text(encoding="utf-8").split("int main(void)")[0]
    marker = "if (wr?fail_write:fail_read) return -1;"
    assert prefix.count(marker)==1
    prefix = "static int fail_gamma_reads;\n" + prefix.replace(
        marker,marker+"\n    if (c->id==V4L2_CID_USER_ESP_ISP_GAMMA_EXT && !wr && fail_gamma_reads) { fail_gamma_reads--; return -1; }")
    with tempfile.TemporaryDirectory(prefix="clarity197-", dir=tests) as temp:
        dest = Path(temp)
        source = dest/"clarity197.c"
        source.write_text(prefix+CHECKS, encoding="utf-8")
        flags = suite["includes"]()+[str(fixture/"eco5.o"),str(source)]
        execute = suite["execute"]
        execute.__globals__["root"]=tests.parent
        execute.__globals__["dest"]=dest
        execute("clarity197",flags)

