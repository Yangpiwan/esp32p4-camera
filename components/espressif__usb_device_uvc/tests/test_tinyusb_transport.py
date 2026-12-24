"""在主机对真实TinyUSB补丁函数故障注入；USB端点是替身，恢复逻辑来自生成源码。"""
from pathlib import Path
import argparse
import importlib.util
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('patch', ROOT / 'patch_tinyusb_video.py')
patch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(patch)


def function(source, signature):
    start = source.index(signature)
    opening = source.index('{', start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


# 取帧测试只模拟静态图请求的状态字段。发帧、失败回收和完成计数由生成的 TinyUSB 代码执行。
STILL_STATE = r'''
#include <stdatomic.h>
typedef struct {
    uint8_t bHeaderLength;
    union {
        uint8_t bmHeaderInfo;
        struct { unsigned char FrameID:1,EndOfFrame:1,reserved:3,StillImage:1,flags:2; };
    };
} tusb_video_payload_header_t;
static struct {
    atomic_bool pending;
    atomic_uint submitted,completed,failed;
} still;
'''

PRELUDE = r'''
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#define CFG_TUD_VIDEO 1
#define CFG_TUD_VIDEO_STREAMING 1
#define VS_STATE_PROBING 0
#define XFER_RESULT_SUCCESS 0
#define SC2336_VC_STATUS_EP 0x83
#define sc2336_vc_status_complete(result,bytes) false /* 此夹具限定 VS 端点 */
#define TUSB_XFER_BULK 2
#define TU_ASSERT(value,...) do { if (!(value)) return false; } while (0)
#define TU_VERIFY(value,...) TU_ASSERT(value)
#define CHECK(value) do { if (!(value)) { fprintf(stderr,"line %d: %s\n",__LINE__,#value); return 1; } } while (0)
typedef int xfer_result_t;
typedef struct { uint16_t ep[1]; } descriptor_t;
typedef struct { descriptor_t desc; uint8_t index_vc,index_vs,state; uint8_t *buffer; uint32_t bufsize,offset,max_payload_transfer_size,payload_xfer_bytes; } videod_streaming_interface_t;
#pragma pack(push,1)
typedef struct { uint8_t bLength,bDescriptorType,bEndpointAddress;
    struct { unsigned char xfer:2,reserved:6; } bmAttributes;
    uint16_t wMaxPacketSize; uint8_t bInterval; } tusb_desc_endpoint_t;
#pragma pack(pop)
typedef struct { uint8_t buf[1023]; } videod_streaming_epbuf_t;
typedef struct { uint8_t *beg; } videod_interface_t;
''' + STILL_STATE + r'''
static uint8_t desc[] = {0,7,5,0x81,2,0,2,1};
static videod_interface_t _videod_itf[] = {{desc}};
static videod_streaming_interface_t _videod_streaming_itf[] = {{.desc.ep={1},.state=2}};
static videod_streaming_epbuf_t _videod_streaming_epbuf[1];
static bool claim_ok=true,xfer_ok=true;
static unsigned release_count,failed_count,completed_count;
static videod_streaming_interface_t *_get_instance_streaming(unsigned ctl,unsigned stm) { (void)ctl;(void)stm; return &_videod_streaming_itf[0]; }
static uint8_t _desc_ep_addr(const uint8_t *p) { return p[2]; }
static uint16_t tu_edpt_packet_size(const tusb_desc_endpoint_t *ep) { return ep->wMaxPacketSize & 0x7ff; }
static bool usbd_edpt_claim(unsigned port,unsigned ep) { (void)port;(void)ep; return claim_ok; }
static bool usbd_edpt_release(unsigned port,unsigned ep) { (void)port;(void)ep; ++release_count; return true; }
static bool usbd_edpt_xfer(unsigned port,unsigned ep,uint8_t *buf,uint16_t len,bool isr) { (void)port;(void)ep;(void)buf;(void)len;(void)isr;return xfer_ok; }
static uint16_t _prepare_in_payload(videod_streaming_interface_t *stm,uint8_t *buf) { (void)buf;uint32_t n=stm->bufsize-stm->offset;if(n>1000)n=1000;stm->offset+=n;return (uint16_t)(n+2); }
void tud_video_frame_xfer_failed_cb(uint_fast8_t ctl,uint_fast8_t stm) { (void)ctl;(void)stm;++failed_count; }
void tud_video_frame_xfer_complete_cb(uint_fast8_t ctl,uint_fast8_t stm) { (void)ctl;(void)stm;++completed_count; }
'''
MAIN = r'''
int main(void) {
    uint8_t frame[2000]={0};
    videod_streaming_interface_t *stm=&_videod_streaming_itf[0];
    atomic_store(&still.pending,true);
    xfer_ok=false;
    CHECK(!tud_video_n_frame_xfer(0,0,frame,sizeof(frame)));
    CHECK(stm->buffer==NULL && stm->bufsize==0 && stm->offset==0 && release_count==1);
    CHECK(!still.pending && still.submitted==1 && still.failed==1 && still.completed==0);
    xfer_ok=true;
    CHECK(tud_video_n_frame_xfer(0,0,frame,sizeof(frame)));
    CHECK(!(_videod_streaming_epbuf[0].buf[1]&0x20));
    CHECK(stm->bufsize==2000);
    CHECK(videod_xfer_cb(0,0x81,1,0));
    CHECK(stm->buffer==NULL && stm->bufsize==0 && stm->offset==0);
    CHECK(failed_count==1 && completed_count==0);
    CHECK(tud_video_n_frame_xfer(0,0,frame,sizeof(frame)));
    claim_ok=false;
    CHECK(!videod_xfer_cb(0,0x81,XFER_RESULT_SUCCESS,1002));
    CHECK(stm->bufsize==0 && failed_count==2 && completed_count==0);
    claim_ok=true;
    CHECK(tud_video_n_frame_xfer(0,0,frame,sizeof(frame)));
    xfer_ok=false;
    CHECK(!videod_xfer_cb(0,0x81,XFER_RESULT_SUCCESS,1002));
    CHECK(stm->bufsize==0 && failed_count==3 && completed_count==0);
    xfer_ok=true;
    atomic_store(&still.pending,true);
    CHECK(tud_video_n_frame_xfer(0,0,frame,100));
    CHECK(_videod_streaming_epbuf[0].buf[1]&0x20);
    CHECK(videod_xfer_cb(0,0x81,XFER_RESULT_SUCCESS,102));
    CHECK(completed_count==1 && failed_count==3 && stm->bufsize==0);
    CHECK(!still.pending && still.submitted==2 && still.failed==1 && still.completed==1);
    puts("PASS: real TinyUSB functions recover from initial/requeue rejection and async failure; successful completion counted separately");
    return 0;
}
'''


def run(cc, source, baseline=False):
    pieces=[]
    if not baseline:
        pieces.append(function(source, 'static void p4x_video_release_frame('))
    pieces.extend([function(source, 'bool tud_video_n_frame_xfer('),function(source, 'bool videod_xfer_cb(')])
    with tempfile.TemporaryDirectory(prefix='p4x_tinyusb_fault_') as directory:
        p=Path(directory)
        (p/'test.c').write_text(PRELUDE+'\n'.join(pieces)+MAIN,encoding='utf-8')
        subprocess.run([cc,'-std=c11','-Wall','-Wextra',str(p/'test.c'),'-o',str(p/'test.exe')],check=True)
        return subprocess.run([str(p/'test.exe')],capture_output=True,text=True)


def run_protocol(cc, source):
    start=source.index('  TU_VERIFY((TUSB_CLASS_VIDEO', source.index('uint16_t videod_open('))
    end=source.index('  /* Find available interface */',start)
    guard=source[start:end]
    code=r'''#include <stdint.h>
#include <stdio.h>
#define TUSB_CLASS_VIDEO 14
#define VIDEO_SUBCLASS_CONTROL 1
#define VIDEO_ITF_PROTOCOL_15 1
#define VIDEO_ITF_PROTOCOL_UNDEFINED 0
#define TU_VERIFY(v,ret) do{if(!(v))return ret;}while(0)
typedef struct{uint8_t bInterfaceClass,bInterfaceSubClass,bInterfaceProtocol;}tusb_desc_interface_t;
static int protocol_accept(tusb_desc_interface_t const *itf_desc){
''' + guard + r'''return 1;}
int main(void){tusb_desc_interface_t d={14,1,0};if(!protocol_accept(&d))return 1;d.bInterfaceProtocol=1;if(protocol_accept(&d))return 2;puts("PASS: real videod_open interface gate accepts UVC1.1 protocol 0 and rejects protocol 1");return 0;}
'''
    with tempfile.TemporaryDirectory(prefix='p4x_uvc_protocol_')as directory:
        p=Path(directory);(p/'test.c').write_text(code,encoding='utf-8')
        subprocess.run([cc,'-std=c11',str(p/'test.c'),'-o',str(p/'test.exe')],check=True)
        return subprocess.run([str(p/'test.exe')],capture_output=True,text=True)


if __name__ == '__main__':
    args=argparse.ArgumentParser()
    args.add_argument('--cc',required=True)
    args.add_argument('--source',required=True)
    opts=args.parse_args()
    original=Path(opts.source).read_text(encoding='utf-8')
    red=run(opts.cc,original,True)
    if red.returncode==0:
        raise SystemExit('FAIL: fault injection did not expose upstream missing cleanup')
    print('BASELINE RED:',red.stderr.strip())
    green=run(opts.cc,patch.patched_source(original))
    print(green.stdout,end='')
    print(green.stderr,end='')
    if green.returncode: raise SystemExit(green.returncode)
    protocol_red=run_protocol(opts.cc,original)
    if protocol_red.returncode==0: raise SystemExit('FAIL: old protocol unexpectedly passed UVC1.1 gate')
    print('BASELINE RED: upstream videod_open rejects protocol 0')
    protocol_green=run_protocol(opts.cc,patch.patched_source(original))
    print(protocol_green.stdout,end='')
    if protocol_green.returncode: raise SystemExit(protocol_green.returncode)
    try:
        patch.patched_source(original+'\n')
    except ValueError:
        print('PASS: changed dependency rejected before generated source is written')
    else:
        raise SystemExit('FAIL: changed dependency accepted')
