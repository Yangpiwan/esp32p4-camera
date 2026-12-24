/**
 * @file  j15_device.c
 * @brief 收发 J15 维护报文，把电脑传来的新固件写进备用区，校验后安排重启和试运行。
 *
 * 【新人导读】J15 是相机连接电脑的 USB 口。电脑可以通过同一根线看视频（UVC），
 * 也可以用维护接口（WinUSB）发送命令。更新程序时要先停止预览。
 *   1) update_task 收齐一条请求，交给 j15_update.c 检查格式和升级顺序。
 *   2) 需要写入时，j15_io 等采集任务停下摄像头，把新程序写入断电后还能保存的 Flash。
 *      升级使用两个可轮换的分区 A 和 B。写入的是备用区，当前运行的程序仍保留。
 *   3) 校验通过后还要收到 BOOT，才会选择下次启动的分区。重启后新程序先试运行。
 *   4) 维护任务 update_task 启动后才开始计时，最多等 120 秒。任务创建失败时需另行复位。电脑确认前，板端必须发完过一帧视频，
 *      并处理过一次锐度读取。超时则请求退回旧程序。画面是否正确还需在电脑上检查。
 */
#include "j15_update.h"
#include "camera_profile.h"
#include "power_log.h"
#include "chip_temperature.h"
#include <stdatomic.h>
#include <stddef.h>
#include <string.h>
#include <sys/ioctl.h>
/* 下列 SDK 入口头间接提供停流命令、任务计时和 USB 维护接口，需保留。 */
#include "esp_video_ioctl.h"  // IWYU pragma: keep
#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_log.h"
#include "mbedtls/sha256.h"
#include "freertos/FreeRTOS.h"  // IWYU pragma: keep
#include "freertos/task.h"
#include "tusb.h"  // IWYU pragma: keep

/* 编译期核对 esp_app_desc_t 结构布局：J15 协议按固定偏移读版本(16)、项目名(48)、ELF 摘要(144)，
 * IDF 升级导致偏移变化时直接编译报错，防止协议读串。 */
_Static_assert(offsetof(esp_app_desc_t,version)==16 && offsetof(esp_app_desc_t,project_name)==48 &&
               offsetof(esp_app_desc_t,app_elf_sha256)==144,"J15 app descriptor");
static atomic_bool ready,freeze,detached,delivered,answered;
/* 上面几个标志在采集任务、USB 回调和升级任务之间共享，用原子读写避免同时改动时读到中间值。
 * ready 表示 USB 服务已启动，freeze 要求暂停采集，detached 记住曾经断线。
 * delivered 记录板端发完过整帧，answered 只标记本次维护应答发完。两者都不能说明电脑已处理数据。 */
extern atomic_bool j15_read_sharp; /* 由 camera_iq.c 在处理锐度当前值读取后置位。 */
static atomic_int stopped;          /* 摄像头停流结果。0 尚无结果，1 成功，−1 失败。 */
static atomic_uint last_sent;       /* 最近一次发完视频帧的系统时钟计数，用来判断预览是否刚刚停止。 */
static const esp_partition_t *target; /* 升级目标分区（当前不运行的那块 A/B） */
static esp_ota_handle_t handle;       /* 这次固件写入的操作编号，由 esp_ota_begin 创建，结束或中止后失效。 */
static bool writing,restart,revert;   /* writing=正在写数据；restart=收尾后重启；revert=要回退 */
static atomic_bool pending;           /* 新固件处于"试运行待确认"状态 */
/* 备用区写入后先做第一次校验。选择引导分区前重读一次，避免误选已变化的内容。 */
static uint8_t committed_hash[32]; /* 已校验镜像的 SHA-256（主机给的期望值） */
static uint32_t checked_bytes;     /* 通过校验的文件字节数。为 0 时不能选择备用区启动。 */
/* 状态位 8..9 标识实际运行区，避免上位机把写入完成误当成切换完成。 */
static uint32_t running_slot; /* 运行槽位：1=工厂区 2=OTA0 3=OTA1 */
static uint8_t rx[J15_RECORD],tx[J15_ACK],scratch[1024]; /* 请求、应答各用一块内存，另留 1024 字节分批读回文件。 */

/**
 * @brief 记录板端 UVC 整帧发送完成事件，供升级前判断是否仍在传输。
 * 只有完整 UVC 帧回调能置位 delivered，不能代替主机的图像验收。
 */
void j15_frame_sent(void)
{
    atomic_store(&last_sent,xTaskGetTickCount());
    atomic_store(&delivered,true);
}

/**
 * @brief 把各模块的状态合成一个 32 位整数，随维护应答返回给电脑。
 * @return 位 0、1 表示本次启动后是否发完过一帧、是否读过锐度。位 2～6 是参数存档状态。
 *         位 8～9 指出运行分区，位 10、11 固定为 1。位 12～31 由 chip_temperature.c 填入。
 *         升级前后比较实际运行分区，能看出重启后有没有切到新程序。
 */
uint32_t j15_health(void)
{
    return chip_temperature_health() | profile_flags() | (1u<<10) | (1u<<11) | (running_slot<<8) | (atomic_load(&delivered)?1u:0u) | (atomic_load(&j15_read_sharp)?2u:0u);
}
/**
 * @brief USB 断开事件回调：置"已拔出"，升级循环据此取消当前传输。
 */
void j15_detached(void) { atomic_store(&detached,true); }
/**
 * @brief 视频服务启动成功后，通知升级任务可以检查连接。若还在试运行，实时控制仍需等待确认。
 */
void j15_usb_ready(void) { atomic_store(&ready,true); }
/**
 * @brief 查询参数、取快照等操作共用这个检查，避免和试运行、升级同时修改相机状态。
 * @return USB 服务已启动，且没有待确认的程序、采集也未因升级暂停时返回 true。
 */
bool j15_live_allowed(void)
{
    return atomic_load(&ready) && !atomic_load(&pending) && !atomic_load(&freeze);
}
/**
 * @brief 查询升级是否冻结了采集（UVC 侧据此拒绝开流/出帧）。
 */
bool j15_busy(void) { return atomic_load(&freeze); }

/**
 * @brief 采集任务在处理下一帧之前查看升级请求。正常预览时直接返回。
 * 升级时让采集任务自己停止摄像头数据通道（CSI），并把结果交给升级任务。
 * 停流失败时不允许擦写。无论成功或失败，这个任务都会定时让出处理器，等重启后再恢复采集。
 * @param fd 摄像头设备打开后得到的编号，驱动据此停止对应的视频流。
 */
void j15_capture_checkpoint(int fd)
{
    if (!j15_busy()) return;
    int type=V4L2_BUF_TYPE_VIDEO_CAPTURE;
    int result=ioctl(fd,VIDIOC_STREAMOFF,&type);
    atomic_store(&stopped,result==0 ? 1 : -1);
    for (;;) vTaskDelay(pdMS_TO_TICKS(100)); /* 每次休眠 100 毫秒，留下处理时间给升级任务。 */
}

/**
 * @brief 从备用分区把刚写入的文件读回来，检查它与电脑发送的文件是否一致。
 * SHA-256 可根据整个文件算出 32 字节摘要。这里一边读一边算，每次最多读 1024 字节，
 * 不必把整个文件再装进内存。最后一块只读取文件剩下的字节。
 * @param length 需要核对的文件大小，单位为字节。
 * @param expected 电脑在 BEGIN 命令中给出的文件摘要。
 * @return 所有读取和计算步骤成功且摘要相同才返回 true。
 */
static bool verify_flash(uint32_t length,const uint8_t *expected)
{
    mbedtls_sha256_context c;
    uint8_t actual[32];
    mbedtls_sha256_init(&c);
    int rc=mbedtls_sha256_starts(&c,0);
    for (uint32_t at=0; !rc && at<length; ) {
        uint32_t n=length-at>sizeof(scratch) ? sizeof(scratch) : length-at;
        if (esp_partition_read(target,at,scratch,n)!=ESP_OK) {rc=-1; break;}
        rc=mbedtls_sha256_update(&c,scratch,n);
        at+=n;
    }
    if (!rc) rc=mbedtls_sha256_finish(&c,actual);
    mbedtls_sha256_free(&c);
    return !rc && memcmp(actual,expected,32)==0;
}

/**
 * @brief 升级前按 partitions_j15.csv 核对程序分区和启动记录区，避免把固件写错位置。
 * A、B 两区用于轮换升级，另有 8192 字节记录引导程序下次该从哪里启动。
 * @return true 表示地址和容量符合要求，且 target 是一块没有在运行的升级分区。
 */
static bool layout_matches(void)
{
    const esp_partition_t *a=esp_partition_find_first(ESP_PARTITION_TYPE_APP,ESP_PARTITION_SUBTYPE_APP_OTA_0,NULL);
    const esp_partition_t *b=esp_partition_find_first(ESP_PARTITION_TYPE_APP,ESP_PARTITION_SUBTYPE_APP_OTA_1,NULL);
    const esp_partition_t *meta=esp_partition_find_first(ESP_PARTITION_TYPE_DATA,ESP_PARTITION_SUBTYPE_DATA_OTA,NULL);
    const esp_partition_t *running=esp_ota_get_running_partition();
    target=esp_ota_get_next_update_partition(NULL);
    return a && b && meta && running && target && a->address==0xc20000 && b->address==0xe00000 &&
           meta->address==0xc10000 && meta->size==8192 && a->size==J15_LIMIT && b->size==J15_LIMIT &&
           (running->address==0x10000 || running==a || running==b) &&
           (target==a || target==b) && target->address!=running->address;
}

/**
 * @brief 协议检查通过后，执行一条升级命令。写完文件、校验通过、选中启动分区是三个不同的结果。
 *
 *   BEGIN   等采集停止，再准备可写的备用区。
 *   DATA    按顺序写当前这块文件内容。
 *   VERIFY  结束写入，检查固件格式，并读回整个文件核对摘要。
 *   BOOT    再次核对后选择下次启动分区，交给升级任务重启。
 *   ABORT   放弃尚未选作启动程序的文件，安排重启恢复采集。
 *   CONFIRM 电脑认可试运行结果，标记新程序有效。
 *   REVERT  先检查是否有可退回的程序，再安排回退。
 *
 * @param op 命令编号，见 j15_update.h。
 * @param data DATA 传文件块，VERIFY 传 32 字节摘要，其他命令传 NULL。
 * @param size 单位为字节。BEGIN、VERIFY 传整个文件大小，DATA 传本块大小。
 * @return 0 表示本步成功，非 0 由 j15_update.c 转成电脑能识别的错误码。
 */
__attribute__((noinline)) int j15_io(int op,const uint8_t *data,uint32_t size)
{
    switch (op) {
    case J15_BEGIN:
        if (pending || writing || j15_busy() || !layout_matches()) return -1;
        /* 若距上一次发完视频帧还不到 750 毫秒，先拒绝升级。稍后仍须单独检查停流结果。 */
        if (atomic_load(&delivered) &&
            (TickType_t)(xTaskGetTickCount()-atomic_load(&last_sent))<pdMS_TO_TICKS(750)) return -1;
        if (!profile_pause()) return -1; /* 暂停参数保存，防止升级中途写 Flash */
        /* 参数和电源记录都可能写 Flash。先等电源任务完成手头的操作，再通知采集任务停流。 */
        power_pause();
        atomic_store(&freeze,true);
        for (int i=0; i<200 && !atomic_load(&stopped);i++) vTaskDelay(pdMS_TO_TICKS(10)); /* 每 10 毫秒查一次，最多约 2 秒。 */
        /* 只有确认停流成功才调用 esp_ota_begin。已经要求暂停后再出错，必须重启才能恢复预览。 */
        if (atomic_load(&stopped)!=1 || esp_ota_begin(target,size,&handle)!=ESP_OK) {
            restart=true;
            return -1;
        }
        checked_bytes=0;
        writing=true;
        return 0;
    case J15_DATA:
        return writing ? esp_ota_write(handle,data,size) : -1;
    case J15_VERIFY:
        if (!writing) return -1;
        writing=false; /* 结束写入后，即使校验出错，也不能继续使用原来的写入编号。 */
        if (esp_ota_end(handle)!=ESP_OK || !verify_flash(size,data)) return -1;
        memcpy(committed_hash,data,sizeof(committed_hash));
        checked_bytes=size;
        return 0;
    case J15_BOOT:
        /* 选槽前重读校验一次，防止校验后 Flash 内容又变了 */
        if (!target || writing || !checked_bytes || !verify_flash(checked_bytes,committed_hash)) return -1;
        if (esp_ota_set_boot_partition(target)!=ESP_OK) return -1;
        restart=true;
        return 0;
    case J15_ABORT:
        if (writing) esp_ota_abort(handle);
        checked_bytes=0;
        writing=false;
        restart=true;
        return 0;
    case J15_CONFIRM:
        /* 电脑确认后先把程序标为有效，再清除 pending。升级任务便不再因 120 秒期限触发回退。 */
        if (!pending || esp_ota_mark_app_valid_cancel_rollback()!=ESP_OK) return -1;
        pending=false;
        /* 允许电源任务从接下来的有效样本开始累计历史，试运行期间的样本不会补写。 */
        power_confirm();
        return 0;
    case J15_REVERT:
        if (!pending || !esp_ota_check_rollback_is_possible()) return -1;
        restart=revert=true;
        return 0;
    default: return -1;
    }
}

/**
 * @brief USB 驱动 TinyUSB 发送维护数据后回调，记录本地是否发完这条应答。
 * @param idx 维护接口序号，只使用第 0 路。
 * @param sent 本次发送的字节数。必须等于 96，升级任务才会把这条回复视为发完。
 */
void tud_vendor_tx_cb(uint8_t idx,uint32_t sent)
{
    if (idx==0 && sent==J15_ACK) atomic_store(&answered,true);
}

/**
 * @brief 开机创建的维护任务。把多次 USB 读取拼成一条 4096 字节请求，处理后回 96 字节。
 * 上传中断线或收包间隔超过 15 秒，取消还没选作启动程序的上传。
 * 另一条独立期限用于新固件试运行，从任务开始算起。即使 USB 还没启动，超时也会请求回退。
 * @param unused 系统的任务入口参数，这里不需要传入数据。
 */
static void update_task(void *unused)
{
    uint32_t used=0; /* rx 缓冲里已收到的字节数 */
    int64_t last=esp_timer_get_time(), deadline=last+120000000; /* 计时单位为微秒。last 跟踪收包进度，deadline 是这次试运行固定的截止时刻。 */
    while (!restart) {
        int64_t now=esp_timer_get_time();
        if (pending && now>=deadline) {revert=true; break;} /* 试运行超时未确认 → 回退 */
        if (!atomic_load(&ready)) {vTaskDelay(pdMS_TO_TICKS(20)); continue;}
        bool online=tud_ready() && tud_vendor_mounted();
        /* 拔出或离线就取消。只有存在部分数据或正在升级时才检查 15 秒空闲超时。 */
        if (atomic_exchange(&detached,false) || !online || ((used || j15_busy()) && now-last>15000000)) {
            if (used && online) tud_vendor_read_flush();
            used=0;
            j15_cancel();
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        /* 电脑暂时没有发送数据时，等 2 毫秒再检查。下一轮先检查试运行是否超时。 */
        if (tud_vendor_available()==0) {vTaskDelay(pdMS_TO_TICKS(2)); continue;}
        used+=tud_vendor_read(rx+used,sizeof(rx)-used);
        last=now;
        if (used<sizeof(rx)) continue; /* 没凑齐 J15_RECORD(4096) 字节继续收 */
        j15_packet(rx,used,tx); /* 处理一整包并填应答 */
        used=0;
        last=esp_timer_get_time();
        /* 清除上次的发送标志，再把本次应答交给 USB。写入发送队列后还要等本地发送完成。 */
        atomic_store(&answered,false);
        if (tud_vendor_write(tx,sizeof(tx))!=sizeof(tx)) {j15_cancel(); continue;}
        tud_vendor_write_flush();
        for (int i=0; i<400 && !atomic_load(&answered) && tud_ready(); i++) vTaskDelay(pdMS_TO_TICKS(2));
        if (!atomic_load(&answered)) j15_cancel(); /* 最多等约 800 毫秒。没等到发送完成，只取消仍可取消的上传。 */
    }
    vTaskDelay(pdMS_TO_TICKS(300));
    /* 已经退出收包循环。需要回退时先请求切回旧程序，若该调用返回，下面仍会执行普通重启。 */
    if (revert) {
        ESP_LOGW("J15","Trial not accepted, rollback requested");
        esp_ota_mark_app_invalid_rollback_and_reboot();
    }
    esp_restart(); /* 升级收尾统一重启，重建采集管线 */
}

/**
 * @brief app_main 先调用这里。读取本次从哪个分区启动，再检查是否为待确认的新程序。
 * 正常启动允许电源任务记历史，试运行则等电脑确认。升级任务在相机初始化前就开始计时。
 * @return true 表示后台任务已创建。分区无法识别、试运行状态读取失败或建任务失败会返回 false。
 */
bool j15_start(void)
{
    const esp_partition_t *running=esp_ota_get_running_partition();
    if (!running) return false;
    if (running->address==0x10000) running_slot=1;      /* 工厂分区 */
    else if (running->address==0xc20000) running_slot=2; /* OTA0 */
    else if (running->address==0xe00000) running_slot=3; /* OTA1 */
    else return false;
    esp_ota_img_states_t state;
    if (running->subtype!=ESP_PARTITION_SUBTYPE_APP_FACTORY) {
        if (esp_ota_get_state_partition(running,&state)!=ESP_OK) return false;
        pending=state==ESP_OTA_IMG_PENDING_VERIFY; /* 上次升级后还没被 CONFIRM */
    }
    if (!pending) power_confirm();
    j15_open((const uint8_t *)esp_app_get_description(),pending); /* 登记版本/摘要信息 */
    /* 与 TinyUSB 在同一核提交端点，避免两个核并发修改控制器状态。 */
    return xTaskCreatePinnedToCore(update_task,"j15_update",7168,NULL,4,NULL,CONFIG_UVC_TINYUSB_TASK_CORE)==pdPASS;
}
