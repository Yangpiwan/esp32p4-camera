"""真实TinyUSB生成函数→USB包/URB边界→Ubuntu实际Bulk解码函数的离线JPEG往返。

内核原文只从--kernel-source读入临时C编译；不编入固件。时钟/元数据、队列和USB为替身，
保留实际FID/EOF/长度检查及拷贝操作；不模拟IRQ、DMA、VMware延迟或运行内核调度。
"""
import argparse
import hashlib
import io
import json
from pathlib import Path
import struct
import subprocess
import tempfile

import test_bulk_payload as payload
from test_tinyusb_transport import function


DECODER = r'''
/* 从Ubuntu GPL-2.0实际源码临时提取的四函数，下方边界替身不进入固件。 */
#include <errno.h>
#include <stdlib.h>
#ifndef ENODATA
#define ENODATA 61
#endif
#define UVC_STREAM_FID 1
#define UVC_STREAM_EOF 2
#define UVC_STREAM_ERR 64
#define UVC_QUIRK_STREAM_NO_FID 16
#define UVC_BUF_STATE_ACTIVE 1
#define UVC_BUF_STATE_READY 2
#define V4L2_FIELD_NONE 1
#define UVC_TRACE_FRAME 0
#define uvc_trace(...) ((void)0)
#define min_t(t,a,b) ((t)(a)<(t)(b)?(t)(a):(t)(b))
#define kref_get(x) (++*(x))
#define ktime_to_ns(x) (x)
typedef uint8_t u8;
struct fake_device { unsigned quirks; };
struct uvc_buffer { struct { unsigned field,sequence; struct { unsigned timestamp; } vb2_buf; } buf;
  unsigned length,bytesused,state,error,ref; uint8_t *mem; };
struct uvc_copy_op { struct uvc_buffer *buf; const uint8_t *src; uint8_t *dst; unsigned len; };
struct uvc_streaming { struct { unsigned payload_size,header_size,skip_payload,max_payload_size; uint8_t header[256]; } bulk;
  int last_fid; unsigned sequence; struct { struct { unsigned nb_invalid; } frame; } stats; struct fake_device *dev; };
struct urb { uint8_t *transfer_buffer; unsigned actual_length,transfer_buffer_length; };
struct uvc_urb { struct urb *urb; struct uvc_streaming *stream; unsigned async_operations; struct uvc_copy_op copy_operations[8]; };
static uint8_t decoder_memory[4][240000];
static struct uvc_buffer decoder_buffers[4];
static struct uvc_streaming decoder_stream;
static struct fake_device decoder_device;
static unsigned decoder_index,decoder_completed,decoder_written,decoder_phase;
static struct { struct uvc_buffer *buf; unsigned bytes,error,phase; } completed[32];
static const char *output_dir;
static unsigned uvc_video_get_time(void) { return 0; }
static void uvc_video_stats_update(struct uvc_streaming *s) { (void)s; }
static void uvc_video_clock_decode(struct uvc_streaming *s,struct uvc_buffer *b,const u8 *d,int n) { (void)s;(void)b;(void)d;(void)n; }
static void uvc_video_stats_decode(struct uvc_streaming *s,const u8 *d,int n) { (void)s;(void)d;(void)n; }
static void uvc_video_decode_meta(struct uvc_streaming *s,struct uvc_buffer *b,const u8 *d,int n) { (void)s;(void)b;(void)d;(void)n; }
static void uvc_video_next_buffers(struct uvc_streaming *s,struct uvc_buffer **b,struct uvc_buffer **m) {
  (void)s;(void)m;
  if (decoder_completed>=32) abort();
  completed[decoder_completed].buf=*b;completed[decoder_completed].bytes=(*b)->bytesused;
  completed[decoder_completed].error=(*b)->error;completed[decoder_completed].phase=decoder_phase;++decoder_completed;
  decoder_index=(decoder_index+1)%4;*b=&decoder_buffers[decoder_index];
  (*b)->bytesused=(*b)->state=(*b)->error=0;
}
'''

AFTER_DECODER = r'''
static int flush_completed(void) {
  while (decoder_written<decoder_completed) {
    unsigned i=decoder_written++;char name[1024];
    snprintf(name,sizeof(name),"%s/frame_%u_phase_%u.jpg",output_dir,i,completed[i].phase);
    FILE *f=fopen(name,"wb");CHECK(f);CHECK(fwrite(completed[i].buf->mem,1,completed[i].bytes,f)==completed[i].bytes);fclose(f);
    if(completed[i].phase==1||completed[i].phase==4)CHECK(!completed[i].error);
  }
  return 0;
}
static void decoder_reset(void) {
  memset(&decoder_stream,0,sizeof(decoder_stream));decoder_stream.last_fid=-1;
  decoder_stream.dev=&decoder_device;decoder_stream.bulk.max_payload_size=CFG_TUD_VIDEO_STREAMING_EP_BUFSIZE;
  decoder_index=0;
  for(unsigned i=0;i<4;++i) { memset(&decoder_buffers[i],0,sizeof(decoder_buffers[i]));
    decoder_buffers[i].mem=decoder_memory[i];decoder_buffers[i].length=sizeof(decoder_memory[i]); }
}
static int decoder_feed(uint8_t *bytes,unsigned actual,unsigned capacity) {
  struct urb urb={bytes,actual,capacity};struct uvc_urb wrapped={0};wrapped.urb=&urb;wrapped.stream=&decoder_stream;
  uvc_video_decode_bulk(&wrapped,&decoder_buffers[decoder_index],NULL);
  for(unsigned i=0;i<wrapped.async_operations;++i) {
    struct uvc_copy_op *op=&wrapped.copy_operations[i];memcpy(op->dst,op->src,op->len);--op->buf->ref;
  }
  return flush_completed();
}
static unsigned urb_capacity,urb_used,drop_packets;
static uint8_t urb_memory[16384];
static int usb_packets(const uint8_t *bytes,unsigned count) {
  if (!count) {
    if (drop_packets) { --drop_packets;return 0; }
    CHECK(decoder_feed(urb_memory,urb_used,urb_capacity)==0);urb_used=0;return 0;
  }
  for(unsigned begin=0;begin<count;begin+=512) {
    unsigned n=count-begin;if(n>512)n=512;
    if(drop_packets) { --drop_packets;continue; }
    CHECK(urb_used+n<=urb_capacity);memcpy(urb_memory+urb_used,bytes+begin,n);urb_used+=n;
    if(urb_used==urb_capacity||n<512) { CHECK(decoder_feed(urb_memory,urb_used,urb_capacity)==0);urb_used=0; }
  }
  return 0;
}
static int send_frame(uint8_t *frame,unsigned length,unsigned omit_zlp) {
  const unsigned before=completed_count;unsigned attempts=0;
  CHECK(tud_video_n_frame_xfer(0,0,frame,length));
  while(pending) {
    CHECK(++attempts<300);const unsigned n=pending_length;pending=false;
    if(n||!omit_zlp)CHECK(usb_packets(pending_wire,n)==0);
    CHECK(videod_xfer_cb(0,0x81,XFER_RESULT_SUCCESS,n));
  }
  CHECK(completed_count==before+1);
  return 0;
}
int main(int argc,char **argv) {
  CHECK(argc==5);output_dir=argv[2];urb_capacity=(unsigned)atoi(argv[3]);
  const unsigned omit_zlp=(unsigned)atoi(argv[4]);CHECK(urb_capacity>=512&&urb_capacity<=16384&&!(urb_capacity%512));
  FILE *f=fopen(argv[1],"rb");CHECK(f);static uint8_t frame[230000];unsigned length=(unsigned)fread(frame,1,sizeof(frame),f);fclose(f);
  CHECK(length>65536&&length<=225280&&frame[0]==255&&frame[1]==216&&frame[length-2]==255&&frame[length-1]==217);
  videod_streaming_interface_t *stm=&_videod_streaming_itf[0];video_probe_and_commit_control_t mode={0};
  CHECK(_update_streaming_parameters(stm,&mode)&&mode.dwMaxPayloadTransferSize==16384);
  stm->max_payload_transfer_size=mode.dwMaxPayloadTransferSize;
  _videod_streaming_epbuf[0].buf[0]=2;_videod_streaming_epbuf[0].buf[1]=128;
  decoder_reset();decoder_phase=1;
  CHECK(send_frame(frame,length,omit_zlp)==0);
  CHECK(decoder_completed==1&&completed[0].bytes==length&&!memcmp(completed[0].buf->mem,frame,length));
  CHECK(send_frame(frame,length,omit_zlp)==0);
  CHECK(decoder_completed==2&&completed[1].bytes==length&&!memcmp(completed[1].buf->mem,frame,length));
  /* 主机在payload中途才接流，首帧不作完整性承诺；下一整帧必须恢复。 */
  decoder_reset();urb_used=0;drop_packets=1;decoder_phase=2;
  CHECK(send_frame(frame,length,omit_zlp)==0);
  const unsigned after_partial=decoder_completed;
  /* 丢失帧头后显式给合法短payload分界再重同步；不声称固件会自动发送此测试包。
   * 5.4在skip_payload且header_size=0时忽略ZLP，不能承诺任意中途接流立即恢复。
   */
  const uint8_t sync_header[]={2,(uint8_t)(128|2|(_videod_streaming_epbuf[0].buf[1]&1))};
  CHECK(usb_packets(sync_header,sizeof(sync_header))==0);
  decoder_phase=3;CHECK(send_frame(frame,length,omit_zlp)==0);CHECK(send_frame(frame,length,omit_zlp)==0);
  CHECK(decoder_completed>after_partial&&completed[decoder_completed-1].bytes==length);
  CHECK(!memcmp(completed[decoder_completed-1].buf->mem,frame,length));
  /* 停止/重新开始的协议状态重置；实际IRQ/控制器取消由独立故障测试覆盖。 */
  decoder_reset();urb_used=0;decoder_phase=4;CHECK(send_frame(frame,length,omit_zlp)==0);
  CHECK(completed[decoder_completed-1].bytes==length&&!memcmp(completed[decoder_completed-1].buf->mem,frame,length));
  printf("PASS real JPEG %u bytes, payload16384/packet512/URB%u, complete frames/restart; injected mid-stream loss then explicit short-boundary recovery\n",length,urb_capacity);
  return 0;
}
'''


def padded_jpeg(data, target):
    amount = target - len(data)
    if amount < 0 or 0 < amount < 4:
        raise ValueError('invalid requested JPEG padding')
    additions = []
    while amount:
        size = min(amount, 65537)
        if amount - size in (1, 2, 3):
            size -= 4
        additions.append(b'\xff\xfe' + struct.pack('>H', size - 2) + bytes(size - 4))
        amount -= size
    return data[:2] + b''.join(additions) + data[2:]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', required=True)
    parser.add_argument('--kernel-source', required=True, type=Path)
    parser.add_argument('--jpeg-fixture', required=True, type=Path, help='非用户图像的SYNTHETIC 1080p JPEG，原长度需64..200KiB')
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--omit-zlp', action='store_true', help='仅故障注入：丢弃ZLP，预期失败')
    args = parser.parse_args()
    from PIL import Image
    kernel = args.kernel_source.read_bytes()
    if hashlib.sha256(kernel).hexdigest() != 'd6ba7a8c205b29c2e659c48fdc128fcf0f89b5691e6e8be155a2daa947b6e5a0':
        raise ValueError('Kernel source identity differs from verified Ubuntu5.4.0-216.236')
    raw = args.jpeg_fixture.read_bytes()
    if not 65536 < len(raw) < 200*1024:
        raise ValueError('JPEG fixture must be64..200KiB to exercise actual-sized frames')
    with Image.open(io.BytesIO(raw)) as image:
        image.load()
        assert image.size == (1920,1080)
    original = (payload.PROJECT/'managed_components/espressif__tinyusb/src/class/video/video_device.c').read_text(encoding='utf-8')
    source = payload.patch.patched_source(original)
    pieces = [function(source, signature) for signature in (
        'static bool _update_streaming_parameters(', 'static uint_fast16_t _prepare_in_payload(',
        'static void p4x_video_release_frame(', 'bool tud_video_n_frame_xfer(', 'bool videod_xfer_cb(')]
    decoder_pieces = [function(kernel.decode(), signature) for signature in (
        'static int uvc_video_decode_start(', 'static void uvc_video_decode_data(',
        'static void uvc_video_decode_end(', 'static void uvc_video_decode_bulk(')]
    prelude = payload.PRELUDE
    prelude = prelude.replace(function(prelude,'static bool usbd_edpt_xfer('),r'''
static uint8_t pending_wire[CFG_TUD_VIDEO_STREAMING_EP_BUFSIZE];
static bool usbd_edpt_xfer(unsigned r,unsigned e,uint8_t *buf,uint16_t n,bool isr) {
  (void)r;(void)e;(void)isr;
  if(pending||!xfer_ok||n>sizeof(pending_wire))return false;
  pending=true;pending_length=n;if(n)memcpy(pending_wire,buf,n);return true;
}''')
    flags='#define TEST_HS_BULK 1\n#define TEST_BULK 1\n'
    report=dict(source='SYNTHETIC Pillow JPEG, not sensor data',passed=False,hardware_opened=False,
        actual_runtime_kernel_tested=False,actual_kernel_functions_compiled=True,omit_zlp_fault=args.omit_zlp,
        midstream_fault_recovery_requires_injected_short_boundary=True,cases=[])
    with tempfile.TemporaryDirectory(prefix='p4x_bulk_jpeg_') as directory:
        folder=Path(directory)
        (folder/'sdkconfig.h').write_text(payload.SDK+'\n#define CONFIG_TINYUSB_RHPORT_HS 1\n#define CONFIG_UVC_MODE_BULK_CAM1 1\n')
        (folder/'roundtrip.c').write_text(flags+prelude+DECODER+'\n'.join(decoder_pieces)+'\n'.join(pieces)+AFTER_DECODER,encoding='utf-8')
        subprocess.run([args.cc,'-std=c11','-Wall','-I',str(folder),'-I',str(payload.ROOT/'tusb'),str(folder/'roundtrip.c'),'-o',str(folder/'roundtrip.exe')],check=True)
        sizes=[]
        for residue in (510,1022,0):
            size=len(raw)+(residue-len(raw))%16382
            if 0<size-len(raw)<4:size+=16382
            sizes.append(size)
        sizes.append(220*1024)
        for size in sizes:
            jpeg=padded_jpeg(raw,size)
            with Image.open(io.BytesIO(jpeg)) as image:image.load();assert image.size==(1920,1080)
            input_file=folder/('input_%d.jpg'%size);input_file.write_bytes(jpeg)
            for urb in (1024,8192,16384):
                output=folder/('result_%d_%d'%(size,urb));output.mkdir()
                done=subprocess.run([str(folder/'roundtrip.exe'),str(input_file),str(output),str(urb),str(int(args.omit_zlp))],capture_output=True,text=True)
                record=dict(jpeg_bytes=size,urb_bytes=urb,exit_code=done.returncode,log=done.stdout+done.stderr)
                report['cases'].append(record)
                print(record['log'],end='')
                if done.returncode:
                    args.output.write_text(json.dumps(report,indent=2),encoding='utf-8')
                    return done.returncode
                count=0
                startup_partial=0
                for file in output.glob('frame_*.jpg'):
                    data=file.read_bytes()
                    if '_phase_2.' in file.name or ('_phase_3.' in file.name and data!=jpeg):
                        startup_partial+=1
                        continue
                    assert data==jpeg
                    with Image.open(io.BytesIO(data)) as image:image.load();assert image.size==(1920,1080)
                    count+=1
                assert count>=4
                record.update(strict_decoded_complete_frames=count,startup_incomplete_frames=startup_partial,
                    complete_frames_byte_equal=True,jpeg_sha256=hashlib.sha256(jpeg).hexdigest())
    report['passed']=True
    args.output.write_text(json.dumps(report,indent=2),encoding='utf-8')
    return 0


if __name__=='__main__':
    raise SystemExit(main())
