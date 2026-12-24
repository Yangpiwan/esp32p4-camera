/* 与P4 DWC2取消配套：只有硬件停止/flush成功才清core busy/claimed。
 * 不能调用现有usbd_edpt_close：DWC2的ISO分配API分支中该接口不执行取消。
 */
extern void p4x_uvc_bus_event_trace(const char *name, unsigned value);
extern bool p4x_dcd_bulk_rearm(uint8_t rhport, tusb_desc_endpoint_t const *ep, bool reset_toggle);

/* TinyUSB 核心状态必须与硬件一致。硬件未确认停止时保留占用标记。 */
bool p4x_usbd_bulk_rearm(uint8_t rhport, tusb_desc_endpoint_t const *ep, bool reset_toggle)
{
  rhport = _usbd_rhport;
  if (ep->bEndpointAddress != 0x81 || ep->bmAttributes.xfer != TUSB_XFER_BULK ||
      tu_edpt_packet_size(ep) != 512) return false;
  if (!p4x_dcd_bulk_rearm(rhport, ep, reset_toggle)) {
    p4x_uvc_bus_event_trace("BULK_REARM_FAILED", reset_toggle);
    return false;
  }
  _usbd_dev.ep_status[1][TUSB_DIR_IN] = 0;
  return true;
}

/* 队列满时明确拒绝COMMIT；不能报告成功后永远关着reset gate。 */
bool p4x_usbd_defer_func(void (*function)(void *), void *argument)
{
  dcd_event_t event = {.rhport = _usbd_rhport, .event_id = USBD_EVENT_FUNC_CALL};
  event.func_call.func = function;
  event.func_call.param = argument;
  const bool queued = queue_event(&event, false);
  if (!queued) p4x_uvc_bus_event_trace("BARRIER_QUEUE_FULL", 0);
  return queued;
}
