"""为固定TinyUSB视频类生成UVC1.1/失败闭环副本；从不修改managed_components。"""
from pathlib import Path
import hashlib
import sys

EXPECTED_SHA256 = 'a1c2f4e943e2209a2cba46ce373ce8d544740b6604a17dfac35b55bf4b95b32f'


def patched_source(source: str) -> str:
    if hashlib.sha256(source.encode('utf-8')).hexdigest() != EXPECTED_SHA256:
        raise ValueError('TinyUSB video_device.c differs from locked 0.21.0~6; review this compatibility patch before upgrading')

    def replace(old: str, new: str, expected: int = 1):
        nonlocal source
        actual = source.count(old)
        if actual != expected:
            raise ValueError(f'patch anchor count {actual}, expected {expected}: {old[:80]}')
        source = source.replace(old, new)

    replace('(VIDEO_ITF_PROTOCOL_15  == itf_desc->bInterfaceProtocol)',
            '(VIDEO_ITF_PROTOCOL_UNDEFINED == itf_desc->bInterfaceProtocol)')
    # VC 状态 IN 独立于 VS 帧。P4 DWC2 的 usbd_edpt_close 不执行取消，
    # 重选唯一的 VC alt0 时保留已分配的端点，避免重复分配 FIFO。
    replace('static bool _close_vc_itf(uint8_t rhport, videod_interface_t *self)',
            '#include "freertos/FreeRTOS.h"\n#include "sc2336_vc_status.inc"\n\nstatic bool _close_vc_itf(uint8_t rhport, videod_interface_t *self)')
    replace('    TU_ASSERT(usbd_edpt_open(rhport, notif));',
            '    TU_VERIFY(notif->bEndpointAddress == SC2336_VC_STATUS_EP);\n'
            '    TU_ASSERT(usbd_edpt_open(rhport, notif));\n'
            '    sc2336_vc_status_configure(rhport, true);')
    replace('        TU_VERIFY(_close_vc_itf(rhport, &_videod_itf[ctl_idx]), VIDEO_ERROR_UNKNOWN);',
            '        if (_get_desc_vc(&_videod_itf[ctl_idx])->std.bNumEndpoints) {\n'
            '          TU_VERIFY(request->wValue == 0, VIDEO_ERROR_INVALID_REQUEST);\n'
            '          TU_VERIFY(tud_control_status(rhport, request), VIDEO_ERROR_UNKNOWN);\n'
            '          return VIDEO_ERROR_NONE;\n'
            '        }\n'
            '        TU_VERIFY(_close_vc_itf(rhport, &_videod_itf[ctl_idx]), VIDEO_ERROR_UNKNOWN);')
    replace('void videod_reset(uint8_t rhport) {\n  (void) rhport;',
            'void videod_reset(uint8_t rhport) {\n  sc2336_vc_status_configure(rhport, false);')
    replace('  /* find streaming handle */',
            '  if (ep_addr == SC2336_VC_STATUS_EP) return sc2336_vc_status_complete(result, xferred_bytes);\n'
            '  /* find streaming handle */')
    replace('  uint32_t max_payload_transfer_size;',
            '  uint32_t max_payload_transfer_size;\n  uint32_t payload_xfer_bytes; /* 本次已提交长度；bufsize非零时0表示等待尾ZLP。 */')
    replace('  if (!altnum && (VS_STATE_COMMITTED != stm->state)) {\n    TU_VERIFY(_init_vs_configuration(stm));\n  }', '  if (!altnum) {\n    if (stm->max_payload_transfer_size > 2 &&\n        (stm->state == VS_STATE_COMMITTED || stm->state == VS_STATE_STREAMING)) {\n      /* alt0只停止发送，保留已经确认的COMMIT供下一次alt1复用。 */\n      stm->state = VS_STATE_COMMITTED;\n    } else {\n      TU_VERIFY(_init_vs_configuration(stm));\n    }\n  } else {\n    TU_VERIFY(stm->max_payload_transfer_size > 2);\n  }')
    replace('static bool _open_vs_itf(uint8_t rhport, videod_streaming_interface_t *stm, uint_fast8_t altnum)',
            '#include "p4x_video_session.inc"\n\nstatic bool _open_vs_itf(uint8_t rhport, videod_streaming_interface_t *stm, uint_fast8_t altnum)')
    replace('  uint8_t const *desc = _videod_itf[stm->index_vc].beg;\n\n#ifndef TUP_DCD_EDPT_ISO_ALLOC', '  uint8_t const *desc = _videod_itf[stm->index_vc].beg;\n  const uint8_t previous_state = stm->state;\n  bool bulk_rearmed = false;\n  TU_VERIFY(p4x_video_rearm_bulk(rhport, stm, true, &bulk_rearmed));\n  if (bulk_rearmed) stm->state = previous_state;\n\n#ifndef TUP_DCD_EDPT_ISO_ALLOC')
    replace('      TU_VERIFY(TUSB_XFER_BULK == ep->bmAttributes.xfer);\n      TU_ASSERT(usbd_edpt_open(rhport, ep));', '      TU_VERIFY(TUSB_XFER_BULK == ep->bmAttributes.xfer);\n      if (!bulk_rearmed) TU_ASSERT(usbd_edpt_open(rhport, ep));')
    replace('            /* Set the negotiated value */\n            stm->max_payload_transfer_size = param->dwMaxPayloadTransferSize;', '            /* Bulk重开没有ISO alt0停流，先实际取消旧IN，再允许COMMIT发布新epoch。 */\n            bool bulk_rearmed = false;\n            TU_VERIFY(p4x_video_rearm_bulk(rhport, stm, false, &bulk_rearmed), VIDEO_ERROR_UNKNOWN);\n            /* Set the negotiated value */\n            stm->max_payload_transfer_size = param->dwMaxPayloadTransferSize;')
    # UVC1.1线上的Probe/Commit是34字节；内部48字节结构保留，避免改第三方头文件ABI。
    replace('sizeof(video_probe_and_commit_control_t)', '34 /* UVC 1.1 wire bytes */', 6)
    replace('tud_control_xfer(rhport, request, &tmp, sizeof(tmp))',
            'tud_control_xfer(rhport, request, &tmp, 34 /* UVC 1.1 wire bytes */)')
    replace('hdr->bmHeaderInfo  = 0;', 'hdr->bmHeaderInfo  = 0x80; /* EOH: last payload header byte */')
    replace('bool tud_video_n_frame_xfer(uint_fast8_t ctl_idx', '''/* 本地UVC层接收失败事件；这不是主机完成解码/归档通知。 */
extern void tud_video_frame_xfer_failed_cb(uint_fast8_t ctl_idx, uint_fast8_t stm_idx);

static void p4x_video_release_frame(videod_streaming_interface_t *stm) {
  stm->buffer = NULL;
  stm->bufsize = 0;
  stm->offset = 0;
  stm->payload_xfer_bytes = 0;
}

bool tud_video_n_frame_xfer(uint_fast8_t ctl_idx''')
    replace('  TU_ASSERT( usbd_edpt_xfer(0, ep_addr, stm_epbuf->buf, (uint16_t) pkt_len, false), 0);', '''  stm->payload_xfer_bytes = pkt_len;
  if (!usbd_edpt_xfer(0, ep_addr, stm_epbuf->buf, (uint16_t) pkt_len, false)) {
    p4x_video_release_frame(stm);
    usbd_edpt_release(0, ep_addr);
    return false; /* 没有借出帧；调用者可在下一节拍重试。 */
  }''')
    replace('  (void)result; (void)xferred_bytes;', '  /* xferred_bytes用于判断Bulk尾payload是否还需要短包终止。 */')
    replace('''  videod_streaming_epbuf_t *stm_epbuf = &_videod_streaming_epbuf[itf];

  if (stm->offset < stm->bufsize) {''', '''  videod_streaming_epbuf_t *stm_epbuf = &_videod_streaming_epbuf[itf];

  /* 取消后的旧完成事件在deferred barrier之前到达，此时没有有效帧，不得归还新会话。 */
  if (stm->bufsize == 0) return true;
  if (result != XFER_RESULT_SUCCESS || xferred_bytes != stm->payload_xfer_bytes) {
    p4x_video_release_frame(stm);
    tud_video_frame_xfer_failed_cb(stm->index_vc, stm->index_vs);
    return true;
  }
  if (stm->offset < stm->bufsize) {''')
    replace('''    TU_VERIFY(usbd_edpt_claim(rhport, ep_addr), 0);
    uint_fast16_t pkt_len = _prepare_in_payload(stm, stm_epbuf->buf);
    TU_ASSERT(usbd_edpt_xfer(rhport, ep_addr, stm_epbuf->buf, (uint16_t) pkt_len, false), 0);''', '''    if (!usbd_edpt_claim(rhport, ep_addr)) {
      p4x_video_release_frame(stm);
      tud_video_frame_xfer_failed_cb(stm->index_vc, stm->index_vs);
      return false;
    }
    uint_fast16_t pkt_len = _prepare_in_payload(stm, stm_epbuf->buf);
    stm->payload_xfer_bytes = pkt_len;
    if (!usbd_edpt_xfer(rhport, ep_addr, stm_epbuf->buf, (uint16_t) pkt_len, false)) {
      p4x_video_release_frame(stm);
      usbd_edpt_release(rhport, ep_addr);
      tud_video_frame_xfer_failed_cb(stm->index_vc, stm->index_vs);
      return false;
    }''')
    replace('''  } else {
    stm->buffer  = NULL;
    stm->bufsize = 0;
    stm->offset  = 0;
    tud_video_frame_xfer_complete_cb(stm->index_vc, stm->index_vs);''', '''  } else {
    const tusb_desc_endpoint_t *ep = (const tusb_desc_endpoint_t *)(ctl->beg + stm->desc.ep[0]);
    const uint16_t max_packet = tu_edpt_packet_size(ep);
    /* Bulk尾payload小于协商上限、却恰为USB满包时，补ZLP结束主机URB。
     * 零字节完成事件只归还帧，不再补包；ZLP完成前仍持有整帧，失败按失败归还。
     * ISO和达到dwMaxPayloadTransferSize的payload不走此分支。
     */
    if (ep->bmAttributes.xfer == TUSB_XFER_BULK && max_packet && xferred_bytes &&
        xferred_bytes < stm->max_payload_transfer_size && !(xferred_bytes % max_packet)) {
      if (!usbd_edpt_claim(rhport, ep_addr)) {
        p4x_video_release_frame(stm);
        tud_video_frame_xfer_failed_cb(stm->index_vc, stm->index_vs);
        return false;
      }
      stm->payload_xfer_bytes = 0;
      if (!usbd_edpt_xfer(rhport, ep_addr, NULL, 0, false)) {
        p4x_video_release_frame(stm);
        usbd_edpt_release(rhport, ep_addr);
        tud_video_frame_xfer_failed_cb(stm->index_vc, stm->index_vs);
        return false;
      }
      return true;
    }
    stm->buffer  = NULL;
    stm->bufsize = 0;
    stm->offset  = 0;
    tud_video_frame_xfer_complete_cb(stm->index_vc, stm->index_vs);''')
    # UVC1.1 4.3.1.1：Probe只协商，成功Commit才改变活动状态；GET不得令流停止。
    replace('  video_probe_and_commit_control_t probe_commit_payload; /* Probe and Commit control */',
            '  video_probe_and_commit_control_t probe_commit_payload; /* Probe candidate */\n  video_probe_and_commit_control_t committed_payload; /* Last successful active COMMIT */')
    replace('    case VIDEO_VS_CTL_PROBE:\n      if (stm->state != VS_STATE_PROBING) {\n        stm->state = VS_STATE_PROBING;\n      }\n\n      switch', '    case VIDEO_VS_CTL_PROBE:\n      /* Probe GET/SET不应用硬件或清除在途帧，旧COMMIT保持活动直到新COMMIT成功。 */\n      switch')
    commit_start = source.index('    case VIDEO_VS_CTL_COMMIT:', source.index('static int handle_video_stm_cs_req('))
    commit_end = source.index('    case VIDEO_VS_CTL_STILL_PROBE:', commit_start)
    commit = source[commit_start:commit_end]
    old_commit = commit
    old = '            bool bulk_rearmed = false;'
    if commit.count(old) != 1:
        raise ValueError('COMMIT rearm anchor changed')
    commit = commit.replace(old, '            const uint8_t previous_state = stm->state;\n' + old)
    commit = commit.replace('            stm->max_payload_transfer_size = param->dwMaxPayloadTransferSize;\n', '')
    old = '            if (VIDEO_ERROR_NONE == ret) {\n'
    if commit.count(old) != 1:
        raise ValueError('COMMIT success anchor changed')
    commit = commit.replace(old, old + '              stm->max_payload_transfer_size = param->dwMaxPayloadTransferSize;\n              stm->committed_payload = *param;\n')
    old = '              hdr->bmHeaderInfo  = 0x80; /* EOH: last payload header byte */\n            }'
    if commit.count(old) != 1:
        raise ValueError('COMMIT validation anchor changed')
    commit = commit.replace(old, old + ' else {\n              stm->state = previous_state;\n              return ret; /* 无效COMMIT不覆盖活动快照，并向主机返回实际错误。 */\n            }')
    old = '&stm->probe_commit_payload, 34 /* UVC 1.1 wire bytes */), VIDEO_ERROR_UNKNOWN);'
    if commit.count(old) != 2:
        raise ValueError('COMMIT transfer anchors changed')
    # SET_CUR接收候选，GET_CUR回读最后成功提交快照。
    get_cur = commit.index('        case VIDEO_REQUEST_GET_CUR:')
    commit = commit[:get_cur] + commit[get_cur:].replace('&stm->probe_commit_payload,', '&stm->committed_payload,', 1)
    source = source[:commit_start] + commit + source[commit_end:]
    replace('bool videod_control_xfer_cb(uint8_t rhport, uint8_t stage, tusb_control_request_t const * request)',
            'extern void p4x_uvc_control_trace(unsigned ctl, unsigned stage, unsigned request, unsigned value, unsigned index, unsigned length, unsigned before, unsigned after, int error, unsigned frame_bytes);\n\nbool videod_control_xfer_cb(uint8_t rhport, uint8_t stage, tusb_control_request_t const * request)')
    replace('    err = handle_video_stm_req(rhport, stage, request, itf);\n    _videod_streaming_itf[itf].error_code = (uint8_t)err;', '    const unsigned previous_state = _videod_streaming_itf[itf].state;\n    err = handle_video_stm_req(rhport, stage, request, itf);\n    if (stage == CONTROL_STAGE_SETUP || (stage == CONTROL_STAGE_DATA &&\n        (request->bRequest == VIDEO_REQUEST_SET_CUR || previous_state != _videod_streaming_itf[itf].state || err != 0))) {\n      p4x_uvc_control_trace(_videod_streaming_itf[itf].index_vc, stage, request->bRequest,\n          request->wValue, request->wIndex, request->wLength, previous_state,\n          _videod_streaming_itf[itf].state, err, _videod_streaming_itf[itf].bufsize);\n    }\n    _videod_streaming_itf[itf].error_code = (uint8_t)err;')
    # 标准实体经 VC/EP0 处理，保留原来的 VS 视频协商和 Bulk 恢复路径。
    replace('static int handle_video_ctl_req(uint8_t rhport, uint8_t stage,',
            '#include "sc2336_control.inc"\n\nstatic int handle_video_ctl_req(uint8_t rhport, uint8_t stage,')
    replace('        TU_VERIFY(_find_desc_entity(_get_desc_vc(&_videod_itf[ctl_idx]), entity_id), VIDEO_ERROR_INVALID_REQUEST);\n        return VIDEO_ERROR_NONE;',
            '        void const *vc = _get_desc_vc(&_videod_itf[ctl_idx]);\n'
            '        if (_find_desc_entity(vc, entity_id) == _end_of_control_descriptor(vc)) return VIDEO_ERROR_INVALID_UNIT;\n'
            '        return sc2336_entity_request(rhport, stage, request);')
    # 【新人导读】这里修改构建目录的 TinyUSB 副本。原始文件的校验和替换位置都要吻合。
    # Method 2 让静态图和视频共用一条传输通道。先接入独立的静态图控制处理函数，
    # 再在新帧开始时取走一次 pending。整张 JPEG 的各个分包都使用同一个 STI 标志。
    # 最后一包成功才计 completed，经过 p4x_video_release_frame 的失败才计 failed。
    # 视频类复位（videod_reset）会清除等待标记。单独重新提交视频格式没有这一步。
    # 设备计数无法说明电脑是否已经保存照片。
    replace('#include "sc2336_vc_status.inc"', '#include "sc2336_still.inc"\n#include "sc2336_vc_status.inc"')
    replace('    case VIDEO_VS_CTL_STILL_IMAGE_TRIGGER:\n', '    case VIDEO_VS_CTL_STILL_IMAGE_TRIGGER:\n      return sc2336_still_control(rhport, stage, request, stm);\n')
    replace('  hdr->FrameID   ^= 1;', '''  hdr->FrameID   ^= 1;
  hdr->StillImage = atomic_exchange(&still.pending, false);
  if (hdr->StillImage) ++still.submitted;''')
    replace('static void p4x_video_release_frame(videod_streaming_interface_t *stm) {', '''static void p4x_video_release_frame(videod_streaming_interface_t *stm) {
  if (_videod_streaming_epbuf[stm->index_vc].buf[1] & 0x20) ++still.failed;''')
    replace('    tud_video_frame_xfer_complete_cb(stm->index_vc, stm->index_vs);',
            '    if (stm_epbuf->buf[1] & 0x20) ++still.completed;\n    tud_video_frame_xfer_complete_cb(stm->index_vc, stm->index_vs);')
    replace('  sc2336_vc_status_configure(rhport, false);',
            '  atomic_store(&still.pending, false);\n  sc2336_vc_status_configure(rhport, false);')
    return source


def patched_companion_source(source: str, kind: str) -> str:
    expected = {
        'dwc2': 'c51e46d4a8266e631cad2be90ea2820450de1885dfb7d56a5d208c5d59f437a6',
        'usbd': '38de54351d81878e6543f2b022d0c39f45d28c8f0888491796398dec45e727be',
    }
    if kind not in expected or hashlib.sha256(source.encode('utf-8')).hexdigest() != expected[kind]:
        raise ValueError(f'TinyUSB {kind} differs from locked 0.21.0~6; review Bulk cancellation before upgrading')
    if kind == 'usbd':
        old = 'TU_ATTR_WEAK void tud_event_hook_cb('
        if source.count(old) != 1:
            raise ValueError('USBD event hook anchor changed')
        source = source.replace(old, 'extern void p4x_uvc_bus_event_trace(const char *name, unsigned value);\n\n' + old)
        old = '      case DCD_EVENT_BUS_RESET:\n        TU_LOG_USBD('
        if source.count(old) != 1:
            raise ValueError('USBD bus reset anchor changed')
        source = source.replace(old, '      case DCD_EVENT_BUS_RESET:\n        p4x_uvc_bus_event_trace("BUS_RESET", event.bus_reset.speed);\n        TU_LOG_USBD(')
        old = 'static void configuration_reset(uint8_t rhport) {\n'
        if source.count(old) != 1:
            raise ValueError('USBD configuration reset anchor changed')
        source = source.replace(old, old + '  p4x_uvc_bus_event_trace("CONFIG_RESET", _usbd_dev.cfg_num);\n')
    include = {'dwc2': 'p4x_dwc2_bulk_rearm.inc', 'usbd': 'p4x_usbd_bulk_rearm.inc'}[kind]
    closing = source.rfind('#endif')
    if closing < 0:
        raise ValueError('TinyUSB translation unit has no closing guard')
    extra = ''
    if kind == 'usbd':
        extra = 'uint16_t sc2336_ep0_received(void) { return _usbd_dev.ctrl_xfer.total_xferred; }\n'
    return source[:closing] + extra + '#include "' + include + '"\n\n' + source[closing:]


if __name__ == '__main__':
    if len(sys.argv) == 3:
        result = patched_source(Path(sys.argv[1]).read_text(encoding='utf-8'))
        destination = Path(sys.argv[2])
    elif len(sys.argv) == 4 and sys.argv[1] in ('--dwc2', '--usbd'):
        result = patched_companion_source(Path(sys.argv[2]).read_text(encoding='utf-8'), sys.argv[1][2:])
        destination = Path(sys.argv[3])
    else:
        raise SystemExit('usage: patch_tinyusb_video.py [--dwc2|--usbd] SOURCE DESTINATION')
    destination.write_text(result, encoding='utf-8')
