"""从生产代码提取 UVC 初始化和收尾，用替身模拟 PHY、协议栈和任务启动失败。"""
from pathlib import Path
import argparse
import subprocess
import tempfile
from test_tinyusb_transport import function
PRELUDE=r'''
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#define UVC_CAM_NUM 1
#define CFG_TUD_VIDEO 1
#define CONFIG_FORMAT_MJPEG_CAM1 1
#define UVC_FORMAT_JPEG 0
#define CONFIG_UVC_TINYUSB_TASK_CORE -1
#define CONFIG_UVC_TINYUSB_TASK_PRIORITY 5
#define CONFIG_UVC_CAM1_TASK_CORE -1
#define CONFIG_UVC_CAM1_TASK_PRIORITY 4
#define TUSB_EVENT_EXIT 1
#define TUSB_EVENT_EXIT_DONE 2
#define UVC1_EVENT_EXIT 4
#define UVC1_EVENT_EXIT_DONE 8
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM -2
#define ESP_ERR_INVALID_STATE -3
#define ESP_LOGI(...) (void)0
#define ESP_LOGE(...) (void)0
#define ESP_LOGW(...) (void)0
#define ESP_RETURN_ON_FALSE(v,code,...) do{if(!(v))return code;}while(0)
#define pdPASS 1
#define pdTRUE 1
#define tskNO_AFFINITY -1
#define portMAX_DELAY 0xffffffffu
#define pdMS_TO_TICKS(ms) (ms)
typedef int esp_err_t;
typedef int BaseType_t;
typedef unsigned EventBits_t;
static struct{bool uvc_init[1];int format[1];void *event_group,*input_lock,*phy_hdl,*tusb_task_hdl,*uvc_task_hdl[1];struct{void(*stop_cb)(void*);void*cb_ctx;}user_config[1];bool input_active[1];}s_uvc_device;
static unsigned create_calls,fail_at,waits,illegal_waits;
static int xPortGetCoreID(void){return 0;}
static void *xEventGroupCreate(void){return (void*)1;}
static void vEventGroupDelete(void *p){(void)p;}
static void *xSemaphoreCreateMutex(void){return (void*)1;}
static void vSemaphoreDelete(void *p){(void)p;}
// 用实际初始化顺序检查错误码与资源归属。只有创建成功的 PHY 才能交还一次。
#define USB_PHY_CTRL_OTG 1
#define USB_OTG_MODE_DEVICE 2
#define USB_PHY_TARGET_INT 3
#define CONFIG_TINYUSB_RHPORT_HS 1
#define USB_PHY_SPEED_HIGH 4
typedef struct {int controller,otg_mode,target,otg_speed;} usb_phy_config_t;
static int phy_result;
static bool stack_ok;
static unsigned stack_calls,phy_deleted;
static int usb_new_phy(const usb_phy_config_t *cfg,void **out){
    (void)cfg;
    if(phy_result==ESP_OK)*out=(void*)1;
    return phy_result;
}
static bool tusb_init(void){++stack_calls;return stack_ok;}
static void tusb_teardown(void){}
static int usb_del_phy(void *p){(void)p;++phy_deleted;return ESP_OK;}
static void tusb_device_task(void *p){(void)p;}
static void video_task(void *p){(void)p;}
static void vTaskDelete(void *p){(void)p;}
static int xTaskCreatePinnedToCore(void(*f)(void*),const char*n,unsigned stack,void*arg,int priority,void**handle,int core){(void)f;(void)n;(void)stack;(void)arg;(void)priority;(void)core;++create_calls;if(create_calls==fail_at){*handle=NULL;return 0;}*handle=(void*)(uintptr_t)create_calls;return pdPASS;}
static void xEventGroupSetBits(void *group,unsigned bits){(void)group;(void)bits;}
static EventBits_t xEventGroupWaitBits(void *group,unsigned bits,int clear,int all,unsigned timeout){(void)group;(void)clear;(void)all;++waits;if(timeout==portMAX_DELAY)++illegal_waits;if((bits&TUSB_EVENT_EXIT_DONE)&&!s_uvc_device.tusb_task_hdl)++illegal_waits;if((bits&UVC1_EVENT_EXIT_DONE)&&!s_uvc_device.uvc_task_hdl[0])++illegal_waits;return bits;}
esp_err_t uvc_device_deinit(void);
#define CHECK(v)do{if(!(v)){fprintf(stderr,"line %d: %s\n",__LINE__,#v);return 1;}}while(0)
'''
MAIN=r'''
int main(void){
    s_uvc_device.uvc_init[0]=true;
    // PHY 初始化失败时，不应继续启动协议栈或任何后台任务。
    phy_result=ESP_ERR_INVALID_STATE;
    stack_ok=true;
    CHECK(uvc_device_init()==ESP_ERR_INVALID_STATE);
    CHECK(!stack_calls&&!create_calls&&!waits&&!phy_deleted);
    CHECK(!s_uvc_device.event_group&&!s_uvc_device.input_lock&&!s_uvc_device.phy_hdl);
    // 若协议栈未能启动，PHY 归还一次，不等待未创建的任务。
    phy_result=ESP_OK;
    stack_ok=false;
    CHECK(uvc_device_init()==ESP_FAIL);
    CHECK(stack_calls==1&&!create_calls&&!waits&&phy_deleted==1);
    CHECK(!s_uvc_device.event_group&&!s_uvc_device.input_lock&&!s_uvc_device.phy_hdl);
    stack_ok=true;
    puts("PASS: PHY failure stops before TinyUSB init, stack failure releases PHY");
    for(unsigned failure=1;failure<=2;++failure){
        memset(&s_uvc_device,0,sizeof(s_uvc_device));s_uvc_device.uvc_init[0]=true;
        create_calls=waits=illegal_waits=0;fail_at=failure;
        CHECK(uvc_device_init()==ESP_ERR_NO_MEM);
        CHECK(illegal_waits==0&&waits==failure-1);
        CHECK(!s_uvc_device.event_group&&!s_uvc_device.input_lock&&!s_uvc_device.phy_hdl);
    }
    memset(&s_uvc_device,0,sizeof(s_uvc_device));s_uvc_device.uvc_init[0]=true;
    create_calls=waits=illegal_waits=0;fail_at=0;
    CHECK(uvc_device_init()==ESP_OK);
    CHECK(uvc_device_deinit()==ESP_OK);
    CHECK(waits==2&&illegal_waits==0);
    puts("PASS: either task creation failure returns NO_MEM and bounded cleanup waits only for existing tasks; normal init/deinit succeeds");
    return 0;
}
'''
if __name__=='__main__':
    parser=argparse.ArgumentParser();parser.add_argument('--cc',required=True);args=parser.parse_args()
    root=Path(__file__).resolve().parents[1];source=(root/'usb_device_uvc.c').read_text(encoding='utf-8-sig')
    init_phy = function(source, 'static esp_err_t usb_phy_init(' if 'static esp_err_t usb_phy_init(' in source else 'static void usb_phy_init(')
    code=PRELUDE+init_phy+function(source,'esp_err_t uvc_device_init(')+function(source,'esp_err_t uvc_device_deinit(')+MAIN
    with tempfile.TemporaryDirectory(prefix='p4x_uvc_tasks_')as temp:
        p=Path(temp);(p/'test.c').write_text(code,encoding='utf-8')
        subprocess.run([args.cc,'-std=c11','-Wall',str(p/'test.c'),'-o',str(p/'test.exe')],check=True)
        raise SystemExit(subprocess.call([str(p/'test.exe')]))
