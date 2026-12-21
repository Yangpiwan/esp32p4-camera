"""Bulk旧提交未结束时重新COMMIT：真实控制分支必须先取消硬件，再允许复用整帧。"""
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
#define TUP_DCD_EDPT_ISO_ALLOC 1
#define TUSB_XFER_BULK 2
#define VIDEO_ERROR_NONE 0
#define VIDEO_ERROR_UNKNOWN 1
#define VIDEO_ERROR_INVALID_VALUE_WITHIN_RANGE 2
#define VIDEO_REQUEST_SET_CUR 1
#define VIDEO_REQUEST_GET_CUR 2
#define VIDEO_REQUEST_GET_LEN 3
#define VIDEO_REQUEST_GET_INFO 4
#define CONTROL_STAGE_SETUP 0
#define CONTROL_STAGE_DATA 1
#define VS_STATE_PROBING 0
#define VS_STATE_COMMITTED 1
#define VS_STATE_STREAMING 2
#define TU_VERIFY(v,ret) do{if(!(v))return ret;}while(0)
#define TU_ASSERT(v,ret) TU_VERIFY(v,ret)
#define TU_ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#pragma pack(push,1)
typedef struct{uint8_t bLength,bDescriptorType,bEndpointAddress;struct{unsigned char xfer:2,reserved:6;}bmAttributes;uint16_t wMaxPacketSize;uint8_t bInterval;}tusb_desc_endpoint_t;
#pragma pack(pop)
typedef struct{uint32_t dwMaxPayloadTransferSize;uint8_t rest[44];}video_probe_and_commit_control_t;
typedef struct{uint16_t ep[1];}descriptor_t;
typedef struct{descriptor_t desc;uint8_t index_vc,index_vs,state;uint8_t *buffer;uint32_t bufsize,offset,max_payload_transfer_size;video_probe_and_commit_control_t probe_commit_payload,committed_payload;}videod_streaming_interface_t;
typedef struct{uint8_t buf[512];}videod_streaming_epbuf_t;
typedef struct{uint8_t bHeaderLength,bmHeaderInfo;}tusb_video_payload_header_t;
static uint8_t descriptor[]={0,7,5,0x81,2,0,2,1};
static struct{uint8_t *beg;}_videod_itf[]={{descriptor}};
static bool pending_hw=true,core_busy=true,reset_gate=false,rearm_ok=true;
static unsigned cancelled,reset_begin,reset_end,commits,stale_done;
static bool last_reset_toggle,queue_ok=true;
static uint32_t current_token;
static void(*deferred)(void*);static void*deferred_arg;
uint32_t p4x_uvc_session_reset_begin(uint_fast8_t ctl){(void)ctl;reset_gate=true;++reset_begin;return ++current_token;}
void p4x_uvc_session_reset_end(uint_fast8_t ctl,uint32_t token){(void)ctl;if(token==current_token){reset_gate=false;++reset_end;}}
bool p4x_usbd_bulk_rearm(uint8_t rh,const tusb_desc_endpoint_t *ep,bool reset_toggle){(void)rh;(void)ep;last_reset_toggle=reset_toggle;if(!rearm_ok)return false;pending_hw=false;core_busy=false;++cancelled;return true;}
bool p4x_usbd_defer_func(void(*fn)(void*),void*arg){if(!queue_ok)return false;deferred=fn;deferred_arg=arg;return true;}
static bool _update_streaming_parameters(videod_streaming_interface_t *s,video_probe_and_commit_control_t*p){(void)s;(void)p;return true;}
static int tud_video_commit_cb(uint8_t ctl,uint8_t stm,const video_probe_and_commit_control_t*p){(void)ctl;(void)stm;(void)p;++commits;return 0;}
static bool tud_control_xfer(unsigned rh,void*request,void*data,unsigned size){(void)rh;(void)request;(void)data;(void)size;return true;}
static uint8_t _cap_get_set;
#define CHECK(v) do{if(!(v)){fprintf(stderr,"line %d: %s\n",__LINE__,#v);return 1;}}while(0)
'''
MAIN=r'''
int main(void){
    uint8_t previous[3000]={0};
    videod_streaming_interface_t stm={{{1}},0,0,VS_STATE_COMMITTED,previous,3000,512,512,{512,{0}}};
    videod_streaming_epbuf_t epbuf={0};
    CHECK(handle_commit(0,CONTROL_STAGE_DATA,VIDEO_REQUEST_SET_CUR,&stm,&epbuf)==VIDEO_ERROR_NONE);
    CHECK(cancelled==1&&!pending_hw&&!core_busy);
    CHECK(reset_gate&&reset_begin==1&&reset_end==0&&!last_reset_toggle);
    CHECK(commits==1&&stm.bufsize==0&&stm.offset==0&&stm.state==VS_STATE_COMMITTED);
    CHECK(deferred!=NULL);deferred(deferred_arg);
    CHECK(!reset_gate&&reset_end==1);
    for(unsigned i=0;i<100;++i){
        pending_hw=core_busy=true;stm.buffer=previous;stm.bufsize=3000;stm.offset=512;
        CHECK(handle_commit(0,CONTROL_STAGE_DATA,VIDEO_REQUEST_SET_CUR,&stm,&epbuf)==0);
        CHECK(reset_gate&&!pending_hw&&!core_busy);deferred(deferred_arg);CHECK(!reset_gate);
    }
    void(*old_barrier)(void*)=deferred;void*old_argument=deferred_arg;
    rearm_ok=false;pending_hw=core_busy=true;stm.buffer=previous;stm.bufsize=3000;stm.offset=512;
    const unsigned before=commits;
    CHECK(handle_commit(0,CONTROL_STAGE_DATA,VIDEO_REQUEST_SET_CUR,&stm,&epbuf)!=0);
    CHECK(reset_gate&&pending_hw&&core_busy&&stm.buffer==previous&&stm.bufsize==3000&&commits==before);
    old_barrier(old_argument);CHECK(reset_gate); /* 旧barrier不能开放新的失败取消。 */
    rearm_ok=true;queue_ok=false;
    CHECK(handle_commit(0,CONTROL_STAGE_DATA,VIDEO_REQUEST_SET_CUR,&stm,&epbuf)!=0);
    CHECK(reset_gate&&!pending_hw&&!core_busy&&commits==before); /* 屏障排队失败不能假报新COMMIT成功。 */
    puts("PASS: actual Bulk COMMIT cancels before clearing frame, preserves toggle, barriers 101 reopens; failed cancel retains ownership and blocks new session");
    return 0;
}
'''

def run(cc,source):
    start=source.index('    case VIDEO_VS_CTL_COMMIT:',source.index('static int handle_video_stm_cs_req('))
    end=source.index('    case VIDEO_VS_CTL_STILL_PROBE:',start)
    branch=source[start:end].replace('    case VIDEO_VS_CTL_COMMIT:','',1)
    helper=(ROOT/'compat'/'p4x_video_session.inc').read_text(encoding='utf-8') if 'p4x_video_rearm_bulk(' in branch else ''
    body='''static int handle_commit(uint8_t rhport,uint8_t stage,unsigned request_code,videod_streaming_interface_t *stm,videod_streaming_epbuf_t*stm_epbuf){
    struct{uint16_t wLength;unsigned bRequest;}request_value={34,request_code};
    void*unused_request=&request_value; (void)unused_request;
'''
    # 实际分支只需要bRequest与wLength，保留原request访问方式。
    body+='    __typeof__(&request_value) request=&request_value;\n'+'do {\n'+branch+'\n} while(0); return VIDEO_ERROR_UNKNOWN;}\n'
    with tempfile.TemporaryDirectory(prefix='p4x_bulk_commit_')as temp:
        p=Path(temp);(p/'test.c').write_text(PRELUDE+helper+body+MAIN,encoding='utf-8')
        subprocess.run([cc,'-std=c11','-Wall',str(p/'test.c'),'-o',str(p/'test.exe')],check=True)
        return subprocess.run([str(p/'test.exe')],capture_output=True,text=True)

def run_alt(cc, source):
    from test_tinyusb_altsettings import PRELUDE as base
    start=base.index('static uint8_t descriptor[]=')
    end=base.index('\n',start)
    base=base[:start]+'static uint8_t descriptor[]={0,9,4,1,0,1,14,2,0,0,7,5,0x81,2,0,2,1};'+base[end:]
    start=base.index('static bool p4x_video_rearm_bulk(')
    end=base.index('\n',start)
    base=base[:start]+base[end:]
    base+=r'''
static unsigned token,reset_ends,cancelled;
static bool gate,pending_hw=true,last_reset_toggle,rearm_ok=true;
static void(*barrier)(void*);static void*barrier_argument;
uint32_t p4x_uvc_session_reset_begin(uint_fast8_t index){(void)index;gate=true;return ++token;}
void p4x_uvc_session_reset_end(uint_fast8_t index,uint32_t value){(void)index;if(value==token){gate=false;++reset_ends;}}
bool p4x_usbd_bulk_rearm(uint8_t rh,const tusb_desc_endpoint_t *ep,bool reset_toggle){(void)rh;(void)ep;if(!rearm_ok)return false;pending_hw=false;last_reset_toggle=reset_toggle;++cancelled;return true;}
bool p4x_usbd_defer_func(void(*fn)(void*),void*arg){barrier=fn;barrier_argument=arg;return true;}
'''
    main=r'''
int main(void){
    videod_streaming_interface_t stm={{{0},1,sizeof(descriptor),1},0,VS_STATE_PROBING,0,0,0,0,{0}};
    CHECK(_open_vs_itf(0,&stm,0));CHECK(opened==1&&cancelled==0);
    for(unsigned i=0;i<100;++i){
        stm.state=VS_STATE_COMMITTED;stm.max_payload_transfer_size=512;stm.probe_commit_payload.dwFrameInterval=333333;
        stm.buffer=descriptor;stm.bufsize=1000;stm.offset=512;pending_hw=true;
        CHECK(_open_vs_itf(0,&stm,0));
        CHECK(!pending_hw&&gate&&last_reset_toggle&&opened==1&&cancelled==i+1);
        CHECK(stm.bufsize==0&&stm.offset==0&&stm.state==VS_STATE_COMMITTED&&stm.max_payload_transfer_size==512);
        barrier(barrier_argument);CHECK(!gate);
    }
    rearm_ok=false;pending_hw=true;stm.buffer=descriptor;stm.bufsize=1000;stm.offset=512;
    CHECK(!_open_vs_itf(0,&stm,0));CHECK(gate&&pending_hw&&stm.buffer==descriptor&&stm.bufsize==1000);
    puts("PASS: actual Bulk SET_INTERFACE cancels old IN, requests DATA0, retains COMMIT and reuses one FIFO across 100 reopens; timeout retains frame");
    return 0;
}
'''
    helper=(ROOT/'compat'/'p4x_video_session.inc').read_text(encoding='utf-8')
    code=base+helper+function(source,'static bool _init_vs_configuration(')+function(source,'static bool _open_vs_itf(')+main
    with tempfile.TemporaryDirectory(prefix='p4x_bulk_alt_')as temp:
        p=Path(temp);(p/'test.c').write_text(code,encoding='utf-8')
        subprocess.run([cc,'-std=c11','-Wall',str(p/'test.c'),'-o',str(p/'test.exe')],check=True)
        return subprocess.run([str(p/'test.exe')],capture_output=True,text=True)

if __name__=='__main__':
    parser=argparse.ArgumentParser();parser.add_argument('--cc',required=True);parser.add_argument('--source',required=True);args=parser.parse_args()
    source=Path(args.source).read_text(encoding='utf-8')
    test=run(args.cc,patch.patched_source(source));print(test.stdout,end='');print(test.stderr,end='')
    if test.returncode: raise SystemExit(test.returncode)
    test=run_alt(args.cc,patch.patched_source(source));print(test.stdout,end='');print(test.stderr,end='');raise SystemExit(test.returncode)
