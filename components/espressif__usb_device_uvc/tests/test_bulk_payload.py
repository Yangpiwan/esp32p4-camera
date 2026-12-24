"""编译真实配置与TinyUSB函数，核对Linux5.4开流及Bulk尾包边界；不接触设备。"""
from pathlib import Path
import argparse
import hashlib
import importlib.util
import subprocess
import tempfile

from test_tinyusb_transport import function, STILL_STATE

ROOT = Path(__file__).resolve().parents[1]
PROJECT = ROOT.parents[1]
spec = importlib.util.spec_from_file_location('patch', ROOT / 'patch_tinyusb_video.py')
patch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(patch)

SDK = '''
#define CONFIG_UVC_SUPPORT_TWO_CAM 0
#define CONFIG_FORMAT_MJPEG_CAM1 1
#define CONFIG_UVC_CAM1_FRAMESIZE_WIDTH 1920
#define CONFIG_UVC_CAM1_FRAMESIZE_HEIGT 1080
#define CONFIG_UVC_CAM1_FRAMERATE 30
#define CONFIG_UVC_MULTI_FRAME_WIDTH_1 1280
#define CONFIG_UVC_MULTI_FRAME_HEIGHT_1 720
#define CONFIG_UVC_MULTI_FRAME_FPS_1 30
#define CONFIG_UVC_MULTI_FRAME_WIDTH_2 640
#define CONFIG_UVC_MULTI_FRAME_HEIGHT_2 480
#define CONFIG_UVC_MULTI_FRAME_FPS_2 30
#define CONFIG_UVC_MULTI_FRAME_WIDTH_3 320
#define CONFIG_UVC_MULTI_FRAME_HEIGHT_3 240
#define CONFIG_UVC_MULTI_FRAME_FPS_3 30
'''
PRELUDE = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
/* P4 GCC的__UINT_FAST16_TYPE__是32位unsigned int；部分Windows宿主是16位。 */
#define uint_fast16_t uint32_t
#define CFG_TUSB_MCU 1
#define TU_CHECK_MCU(...) 0
#define _Static_assert(c,m) typedef char static_assertion[(c)?1:-1]
#include "tusb_config.h"
#define VS_STATE_PROBING 0
#define XFER_RESULT_SUCCESS 0
#define SC2336_VC_STATUS_EP 0x83
#define sc2336_vc_status_complete(result,bytes) false /* 此夹具限定 VS 端点 */
#define TUSB_XFER_BULK 2
#define VIDEO_CS_ITF_VS_FORMAT_UNCOMPRESSED 4
#define VIDEO_CS_ITF_VS_FORMAT_MJPEG 6
#define VIDEO_CS_ITF_VS_FORMAT_FRAME_BASED 16
#define VIDEO_REQUEST_GET_MIN 0x82
#define VIDEO_REQUEST_GET_MAX 0x83
#define VIDEO_REQUEST_GET_RES 0x84
#define VIDEO_REQUEST_GET_DEF 0x87
#define TU_ASSERT(v,...) do { if (!(v)) return false; } while (0)
#define TU_VERIFY(v,...) TU_ASSERT(v)
#define CHECK(v) do { if (!(v)) { fprintf(stderr,"line %d: %s\n",__LINE__,#v); return 1; } } while (0)
typedef int xfer_result_t;
#pragma pack(push,1)
typedef struct { uint8_t bLength,bDescriptorType,bEndpointAddress;
  struct { unsigned char xfer:2,reserved:6; } bmAttributes;
  uint16_t wMaxPacketSize; uint8_t bInterval; } tusb_desc_endpoint_t;
#pragma pack(pop)
''' + STILL_STATE + r'''
typedef struct { uint8_t *buf; unsigned length,offset; } tud_video_payload_request_t;
static void tud_video_prepare_payload_cb(unsigned c,unsigned s,tud_video_payload_request_t *p) { (void)c;(void)s;(void)p; }
typedef struct { uint8_t bFormatIndex,bFrameIndex;
  unsigned wKeyFrameRate,wPFrameRate,wCompWindowSize,wDelay,dwClockFrequency,bmFramingInfo;
  unsigned bPreferedVersion,bMinVersion,bMaxVersion,bUsage,bBitDepthLuma,wCompQuality;
  uint32_t dwMaxVideoFrameSize,dwFrameInterval,dwMaxPayloadTransferSize;
} video_probe_and_commit_control_t;
typedef struct { uint16_t ep[1]; } descriptor_t;
typedef struct { descriptor_t desc; uint8_t index_vc,index_vs,state;
  uint8_t *buffer; uint32_t bufsize,offset,max_payload_transfer_size,payload_xfer_bytes;
} videod_streaming_interface_t;
typedef struct { uint8_t buf[CFG_TUD_VIDEO_STREAMING_EP_BUFSIZE]; uint64_t guard; } videod_streaming_epbuf_t;
typedef struct { uint8_t *beg; } videod_interface_t;
typedef struct { struct { unsigned bNumFormats; } stm; } tusb_desc_vs_itf_t;
typedef struct { unsigned bDescriptorSubType,bNumFrameDescriptors;
  struct { unsigned bBitsPerPixel,bDefaultFrameIndex; } uncompressed;
  struct { unsigned bDefaultFrameIndex; } mjpeg,frame_based; } tusb_desc_cs_video_fmt_t;
typedef struct { unsigned wWidth,wHeight;
  struct { unsigned bFrameIntervalType; uint32_t dwFrameInterval[3],dwDefaultFrameInterval; } uncompressed;
} tusb_desc_cs_video_frm_t;
static tusb_desc_vs_itf_t vs={{1}};
static tusb_desc_cs_video_fmt_t fmt={VIDEO_CS_ITF_VS_FORMAT_MJPEG,1,{16,1},{1},{1}};
static tusb_desc_cs_video_frm_t frm={1920,1080,{1,{333333,333333,0},333333}};
static unsigned char end_marker;
static const tusb_desc_vs_itf_t *_get_desc_vs(const videod_streaming_interface_t *s) { (void)s; return &vs; }
static const void *_end_of_streaming_descriptor(const tusb_desc_vs_itf_t *s) { (void)s; return &end_marker; }
static const void *tu_desc_next(const void *p) { return p; }
static const void *_find_desc_format(const void *b,const void *e,unsigned i) { (void)b;(void)e;(void)i; return &fmt; }
static const void *_find_desc_frame(const void *b,const void *e,unsigned i) { (void)b;(void)e;(void)i; return &frm; }
static uint8_t descriptor[]={0,7,5,0x81,2,0,2,1};
static videod_interface_t _videod_itf[]={{descriptor}};
static videod_streaming_interface_t _videod_streaming_itf[]={{{{1}},0,0,2,NULL,0,0,0}};
static videod_streaming_epbuf_t _videod_streaming_epbuf[1];
static uint32_t pending_length;
static bool pending,claim_ok=true,xfer_ok=true;
static unsigned data_transfers,zlp_transfers,completed_count,failed_count,release_count;
static uint8_t copied[240000],frame_id;
static unsigned copied_bytes,header_count;
static bool eof_seen;
static videod_streaming_interface_t *_get_instance_streaming(unsigned c,unsigned s) { (void)c;(void)s;return &_videod_streaming_itf[0]; }
static uint8_t _desc_ep_addr(const uint8_t *p) { return p[2]; }
static uint16_t tu_edpt_packet_size(const tusb_desc_endpoint_t *ep) { return ep->wMaxPacketSize & 0x7ff; }
static bool usbd_edpt_claim(unsigned r,unsigned e) { (void)r;(void)e;return claim_ok; }
static bool usbd_edpt_release(unsigned r,unsigned e) { (void)r;(void)e;++release_count;return true; }
static bool expected_still;
static bool usbd_edpt_xfer(unsigned r,unsigned e,uint8_t *buf,uint16_t len,bool isr) {
  (void)r;(void)e;(void)isr;
  if (!xfer_ok) return false;
  if (pending || len>CFG_TUD_VIDEO_STREAMING_EP_BUFSIZE) return false;
  pending=true; pending_length=len;
  if (!len) { ++zlp_transfers; return true; }
  if (len<2 || buf[0]!=2 || !(buf[1]&0x80) || eof_seen) return false;
  /* 静态图标记必须完整覆盖这一帧，不能泄漏到随后的预览帧。 */
  if (((buf[1] & 0x20) != 0) != expected_still) return false;
  if (!header_count) frame_id=buf[1]&1;
  if ((buf[1]&1)!=frame_id) return false;
  ++header_count; ++data_transfers;
  eof_seen=(buf[1]&2)!=0;
  memcpy(copied+copied_bytes,buf+2,len-2); copied_bytes+=len-2;
  return true;
}
void tud_video_frame_xfer_failed_cb(uint_fast8_t c,uint_fast8_t s) { (void)c;(void)s;++failed_count; }
void tud_video_frame_xfer_complete_cb(uint_fast8_t c,uint_fast8_t s) { (void)c;(void)s;++completed_count; }
'''
KERNEL_PRELUDE = r'''
/* --kernel-source提供的Ubuntu GPL-2.0内核函数原文，仅在临时离线测试中编译。
 * 分配器始终成功；USB/内核对象均为替身，不在固件或交付接收器中链接该函数。
 */
#include <stdlib.h>
#define DIV_ROUND_UP(a,b) (((a)+(b)-1)/(b))
#define UVC_MAX_PACKETS 32
#define UVC_URBS 5
#define __GFP_NOWARN 0
#define UVC_TRACE_VIDEO 0
#define uvc_trace(...) ((void)0)
typedef unsigned gfp_t;
struct uvc_streaming;
struct uvc_urb { void *buffer; uintptr_t dma; struct uvc_streaming *stream; };
struct fake_device { void *udev; };
struct uvc_streaming { unsigned urb_size; struct uvc_urb uvc_urb[UVC_URBS]; struct fake_device *dev; };
static unsigned kernel_allocation_calls;
static void *usb_alloc_coherent(void *dev,unsigned size,gfp_t flags,uintptr_t *dma) {
  (void)dev;(void)flags;*dma=0;++kernel_allocation_calls;return malloc(size);
}
static void uvc_free_urb_buffers(struct uvc_streaming *stream) {
  for(unsigned i=0;i<UVC_URBS;++i) { free(stream->uvc_urb[i].buffer);stream->uvc_urb[i].buffer=NULL; }
  stream->urb_size=0;
}
'''
KERNEL_WRAPPER = r'''
static unsigned linux54_alloc_size(unsigned payload,unsigned maxpacket) {
  struct fake_device device={0};struct uvc_streaming stream={0};stream.dev=&device;
  const int packets=uvc_alloc_urb_buffers(&stream,payload,maxpacket,0);
  const unsigned allocated=stream.urb_size;uvc_free_urb_buffers(&stream);
  return packets>0?allocated:0;
}
'''
MAIN = r'''
static int run_frame(unsigned length,unsigned expected_zlp) {
  static uint8_t frame[230000];for(unsigned i=0;i<sizeof(frame);++i)frame[i]=(uint8_t)(i*37+11);
  videod_streaming_interface_t *stm=&_videod_streaming_itf[0];
  const unsigned completed_before=completed_count,zlp_before=zlp_transfers;
  copied_bytes=header_count=0;eof_seen=false;
  CHECK(tud_video_n_frame_xfer(0,0,frame,length));
  const uint8_t current_id=frame_id;
  unsigned callbacks=0;
  while (pending) {
    CHECK(++callbacks<300);const unsigned len=pending_length;pending=false;
    if (len && len<stm->max_payload_transfer_size && !(len%512)) {
      CHECK(completed_count==completed_before);
      CHECK(videod_xfer_cb(0,0x81,XFER_RESULT_SUCCESS,len));
      CHECK(pending&&pending_length==0&&stm->buffer==frame&&stm->bufsize==length);
    } else CHECK(videod_xfer_cb(0,0x81,XFER_RESULT_SUCCESS,len));
  }
  CHECK(completed_count==completed_before+1&&!stm->buffer&&!stm->bufsize&&!stm->offset);
  CHECK(copied_bytes==length&&!memcmp(copied,frame,length));
  CHECK(eof_seen&&header_count>0&&frame_id==current_id);
  CHECK(zlp_transfers-zlp_before==expected_zlp);
  CHECK(_videod_streaming_epbuf[0].guard==0x123456789abcdef0ULL);
  return 0;
}
int main(void) {
  video_probe_and_commit_control_t param={0};
  videod_streaming_interface_t *stm=&_videod_streaming_itf[0];
  CHECK(_update_streaming_parameters(stm,&param));
  CHECK(param.dwMaxVideoFrameSize==1920u*1080u*2u&&param.dwFrameInterval==333333);
  CHECK(CFG_TUD_CAM1_VIDEO_STREAMING_EP_BUFSIZE==EXPECTED_PACKET);
  CHECK(param.dwMaxPayloadTransferSize==EXPECTED_PAYLOAD);
  CHECK(CFG_TUD_VIDEO_STREAMING_EP_BUFSIZE>=param.dwMaxPayloadTransferSize);
  const unsigned queries[]={VIDEO_REQUEST_GET_MIN,VIDEO_REQUEST_GET_MAX,VIDEO_REQUEST_GET_DEF};
  for(unsigned i=0;i<sizeof(queries)/sizeof(queries[0]);++i) {
    video_probe_and_commit_control_t candidate={0};
    for(unsigned step=0;step<3;++step)CHECK(_negotiate_streaming_parameters(stm,queries[i],&candidate));
    CHECK(candidate.dwMaxVideoFrameSize==param.dwMaxVideoFrameSize&&candidate.dwFrameInterval==333333);
    CHECK(candidate.dwMaxPayloadTransferSize==EXPECTED_PAYLOAD);
  }
#if TEST_BULK && TEST_ACTUAL_KERNEL
  const unsigned alloc_before=kernel_allocation_calls;
  CHECK(linux54_alloc_size(512,512)==0);
  CHECK(kernel_allocation_calls==alloc_before); /* 旧值直接失败，尚未调用成功的分配器。 */
  CHECK(linux54_alloc_size(param.dwMaxPayloadTransferSize,EXPECTED_PACKET)>0);
  CHECK(kernel_allocation_calls==alloc_before+UVC_URBS);
#endif
#if TEST_HS_BULK
  stm->max_payload_transfer_size=param.dwMaxPayloadTransferSize;
  _videod_streaming_epbuf[0].buf[0]=2;_videod_streaming_epbuf[0].buf[1]=0x80;
  _videod_streaming_epbuf[0].guard=0x123456789abcdef0ULL;
  expected_still=true;
  atomic_store(&still.pending,true);
  CHECK(run_frame(225280,0)==0);
  CHECK(!still.pending && still.submitted==1 && still.failed==0 && still.completed==1);
  expected_still=false;
  const unsigned lengths[]={1,509,510,511,1021,1022,1023,1532,2044,2554,8193,
    16381,16382,16383,16384,16892,32764,65535,65536,65537,225280};
  for(unsigned round=0;round<20;++round) {
    for(unsigned i=0;i<sizeof(lengths)/sizeof(lengths[0]);++i) {
      const unsigned tail=(lengths[i]-1)%(EXPECTED_PAYLOAD-2)+1;
      const uint8_t previous_id=_videod_streaming_epbuf[0].buf[1]&1;
      CHECK(run_frame(lengths[i],(tail+2<EXPECTED_PAYLOAD)&&!((tail+2)%512))==0);CHECK(frame_id!=(previous_id));
    }
  }
  /* ZLP提交失败仍失败归还，不能发成功通知或卡住下一帧。 */
  uint8_t final[510]={0};copied_bytes=header_count=0;eof_seen=false;
  CHECK(tud_video_n_frame_xfer(0,0,final,sizeof(final)));CHECK(pending_length==512);
  const unsigned before=completed_count;pending=false;xfer_ok=false;
  CHECK(!videod_xfer_cb(0,0x81,XFER_RESULT_SUCCESS,512));
  CHECK(failed_count==1&&completed_count==before&&stm->bufsize==0);
  xfer_ok=true;CHECK(run_frame(EXPECTED_PAYLOAD-2,0)==0);
  /* ZLP已提交后的异步失败（0字节）必须归为失败，不能写成功完成。 */
  copied_bytes=header_count=0;eof_seen=false;CHECK(tud_video_n_frame_xfer(0,0,final,sizeof(final)));
  pending=false;CHECK(videod_xfer_cb(0,0x81,XFER_RESULT_SUCCESS,512)&&pending_length==0);
  pending=false;const unsigned failed_before=failed_count,done_before=completed_count;
  CHECK(videod_xfer_cb(0,0x81,1,0));
  CHECK(failed_count==failed_before+1&&completed_count==done_before&&!stm->buffer&&!stm->bufsize);
  CHECK(run_frame(EXPECTED_PAYLOAD-2,0)==0);
  /* 端点claim失败也必须归还帧，后续正常提交不受污染。 */
  copied_bytes=header_count=0;eof_seen=false;CHECK(tud_video_n_frame_xfer(0,0,final,sizeof(final)));
  pending=false;claim_ok=false;const unsigned claim_failed_before=failed_count;
  CHECK(!videod_xfer_cb(0,0x81,XFER_RESULT_SUCCESS,512));
  CHECK(failed_count==claim_failed_before+1&&!stm->buffer&&!stm->bufsize);
  claim_ok=true;CHECK(run_frame(EXPECTED_PAYLOAD-2,0)==0);
  /* 取消先归还帧；之后到达的旧ZLP完成事件不能冒充成功帧。 */
  copied_bytes=header_count=0;eof_seen=false;CHECK(tud_video_n_frame_xfer(0,0,final,sizeof(final)));
  pending=false;CHECK(videod_xfer_cb(0,0x81,XFER_RESULT_SUCCESS,512)&&pending_length==0);
  p4x_video_release_frame(stm);pending=false;const unsigned old_complete=completed_count;
  CHECK(videod_xfer_cb(0,0x81,XFER_RESULT_SUCCESS,0)&&completed_count==old_complete);
  /* SUCCESS不代表字节完整；短完成/超长完成不能吞掉未发送字节后报整帧成功。 */
  const unsigned wrong_completions[]={0,511,513};
  for(unsigned actual=0;actual<sizeof(wrong_completions)/sizeof(wrong_completions[0]);++actual) {
    copied_bytes=header_count=0;eof_seen=false;
    CHECK(tud_video_n_frame_xfer(0,0,final,sizeof(final))&&pending_length==512);
    pending=false;const unsigned bad_before=failed_count,good_before=completed_count;
    CHECK(videod_xfer_cb(0,0x81,XFER_RESULT_SUCCESS,wrong_completions[actual]));
    CHECK(failed_count==bad_before+1&&completed_count==good_before&&!stm->bufsize&&!pending);
    CHECK(run_frame(EXPECTED_PAYLOAD-2,0)==0);
  }
  /* 中间payload短完成不得跳过缺失字节，尾ZLP也不得接受非零完成。 */
  static uint8_t multiple[EXPECTED_PAYLOAD]={0};
  copied_bytes=header_count=0;eof_seen=false;
  CHECK(tud_video_n_frame_xfer(0,0,multiple,sizeof(multiple))&&pending_length==EXPECTED_PAYLOAD);
  pending=false;const unsigned mid_bad=failed_count;
  CHECK(videod_xfer_cb(0,0x81,XFER_RESULT_SUCCESS,EXPECTED_PAYLOAD-1));
  CHECK(failed_count==mid_bad+1&&!stm->bufsize&&!pending);
  CHECK(run_frame(EXPECTED_PAYLOAD-2,0)==0);
  copied_bytes=header_count=0;eof_seen=false;CHECK(tud_video_n_frame_xfer(0,0,final,sizeof(final)));
  pending=false;CHECK(videod_xfer_cb(0,0x81,XFER_RESULT_SUCCESS,512)&&pending_length==0);
  pending=false;const unsigned zlp_bad=failed_count;
  CHECK(videod_xfer_cb(0,0x81,XFER_RESULT_SUCCESS,1));
  CHECK(failed_count==zlp_bad+1&&!stm->bufsize&&!pending);
  CHECK(run_frame(EXPECTED_PAYLOAD-2,0)==0);
#endif
  printf("PASS: packet=%u payload=%u; actual TinyUSB negotiation and payload/EOF/FID/ZLP boundaries\n",
    (unsigned)CFG_TUD_CAM1_VIDEO_STREAMING_EP_BUFSIZE,(unsigned)param.dwMaxPayloadTransferSize);
#if TEST_BULK && TEST_ACTUAL_KERNEL
  puts("PASS: exact Ubuntu5.4.0-216.236 uvc_alloc_urb_buffers: old one-packet value returns0 without allocation; negotiated payload allocates5URBs");
#endif
  return 0;
}
'''


def run(cc, source, case, sdk, expected_packet, expected_payload, kernel_function=''):
    pieces = [function(source, 'static bool _update_streaming_parameters('),
              function(source, 'static bool _negotiate_streaming_parameters('),
              function(source, 'static uint_fast16_t _prepare_in_payload('),
              function(source, 'static void p4x_video_release_frame('),
              function(source, 'bool tud_video_n_frame_xfer('),
              function(source, 'bool videod_xfer_cb(')]
    with tempfile.TemporaryDirectory(prefix='p4x_bulk_payload_') as temp:
        p = Path(temp)
        (p / 'sdkconfig.h').write_text(SDK + sdk)
        flags = '#define EXPECTED_PACKET %d\n#define EXPECTED_PAYLOAD %d\n' % (expected_packet, expected_payload)
        flags += '#define TEST_BULK %d\n#define TEST_HS_BULK %d\n' % ('bulk' in case, case == 'hs_bulk')
        flags += '#define TEST_ACTUAL_KERNEL %d\n' % bool(kernel_function)
        kernel = KERNEL_PRELUDE + kernel_function + KERNEL_WRAPPER if kernel_function else ''
        (p / 'test.c').write_text(flags + PRELUDE + kernel + '\n'.join(pieces) + MAIN, encoding='utf-8')
        subprocess.run([cc, '-std=c11', '-Wall', '-I', str(p), '-I', str(ROOT / 'tusb'),
                        str(p / 'test.c'), '-o', str(p / 'test.exe')], check=True)
        result = subprocess.run([str(p / 'test.exe')], capture_output=True, text=True)
        print(case + ': ' + result.stdout + result.stderr, end='')
        return result.returncode


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--cc', required=True)
    parser.add_argument('--source', default=str(PROJECT / 'managed_components/espressif__tinyusb/src/class/video/video_device.c'))
    parser.add_argument('--expected-hs-payload',type=int,default=16384,help='正常验收固定16384；仅旧配置RED取证时可传1024')
    parser.add_argument('--kernel-source', type=Path, help='可选：验收证据中还原的Ubuntu5.4.0-216.236 uvc_video.c，仅临时编译真实URB分配函数')
    args = parser.parse_args()
    source = patch.patched_source(Path(args.source).read_text(encoding='utf-8'))
    kernel_function = ''
    if args.kernel_source:
        raw = args.kernel_source.read_bytes()
        if hashlib.sha256(raw).hexdigest() != 'd6ba7a8c205b29c2e659c48fdc128fcf0f89b5691e6e8be155a2daa947b6e5a0':
            raise ValueError('Ubuntu发行源码与本次核对身份不同，请先独立复核')
        kernel_function = function(raw.decode('utf-8'), 'static int uvc_alloc_urb_buffers(')
    cases = [('hs_bulk', '#define CONFIG_TINYUSB_RHPORT_HS 1\n#define CONFIG_UVC_MODE_BULK_CAM1 1\n', 512, args.expected_hs_payload),
             ('fs_bulk', '#define CONFIG_UVC_MODE_BULK_CAM1 1\n', 64, 128),
             ('hs_iso', '#define CONFIG_TINYUSB_RHPORT_HS 1\n', 1023, 1023),
             ('fs_iso', '', 512, 512)]
    failed = False
    for case, sdk, packet, payload in cases:
        failed |= bool(run(args.cc, source, case, sdk, packet, payload, kernel_function))
    raise SystemExit(int(failed))
