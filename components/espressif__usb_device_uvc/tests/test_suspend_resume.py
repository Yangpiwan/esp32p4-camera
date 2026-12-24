"""对产品suspend/resume回调注入有/无活动流，验证恢复时重新启动输入。"""
# 模拟总线挂起前是否在推流。恢复时只有原先活动的输入才应重新启动。
from pathlib import Path
import argparse
import subprocess
import tempfile


def function(source, signature):
    start=source.index(signature)
    end=source.index('{',start)+1
    depth=1
    while depth:
        depth+=(source[end]=='{')-(source[end]=='}')
        end+=1
    return source[start:end]


PRELUDE=r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#define UVC_CAM_NUM 1
static void sc2336_vc_preview(bool frame){(void)frame;}
#define UVC_FRAME_NUM 1
#define ESP_OK 0
#define portMAX_DELAY 0
#define xSemaphoreTake(...) (void)0
#define xSemaphoreGive(...) (void)0
#define ESP_LOGI(...) (void)0
#define ESP_LOGE(...) (void)0
#define ESP_LOGW(...) (void)0
#define atomic_store(p,v) (*(p)=(v))
#define atomic_load(p) (*(p))
typedef int esp_err_t;
static bool usb_streaming=true;
/* 测试中日志参数不会求值，使用宏模拟枚举状态。 */
#define tud_mounted() true
static unsigned start_count,stop_count;
static bool input_active=true;
static int start_ok=1;
static bool tud_video_n_streaming(unsigned ctl,unsigned stm){(void)ctl;(void)stm;return usb_streaming;}
static int start_input(int fmt,int width,int height,int rate,void *ctx){(void)fmt;(void)width;(void)height;(void)rate;(void)ctx;++start_count;input_active=start_ok;return start_ok?0:-1;}
static void stop_input(void *ctx){(void)ctx;++stop_count;input_active=false;}
static struct { bool suspended; bool input_active[1]; void *input_lock; bool reset_pending[1]; unsigned reset_token[1],session_epoch[1],committed_frame_index[1]; int format[1]; struct{int(*start_cb)(int,int,int,int,void*);void(*stop_cb)(void*);void*cb_ctx;}user_config[1]; }s_uvc_device={.suspended=false,.input_active={true},.input_lock=0,.committed_frame_index={1},.format={0},.user_config={{start_input,stop_input,0}}};
static const struct{int width,height,rate;}UVC_FRAMES_INFO[1][1]={{{1920,1080,30}}};
#define CHECK(value) do {if(!(value)){fprintf(stderr,"line %d: %s\n",__LINE__,#value);return 1;}}while(0)
'''
MAIN=r'''
int main(void){
    tud_suspend_cb(false);
    CHECK(!input_active && stop_count==1);
    tud_resume_cb();
    CHECK(input_active && start_count==1 && !s_uvc_device.suspended);
    usb_streaming=false;
    CHECK(uvc_sync_input(0)==ESP_OK && !input_active);
    usb_streaming=true; /* alt0之后直接alt1，没有第二次COMMIT。 */
    CHECK(uvc_sync_input(0)==ESP_OK && input_active && start_count==2);
    usb_streaming=false;
    tud_suspend_cb(false);
    tud_resume_cb();
    CHECK(!input_active && start_count==2);
    usb_streaming=true;start_ok=0;
    tud_suspend_cb(false);
    tud_resume_cb();
    CHECK(!input_active && s_uvc_device.suspended && start_count==3);
    puts("PASS: active stream resumes input; stopped stream stays stopped; failed resume stays paused");
    return 0;
}
'''


if __name__=='__main__':
    parser=argparse.ArgumentParser();parser.add_argument('--cc',required=True);args=parser.parse_args()
    root=Path(__file__).resolve().parents[1]
    source=(root/'usb_device_uvc.c').read_text(encoding='utf-8-sig')
    helper=function(source,'static esp_err_t uvc_sync_input(') if 'static esp_err_t uvc_sync_input(' in source else ''
    code=PRELUDE+helper+function(source,'void tud_suspend_cb(')+function(source,'void tud_resume_cb(')+MAIN
    with tempfile.TemporaryDirectory(prefix='p4x_uvc_suspend_')as temp:
        p=Path(temp);(p/'test.c').write_text(code,encoding='utf-8')
        subprocess.run([args.cc,'-std=c11','-Wall',str(p/'test.c'),'-o',str(p/'test.exe')],check=True)
        raise SystemExit(subprocess.call([str(p/'test.exe')]))
