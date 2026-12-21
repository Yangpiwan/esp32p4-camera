"""编译实际生成PROBE/COMMIT控制分支；只读查询和未提交候选不得停止/改写活动流。"""
from pathlib import Path
import argparse
import importlib.util
import subprocess
import tempfile
ROOT=Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('patch',ROOT/'patch_tinyusb_video.py')
patch=importlib.util.module_from_spec(spec);spec.loader.exec_module(patch)
PRELUDE=r'''
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#define VIDEO_ERROR_NONE 0
#define VIDEO_ERROR_UNKNOWN 1
#define VIDEO_ERROR_INVALID_VALUE_WITHIN_RANGE 2
#define VIDEO_VS_CTL_PROBE 1
#define VIDEO_VS_CTL_COMMIT 2
#define VIDEO_REQUEST_SET_CUR 1
#define VIDEO_REQUEST_GET_CUR 0x81
#define VIDEO_REQUEST_GET_MIN 0x82
#define VIDEO_REQUEST_GET_MAX 0x83
#define VIDEO_REQUEST_GET_RES 0x84
#define VIDEO_REQUEST_GET_LEN 0x85
#define VIDEO_REQUEST_GET_INFO 0x86
#define VIDEO_REQUEST_GET_DEF 0x87
#define CONTROL_STAGE_SETUP 0
#define CONTROL_STAGE_DATA 1
#define CONTROL_STAGE_ACK 2
#define VS_STATE_PROBING 0
#define VS_STATE_COMMITTED 1
#define VS_STATE_STREAMING 2
#define TU_VERIFY(v,ret) do{if(!(v))return ret;}while(0)
typedef struct{uint32_t dwFrameInterval,dwMaxPayloadTransferSize;uint8_t rest[40];}video_probe_and_commit_control_t;
typedef struct{unsigned state,index_vc,index_vs,max_payload_transfer_size;uint8_t*buffer;unsigned bufsize,offset;video_probe_and_commit_control_t probe_commit_payload,committed_payload;}videod_streaming_interface_t;
typedef struct{uint8_t buf[512];}videod_streaming_epbuf_t;
typedef struct{uint8_t bHeaderLength,bmHeaderInfo;}tusb_video_payload_header_t;
typedef struct{uint16_t wLength;unsigned bRequest;}request_t;
static video_probe_and_commit_control_t desired={666666,512,{0}},reply;
static unsigned commits,read_length;
static int reject_commit;
static bool update_ok=true;
static uint8_t _cap_get_set;
static bool tud_control_xfer(unsigned rh,request_t*request,void*data,unsigned size){
    (void)rh;read_length=size;
    if(request->bRequest==VIDEO_REQUEST_SET_CUR&&size>=8)memcpy(data,&desired,size);
    else if(size>=8)memcpy(&reply,data,size);
    return true;
}
static bool _update_streaming_parameters(videod_streaming_interface_t*stm,video_probe_and_commit_control_t*param){(void)stm;(void)param;return update_ok;}
static bool _negotiate_streaming_parameters(videod_streaming_interface_t*stm,unsigned request,video_probe_and_commit_control_t*param){(void)stm;(void)request;param->dwFrameInterval=333333;return true;}
static bool p4x_video_rearm_bulk(unsigned rh,videod_streaming_interface_t*stm,bool reset,bool*rearmed){(void)rh;(void)reset;*rearmed=true;stm->state=VS_STATE_PROBING;return true;}
static int tud_video_commit_cb(unsigned ctl,unsigned index,const video_probe_and_commit_control_t*param){(void)ctl;(void)index;(void)param;++commits;return reject_commit;}
#define CHECK(v)do{if(!(v)){fprintf(stderr,"line %d: %s\n",__LINE__,#v);return 1;}}while(0)
'''
MAIN=r'''
int main(void){
    const unsigned reads[]={VIDEO_REQUEST_GET_CUR,VIDEO_REQUEST_GET_MIN,VIDEO_REQUEST_GET_MAX,VIDEO_REQUEST_GET_RES,VIDEO_REQUEST_GET_DEF,VIDEO_REQUEST_GET_LEN,VIDEO_REQUEST_GET_INFO};
    uint8_t active_frame[1000]={0};
    videod_streaming_epbuf_t payload={0};
    videod_streaming_interface_t virgin={0};
    for(unsigned request=0;request<sizeof(reads)/sizeof(reads[0]);++request){
        for(unsigned stage=0;stage<=CONTROL_STAGE_ACK;++stage){
            CHECK(dispatch(VIDEO_VS_CTL_PROBE,stage,reads[request],&virgin,&payload)==0);
            CHECK(virgin.state==VS_STATE_PROBING&&commits==0);
        }
    }
    for(unsigned active=VS_STATE_COMMITTED;active<=VS_STATE_STREAMING;++active){
        videod_streaming_interface_t stm={active,0,0,512,active_frame,1000,512,{333333,512,{0}},{333333,512,{0}}};
        for(unsigned request=0;request<sizeof(reads)/sizeof(reads[0]);++request){
            for(unsigned stage=0;stage<=CONTROL_STAGE_ACK;++stage){
                CHECK(dispatch(VIDEO_VS_CTL_PROBE,stage,reads[request],&stm,&payload)==VIDEO_ERROR_NONE);
                CHECK(stm.state==active&&stm.max_payload_transfer_size==512&&stm.buffer==active_frame&&stm.bufsize==1000&&stm.offset==512);
                CHECK(stm.committed_payload.dwFrameInterval==333333&&commits==0);
            }
        }
        for(unsigned stage=0;stage<=CONTROL_STAGE_ACK;++stage){
            CHECK(dispatch(VIDEO_VS_CTL_PROBE,stage,VIDEO_REQUEST_SET_CUR,&stm,&payload)==0);
            CHECK(stm.state==active&&stm.max_payload_transfer_size==512&&stm.buffer==active_frame&&stm.bufsize==1000);
            CHECK(stm.committed_payload.dwFrameInterval==333333&&commits==0);
        }
        CHECK(stm.probe_commit_payload.dwFrameInterval==666666);
        CHECK(dispatch(VIDEO_VS_CTL_COMMIT,CONTROL_STAGE_SETUP,VIDEO_REQUEST_GET_CUR,&stm,&payload)==0);
        CHECK(read_length==34&&reply.dwFrameInterval==333333); /* PROBE候选不能冒充活动COMMIT。 */
    }
    videod_streaming_interface_t stm={VS_STATE_COMMITTED,0,0,512,active_frame,1000,512,{666666,512,{0}},{333333,512,{0}}};
    update_ok=false;
    CHECK(dispatch(VIDEO_VS_CTL_COMMIT,CONTROL_STAGE_DATA,VIDEO_REQUEST_SET_CUR,&stm,&payload)!=0);
    CHECK(stm.committed_payload.dwFrameInterval==333333&&stm.state==VS_STATE_COMMITTED);
    update_ok=true;
    reject_commit=7;
    CHECK(dispatch(VIDEO_VS_CTL_COMMIT,CONTROL_STAGE_DATA,VIDEO_REQUEST_SET_CUR,&stm,&payload)==7);
    CHECK(stm.committed_payload.dwFrameInterval==333333);
    CHECK(dispatch(VIDEO_VS_CTL_COMMIT,CONTROL_STAGE_SETUP,VIDEO_REQUEST_GET_CUR,&stm,&payload)==0&&reply.dwFrameInterval==333333);
    reject_commit=0;
    CHECK(dispatch(VIDEO_VS_CTL_COMMIT,CONTROL_STAGE_DATA,VIDEO_REQUEST_SET_CUR,&stm,&payload)==0);
    CHECK(stm.committed_payload.dwFrameInterval==666666&&stm.state==VS_STATE_COMMITTED);
    CHECK(dispatch(VIDEO_VS_CTL_COMMIT,CONTROL_STAGE_SETUP,VIDEO_REQUEST_GET_CUR,&stm,&payload)==0&&reply.dwFrameInterval==666666);
    puts("PASS: production PROBE GET/SET preserves active stream and committed snapshot; invalid COMMIT is rejected; only successful COMMIT changes active state");
    return 0;
}
'''
if __name__=='__main__':
    parser=argparse.ArgumentParser();parser.add_argument('--cc',required=True);parser.add_argument('--source',required=True);args=parser.parse_args()
    source=patch.patched_source(Path(args.source).read_text(encoding='utf-8'))
    begin=source.index('    case VIDEO_VS_CTL_PROBE:',source.index('static int handle_video_stm_cs_req('))
    end=source.index('    case VIDEO_VS_CTL_STILL_PROBE:',begin)
    body='''static int dispatch(unsigned selector,uint8_t stage,unsigned request_code,videod_streaming_interface_t*stm,videod_streaming_epbuf_t*stm_epbuf){
    const uint8_t rhport=0;request_t value={34,request_code};request_t*request=&value;
    if(request_code==VIDEO_REQUEST_GET_LEN)request->wLength=2;
    if(request_code==VIDEO_REQUEST_GET_INFO)request->wLength=1;
    switch(selector){
'''+source[begin:end]+'''default:break;}return VIDEO_ERROR_UNKNOWN;}\n'''
    with tempfile.TemporaryDirectory(prefix='p4x_probe_state_')as temp:
        p=Path(temp);(p/'test.c').write_text(PRELUDE+body+MAIN,encoding='utf-8')
        subprocess.run([args.cc,'-std=c11','-Wall',str(p/'test.c'),'-o',str(p/'test.exe')],check=True)
        raise SystemExit(subprocess.call([str(p/'test.exe')]))
