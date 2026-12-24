/* 新Bulk会话先取消旧端点，再经TinyUSB事件队列屏障开放transport复用。 */
extern uint32_t p4x_uvc_session_reset_begin(uint_fast8_t ctl_idx);
extern void p4x_uvc_session_reset_end(uint_fast8_t ctl_idx, uint32_t token);
extern bool p4x_usbd_defer_func(void (*function)(void *), void *argument);
extern bool p4x_usbd_bulk_rearm(uint8_t rhport, tusb_desc_endpoint_t const *ep, bool reset_toggle);

/* USB 任务按队列顺序执行。参数最低位是相机号，其余位是取消编号，用来排除迟到的旧通知。 */
static void p4x_video_reset_barrier(void *argument)
{
  const uintptr_t value = (uintptr_t)argument;
  p4x_uvc_session_reset_end(value & 1u, (uint32_t)(value >> 1));
}

/* 查找批量传输端点并取消旧帧。rearmed 为真只说明硬件已重新就绪，
 * 还要等队列处理完旧事件才可发新帧。硬件失败或通知无法入队都返回 false。 */
static bool p4x_video_rearm_bulk(uint8_t rhport, videod_streaming_interface_t *stm,
                                bool reset_toggle, bool *rearmed)
{
  *rearmed = false;
  const uint8_t *desc = _videod_itf[stm->index_vc].beg;
  for (unsigned index = 0; index < TU_ARRAY_SIZE(stm->desc.ep); ++index) {
    const uint16_t offset = stm->desc.ep[index];
    if (!offset) continue;
    const tusb_desc_endpoint_t *ep = (const tusb_desc_endpoint_t *)(desc + offset);
    if (ep->bmAttributes.xfer != TUSB_XFER_BULK) continue;
    /* 与上层复制/提交共用input_lock；gate打开前，不允许另一个CPU复用transport。 */
    const uint32_t token = p4x_uvc_session_reset_begin(stm->index_vc);
    if (!token) return false;
    stm->state = VS_STATE_PROBING;
    if (!p4x_usbd_bulk_rearm(rhport, ep, reset_toggle)) return false;
    stm->buffer = NULL;
    stm->bufsize = 0;
    stm->offset = 0;
    *rearmed = true;
    /* 此调用排在取消前已入队的完成事件之后；只有屏障到达才递增epoch、开放新提交。 */
    return p4x_usbd_defer_func(p4x_video_reset_barrier,
                               (void *)(uintptr_t)((token << 1) | stm->index_vc));
  }
  return true;
}
