"""执行真实reset token与提交准入：barrier插入两次检查之间也不得用旧epoch提交。"""
# 把流重置安排在检查与提交之间，确认上一次预览的帧不会混入新流。
from pathlib import Path
import argparse
import subprocess
import tempfile
from test_tinyusb_transport import function
ROOT=Path(__file__).resolve().parents[1]
PRELUDE=r'''
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#define UVC_CAM_NUM 1
static void sc2336_vc_preview(bool frame){(void)frame;}
#define portMAX_DELAY 0
#define atomic_load(p) (*(p))
#define atomic_store(p,v) (*(p)=(v))
#define atomic_fetch_add(p,v) ((*(p))+=(v))
static unsigned locked;
static void xSemaphoreTake(void*p,unsigned t){(void)p;(void)t;++locked;}
static void xSemaphoreGive(void*p){(void)p;--locked;}
static struct{void*input_lock;bool reset_pending[1],suspended;unsigned reset_token[1],session_epoch[1],session_resets[1];}s_uvc_device;
static bool streaming=true;
static bool tud_video_n_streaming(unsigned index,unsigned stm){(void)index;(void)stm;return streaming&&locked==1;}
#define CHECK(v)do{if(!(v)){fprintf(stderr,"line %d: %s\n",__LINE__,#v);return 1;}}while(0)
'''
MAIN=r'''
int main(void){
    unsigned seen=0;
    const uint32_t first=p4x_uvc_session_reset_begin(0);
    CHECK(first==1&&s_uvc_device.reset_pending[0]&&locked==0);
    xSemaphoreTake(0,0);CHECK(!p4x_uvc_frame_allowed_locked(0,seen));xSemaphoreGive(0);
    p4x_uvc_session_reset_end(0,first);
    CHECK(!s_uvc_device.reset_pending[0]&&s_uvc_device.session_epoch[0]==1);
    xSemaphoreTake(0,0);
    CHECK(!p4x_uvc_frame_allowed_locked(0,seen)); /* 外层读epoch后barrier到达：旧clock不能提交。 */
    seen=1;CHECK(p4x_uvc_frame_allowed_locked(0,seen));xSemaphoreGive(0);
    const uint32_t second=p4x_uvc_session_reset_begin(0),third=p4x_uvc_session_reset_begin(0);
    p4x_uvc_session_reset_end(0,second);
    CHECK(s_uvc_device.reset_pending[0]&&s_uvc_device.session_epoch[0]==1);
    p4x_uvc_session_reset_end(0,third);
    CHECK(!s_uvc_device.reset_pending[0]&&s_uvc_device.session_epoch[0]==2&&s_uvc_device.session_resets[0]==2);
    s_uvc_device.suspended=true;xSemaphoreTake(0,0);CHECK(!p4x_uvc_frame_allowed_locked(0,2));xSemaphoreGive(0);
    CHECK(locked==0);
    puts("PASS: real reset gate rejects old tokens and old-epoch submit after intervening barrier; lock and suspended checks hold");
    return 0;
}
'''
if __name__=='__main__':
    parser=argparse.ArgumentParser();parser.add_argument('--cc',required=True);args=parser.parse_args()
    source=(ROOT/'usb_device_uvc.c').read_text(encoding='utf-8')
    code=PRELUDE+function(source,'uint32_t p4x_uvc_session_reset_begin(')+function(source,'void p4x_uvc_session_reset_end(')+function(source,'static bool p4x_uvc_frame_allowed_locked(')+MAIN
    with tempfile.TemporaryDirectory(prefix='p4x_bulk_gate_')as temp:
        p=Path(temp);(p/'test.c').write_text(code,encoding='utf-8')
        subprocess.run([args.cc,'-std=c11','-Wall',str(p/'test.c'),'-o',str(p/'test.exe')],check=True)
        raise SystemExit(subprocess.call([str(p/'test.exe')]))
