/* 单口固件升级。帧协议和状态由一个任务持有，USB 回调只报告事件。 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
enum { J15_RECORD=4096, J15_ACK=96, J15_BLOCK=4000, J15_LIMIT=0x1e0000 };
enum { J15_POWER=17 }; /* 只读，at 为 0 取实时，否则为历史序号。 */
enum { J15_STATUS=1, J15_BEGIN, J15_DATA, J15_VERIFY, J15_BOOT, J15_ABORT, J15_CONFIRM, J15_REVERT };
enum { J15_IDLE, J15_RECEIVING, J15_VERIFIED, J15_RESTART, J15_TRIAL };
enum { J15_OK, J15_FORMAT, J15_STATE, J15_IMAGE, J15_SEQUENCE, J15_WRITE, J15_INTEGRITY, J15_BOOT_ERROR, J15_PROOF };
void j15_open(const uint8_t *description, bool pending);
void j15_cancel(void);
void j15_packet(const uint8_t *packet, uint32_t n, uint8_t *reply);
int j15_io(int command, const uint8_t *data, uint32_t size);
uint32_t j15_health(void);
bool j15_start(void);
bool j15_live_allowed(void);
bool j15_busy(void);
void j15_capture_checkpoint(int fd);
void j15_usb_ready(void);
void j15_frame_sent(void);
void j15_detached(void);
