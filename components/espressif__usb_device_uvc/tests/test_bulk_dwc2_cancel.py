"""执行产品DWC2/core取消函数，MMIO边界模拟NAK/disable/flush确认与超时。"""
from pathlib import Path
import argparse
import subprocess
import tempfile
ROOT=Path(__file__).resolve().parents[1]
PRELUDE=r'''
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#define TU_ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define TUSB_XFER_BULK 2
#define TUSB_DIR_IN 1
#define DIEPCTL_SNAK (1u<<27)
#define DIEPCTL_CNAK (1u<<26)
#define DIEPCTL_EPENA (1u<<31)
#define DIEPCTL_EPDIS (1u<<30)
#define DIEPCTL_USBAEP (1u<<15)
#define DIEPCTL_SD0PID_SEVNFRM (1u<<28)
#define DIEPINT_INEPNE (1u<<6)
#define DIEPINT_EPDISD_Msk (1u<<1)
#define GRSTCTL_TXFFLSH (1u<<5)
#define GRSTCTL_TXFFLSH_Msk GRSTCTL_TXFFLSH
#define GRSTCTL_TXFNUM_Pos 6
#define DATA_PID (1u<<16)
typedef struct{uint8_t bEndpointAddress;struct{unsigned xfer;}bmAttributes;uint16_t wMaxPacketSize;}tusb_desc_endpoint_t;
typedef struct{volatile uint32_t diepctl,diepint,dieptsiz;}dwc2_dep_t;
typedef struct{dwc2_dep_t epin[2];volatile uint32_t grstctl,diepempmsk;}dwc2_regs_t;
typedef struct{uint8_t*buffer;void*ff;uint16_t total_len,max_size;uint8_t interval,iso_retry;}xfer_ctl_t;
static dwc2_regs_t hardware;
static xfer_ctl_t xfer_status[2][2];
#define DWC2_REG(rh) (&hardware)
#define XFER_CTL_BASE(ep,dir) (&xfer_status[(ep)][(dir)])
static void *usb_ih[2]={(void*)1,(void*)1};
static int current_cpu,irq_cpu,lock_depth;
static unsigned delay_calls;
static int fail_stage;
static unsigned nak_delays,disable_delays;
static bool final_ack;
static unsigned fifo_address=2000;
static struct{uint8_t ep_status[2][2];}_usbd_dev;
static uint8_t _usbd_rhport=1;
void p4x_uvc_bus_event_trace(const char*name,unsigned value){(void)name;(void)value;}
#define USBD_EVENT_FUNC_CALL 9
typedef struct{uint8_t rhport,event_id;struct{void(*func)(void*);void*param;}func_call;}dcd_event_t;
static bool queue_event(const dcd_event_t*event,bool isr){(void)event;(void)isr;return true;}
static int xPortGetCoreID(void){return current_cpu;}
static int esp_intr_get_cpu(void*h){(void)h;return irq_cpu;}
static uint16_t tu_edpt_packet_size(const tusb_desc_endpoint_t*ep){return ep->wMaxPacketSize;}
static bool edpt_is_enabled(const dwc2_dep_t*ep){return (ep->diepctl&DIEPCTL_EPENA)!=0;}
static void usbd_spin_lock(bool isr){(void)isr;++lock_depth;}
static void usbd_spin_unlock(bool isr){(void)isr;--lock_depth;}
static void mmio_clear_intr(dwc2_dep_t*ep,uint32_t mask){ep->diepint&=~mask;}
void esp_rom_delay_us(uint32_t us){
    (void)us;++delay_calls;
    dwc2_dep_t*ep=&hardware.epin[1];
    if((ep->diepctl&DIEPCTL_SNAK)&&!(ep->diepint&DIEPINT_INEPNE)&&fail_stage!=1){
        if(++nak_delays>=2){ep->diepint|=DIEPINT_INEPNE;if(final_ack){ep->diepctl^=DATA_PID;final_ack=false;}}
    }
    if((ep->diepctl&DIEPCTL_EPDIS)&&fail_stage!=2){if(++disable_delays>=2){ep->diepint|=DIEPINT_EPDISD_Msk;ep->diepctl&=~DIEPCTL_EPENA;}}
    if((hardware.grstctl&GRSTCTL_TXFFLSH)&&fail_stage!=3)hardware.grstctl&=~GRSTCTL_TXFFLSH;
}
#define CHECK(v)do{if(!(v)){fprintf(stderr,"line %d: %s\n",__LINE__,#v);return 1;}}while(0)
static uint8_t previous[1000];
static void prepare(int fail){
    memset(&hardware,0,sizeof(hardware));memset(xfer_status,0,sizeof(xfer_status));
    hardware.epin[1].diepctl=DIEPCTL_EPENA|DIEPCTL_USBAEP|512;
    hardware.epin[1].diepint=DIEPINT_INEPNE|DIEPINT_EPDISD_Msk; /* 故意留旧标志；必须先W1C。 */
    hardware.diepempmsk=2;
    xfer_status[1][1].buffer=previous;xfer_status[1][1].ff=(void*)2;
    xfer_status[1][1].total_len=512;xfer_status[1][1].max_size=512;
    _usbd_dev.ep_status[1][1]=3;
    fail_stage=fail;delay_calls=nak_delays=disable_delays=0;final_ack=true;lock_depth=0;current_cpu=irq_cpu=0;
}
'''
MAIN=r'''
int main(void){
    tusb_desc_endpoint_t ep={0x81,{2},512};
    prepare(0);
    CHECK(p4x_usbd_bulk_rearm(1,&ep,false));
    CHECK(delay_calls>=5&&delay_calls<6000&&lock_depth==0);
    CHECK(xfer_status[1][1].buffer==NULL&&xfer_status[1][1].ff==NULL&&xfer_status[1][1].total_len==0);
    CHECK(_usbd_dev.ep_status[1][1]==0&&fifo_address==2000);
    CHECK(hardware.epin[1].diepctl&DATA_PID); /* 最后ACK在SNAK后推进，COMMIT必须保留它。 */
    CHECK(!(hardware.epin[1].diepctl&DIEPCTL_SD0PID_SEVNFRM));
    prepare(0);CHECK(p4x_usbd_bulk_rearm(1,&ep,true));
    CHECK(hardware.epin[1].diepctl&DIEPCTL_SD0PID_SEVNFRM); /* SET_INTERFACE重置DATA0。 */
    for(int stage=1;stage<=3;++stage){
        prepare(stage);CHECK(!p4x_usbd_bulk_rearm(1,&ep,false));
        CHECK(delay_calls>=2000&&delay_calls<6000&&lock_depth==0);
        CHECK(xfer_status[1][1].buffer==previous&&xfer_status[1][1].total_len==512&&_usbd_dev.ep_status[1][1]==3);
    }
    prepare(0);irq_cpu=1;CHECK(!p4x_usbd_bulk_rearm(1,&ep,false));
    CHECK(delay_calls==0&&xfer_status[1][1].buffer==previous&&_usbd_dev.ep_status[1][1]==3);
    puts("PASS: real DWC2/core cancel bounds all waits, clears stale flags, preserves post-ACK PID for COMMIT, resets DATA0 for SET_INTERFACE, refuses cross-core IRQ, retains ownership on every timeout");
    return 0;
}
'''
if __name__=='__main__':
    parser=argparse.ArgumentParser();parser.add_argument('--cc',required=True);args=parser.parse_args()
    driver=(ROOT/'compat'/'p4x_dwc2_bulk_rearm.inc').read_text(encoding='utf-8-sig')
    driver=driver.replace('  dep->diepint = DIEPINT_INEPNE | DIEPINT_EPDISD_Msk;', '  mmio_clear_intr(dep, DIEPINT_INEPNE | DIEPINT_EPDISD_Msk);')
    driver=driver.replace('  dep->diepint = dep->diepint;', '  mmio_clear_intr(dep, dep->diepint);')
    core=(ROOT/'compat'/'p4x_usbd_bulk_rearm.inc').read_text(encoding='utf-8-sig')
    with tempfile.TemporaryDirectory(prefix='p4x_bulk_dwc2_')as temp:
        p=Path(temp);(p/'esp_rom_sys.h').write_text('void esp_rom_delay_us(unsigned);',encoding='utf-8')
        (p/'test.c').write_text(PRELUDE+driver+core+MAIN,encoding='utf-8')
        subprocess.run([args.cc,'-std=c11','-Wall','-I',str(p),str(p/'test.c'),'-o',str(p/'test.exe')],check=True)
        raise SystemExit(subprocess.call([str(p/'test.exe')]))
