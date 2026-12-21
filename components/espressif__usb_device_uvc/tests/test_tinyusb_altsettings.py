"""执行上游/生成版完整_open_vs_itf函数：COMMIT后的alt1-alt0-alt1必须保留有效协商。"""
from pathlib import Path
import argparse
import importlib.util
import subprocess
import tempfile
from test_tinyusb_transport import function
ROOT=Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('patch',ROOT/'patch_tinyusb_video.py')
patch=importlib.util.module_from_spec(spec);spec.loader.exec_module(patch)
PRELUDE=r'''
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#define VS_STATE_PROBING 0
#define VS_STATE_COMMITTED 1
#define VS_STATE_STREAMING 2
#define TUSB_XFER_ISOCHRONOUS 1
#define TUSB_XFER_BULK 2
#define TU_LOG_DRV(...) (void)0
#define TU_VERIFY(v,...) do{if(!(v))return false;}while(0)
#define TU_ASSERT(v,...) TU_VERIFY(v)
#define TU_ARRAY_SIZE(v) (sizeof(v)/sizeof((v)[0]))
#define tu_memclr(p,n) memset(p,0,n)
#pragma pack(push,1)
typedef struct{uint8_t bLength,bDescriptorType,bInterfaceNumber,bAlternateSetting,bNumEndpoints,bInterfaceClass,bInterfaceSubClass,bInterfaceProtocol,iInterface;}tusb_desc_interface_t;
typedef struct{uint8_t bLength,bDescriptorType,bEndpointAddress;struct{unsigned char xfer:2,reserved:6;}bmAttributes;uint16_t wMaxPacketSize;uint8_t bInterval;}tusb_desc_endpoint_t;
#pragma pack(pop)
typedef struct{uint32_t dwFrameInterval;}video_probe_and_commit_control_t;
typedef struct{uint16_t ep[1],beg,end,cur;}descriptor_t;
typedef struct{descriptor_t desc;uint8_t index_vc,state;uint8_t *buffer;uint32_t bufsize,offset,max_payload_transfer_size;video_probe_and_commit_control_t probe_commit_payload;}videod_streaming_interface_t;
static uint8_t descriptor[]={0,9,4,1,0,0,14,2,0,0,9,4,1,1,1,14,2,0,0,7,5,0x81,1,0xff,3,1};
static struct{uint8_t *beg;}_videod_itf[]={{descriptor}};
static unsigned closed,opened,initialized;
static bool _update_streaming_parameters(videod_streaming_interface_t *s,video_probe_and_commit_control_t *p){(void)s;(void)p;++initialized;return true;}
static uint8_t _desc_itfnum(const uint8_t *p){return p[2];}
static uint8_t _desc_ep_addr(const uint8_t *p){return p[2];}
static const uint8_t *tu_desc_next(const uint8_t *p){return p+p[0];}
static const uint8_t *_find_desc_itf(const uint8_t *p,const uint8_t *end,uint8_t index,uint8_t alt){while(p<end){if(p[1]==4&&p[2]==index&&p[3]==alt)return p;p=tu_desc_next(p);}return end;}
static const uint8_t *_find_desc_ep(const uint8_t *p,const uint8_t *end){while(p<end&&p[1]!=5)p=tu_desc_next(p);return p;}
static uint16_t tu_edpt_packet_size(const tusb_desc_endpoint_t *p){return p->wMaxPacketSize;}
static void usbd_edpt_close(uint8_t port,uint8_t ep){(void)port;(void)ep;++closed;}
static bool usbd_edpt_open(uint8_t port,const tusb_desc_endpoint_t *ep){(void)port;(void)ep;++opened;return true;}
static bool p4x_video_rearm_bulk(uint8_t rh,videod_streaming_interface_t*s,bool reset,bool*rearmed){(void)rh;(void)s;(void)reset;*rearmed=false;return true;}
#define CHECK(v) do{if(!(v)){fprintf(stderr,"line %d: %s\n",__LINE__,#v);return 1;}}while(0)
'''
MAIN=r'''
int main(void){
    videod_streaming_interface_t stm={{{19},1,sizeof(descriptor),10},0,VS_STATE_STREAMING,0,100,12,1023,{333333}};
    CHECK(_open_vs_itf(0,&stm,0));
    CHECK(stm.state==VS_STATE_COMMITTED&&stm.max_payload_transfer_size==1023&&stm.probe_commit_payload.dwFrameInterval==333333);
    CHECK(stm.bufsize==0&&stm.offset==0&&closed==1&&initialized==0);
    CHECK(_open_vs_itf(0,&stm,1));
    CHECK(stm.state==VS_STATE_STREAMING&&stm.max_payload_transfer_size==1023&&stm.probe_commit_payload.dwFrameInterval==333333&&opened==1);
    stm.state=VS_STATE_PROBING;stm.max_payload_transfer_size=0;
    CHECK(_open_vs_itf(0,&stm,0));
    CHECK(initialized==1&&stm.state==VS_STATE_PROBING);
    puts("PASS: full TinyUSB _open_vs_itf preserves valid COMMIT across alt1-alt0-alt1 and initializes uncommitted alt0");
    return 0;
}
'''
def run(cc,source):
    code=PRELUDE+function(source,'static bool _init_vs_configuration(')+function(source,'static bool _open_vs_itf(')+MAIN
    with tempfile.TemporaryDirectory(prefix='p4x_uvc_alt_')as temp:
        p=Path(temp);(p/'test.c').write_text(code,encoding='utf-8')
        subprocess.run([cc,'-std=c11','-Wall',str(p/'test.c'),'-o',str(p/'test.exe')],check=True)
        return subprocess.run([str(p/'test.exe')],capture_output=True,text=True)
if __name__=='__main__':
    parser=argparse.ArgumentParser();parser.add_argument('--cc',required=True);parser.add_argument('--source',required=True);args=parser.parse_args()
    source=Path(args.source).read_text(encoding='utf-8')
    red=run(args.cc,source)
    if red.returncode==0:raise SystemExit('FAIL: upstream alt reopen fault was not reproduced')
    print('BASELINE RED:',red.stderr.strip())
    green=run(args.cc,patch.patched_source(source));print(green.stdout,end='');print(green.stderr,end='')
    raise SystemExit(green.returncode)
