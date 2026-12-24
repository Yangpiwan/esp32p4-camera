/* P4固定Bulk IN端点取消：由生成版DWC2编译单元包含，可访问驱动私有状态。
 * 保留FIFO分配；硬件确认停止前不归还旧buffer。所有轮询独立于RTOS tick且有界。
 */
#include "esp_rom_sys.h"

/* 每个硬件确认最多轮询 2000 次，每次未就绪延时 1 微秒。超时向上报告失败。 */
static bool p4x_dwc2_wait_bits(volatile uint32_t *reg, uint32_t mask, bool set)
{
  for (unsigned attempt = 0; attempt < 2000; ++attempt) {
    if (((*reg & mask) != 0) == set) return true;
    esp_rom_delay_us(1);
  }
  return false;
}

/* 只处理本机视频端点 0x81。成功时清空旧传输，失败时上层继续禁止复用发送区。 */
bool p4x_dcd_bulk_rearm(uint8_t rhport, tusb_desc_endpoint_t const *ep, bool reset_toggle)
{
  if (ep->bEndpointAddress != 0x81 || ep->bmAttributes.xfer != TUSB_XFER_BULK ||
      tu_edpt_packet_size(ep) != 512) return false;
  /* USB IRQ与取消在同核；portENTER_CRITICAL屏蔽本核IRQ，排除已读intr晚入队。 */
  if (rhport >= TU_ARRAY_SIZE(usb_ih) || !usb_ih[rhport] ||
      esp_intr_get_cpu(usb_ih[rhport]) != xPortGetCoreID()) return false;
  dwc2_regs_t *dwc2 = DWC2_REG(rhport);
  const unsigned epnum = 1;
  dwc2_dep_t *dep = &dwc2->epin[epnum];
  xfer_ctl_t *xfer = XFER_CTL_BASE(epnum, TUSB_DIR_IN);
  bool okay = false;
  usbd_spin_lock(false);
  if (xfer->max_size != 512) goto done;

  /* SNAK/EPDISD均确认后，最后一包ACK已停止推进；此后不对COMMIT写DATA0命令。 */
  dep->diepint = DIEPINT_INEPNE | DIEPINT_EPDISD_Msk; /* W1C：等待本轮新确认，不能误用旧标志。 */
  dep->diepctl |= DIEPCTL_SNAK;
  if (edpt_is_enabled(dep)) {
    if (!p4x_dwc2_wait_bits(&dep->diepint, DIEPINT_INEPNE, true)) goto done;
    dep->diepctl |= DIEPCTL_EPDIS;
    if (!p4x_dwc2_wait_bits(&dep->diepint, DIEPINT_EPDISD_Msk, true)) goto done;
  }
  dwc2->diepempmsk &= ~(1u << epnum); /* 停止旧帧的TX FIFO补写中断。 */
  dep->diepctl &= ~DIEPCTL_USBAEP;
  dwc2->grstctl = GRSTCTL_TXFFLSH | (epnum << GRSTCTL_TXFNUM_Pos);
  if (!p4x_dwc2_wait_bits(&dwc2->grstctl, GRSTCTL_TXFFLSH_Msk, false)) goto done;

  /* 清除硬件旧完成标志；已经入TinyUSB队列的事件由上层deferred barrier排空。 */
  dep->diepint = dep->diepint;
  xfer->buffer = NULL;
  xfer->ff = NULL;
  xfer->total_len = 0;
  xfer->iso_retry = 0;
  dep->dieptsiz = 0;
  uint32_t control = dep->diepctl;
  control &= ~(DIEPCTL_EPENA | DIEPCTL_EPDIS | DIEPCTL_CNAK |
               DIEPCTL_SD0PID_SEVNFRM | (1u << 29));
  control |= DIEPCTL_USBAEP | DIEPCTL_SNAK;
  if (reset_toggle) control |= DIEPCTL_SD0PID_SEVNFRM;
  dep->diepctl = control;
  okay = true;
done:
  usbd_spin_unlock(false);
  return okay;
}
