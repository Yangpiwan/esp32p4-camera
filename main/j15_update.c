/**
 * @file  j15_update.c
 * @brief 检查电脑发来的维护命令，决定能否执行，并告诉电脑相机现在处理到哪一步。
 *
 * 【新人导读】先看 j15_packet() 怎样检查一条完整请求，再看 command() 怎样按顺序处理升级。
 * 例如文件还没收完，电脑就让相机校验，程序会回报状态不对，避免使用半个程序。
 * 实际写入由 j15_device.c 的 j15_io() 完成。本文件记录文件大小、已写位置和升级编号。
 * 预览时的小请求走 USB 的控制端点 EP0，可查状态、读写红绿蓝微调值或查询电源。
 * 升级用的程序文件始终从批量通道接收。
 */
#include "j15_update.h"
#include <string.h>
#include "esp_rom_crc.h"
#ifdef ESP_PLATFORM
#include "camera_iq.h"
#include "camera_profile.h"
#include "power_log.h"
#include "esp_app_desc.h"
#endif

#define MAGIC 0x31554353u /* 包头的固定标记 "SCU1"，用于识别这类报文。 */
#define HEAD_BYTES 288u   /* 程序文件开头 288 字节，含文件头和应用描述区，供写入前核对型号和版本。 */
/* 同一时刻只处理一份升级文件。每次收到下一条命令都会核对这里的进度。 */
static struct {
    const uint8_t *desc;   /* 运行镜像的 esp_app_desc_t 原始字节 */
    uint32_t state, token, total, offset; /* 当前步骤、上传编号、文件总字节数、下一块应从第几个字节开始。 */
    uint8_t hash[32], head[HEAD_BYTES];   /* 电脑提供的文件摘要（SHA-256），以及第一块数据必须重复携带的文件头。 */
} job;

/**
 * @brief 读 4 个字节并拼成一个整数。协议采用小端格式，最低的 8 位放在最前面。
 */
static uint32_t get32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}
/**
 * @brief 将 value 拆成 4 个字节写到 p，低位在前，保持和电脑的读取顺序一致。
 */
static void put32(uint8_t *p,uint32_t value)
{
    for (unsigned i=0;i<4;i++) p[i]=(uint8_t)(value>>(8*i));
}

#ifdef ESP_PLATFORM
/**
 * @brief 命令 9 读红绿蓝微调值，命令 10 改微调值，和预览期间的控制请求共用这条处理路径。
 * 自动白平衡会根据画面自行调色。这时只允许把三个通道都恢复到中间值 50，避免手动与自动相互干扰。
 * @param set true 表示修改，false 表示查询。
 * @param value 写入时依次传红、绿、蓝三项，每项 0～100。读取时传 NULL。
 * @param detail 输出结果。低三个字节依次存红、绿、蓝，仅在命令成功后使用。
 * @return J15_OK 成功。当前不允许修改时返回 J15_STATE，读写微调值失败返回 J15_WRITE。
 */
static uint32_t rgb_command(bool set,const uint8_t *value,uint32_t *detail)
{
    /* 先取得操作许可，防止升级或恢复参数时又插入一次修改。即使只读，结束时也要释放。 */
    if (!profile_begin_edit()) return J15_STATE;
    uint8_t rgb[3]={0};
    int32_t automatic=0;
    if (set) memcpy(rgb,value,3);
    bool reset=rgb[0]==50 && rgb[1]==50 && rgb[2]==50;
    uint32_t result=J15_STATE;
    if (!camera_iq_access(IQ_AWB,false,&automatic) && (!set || !automatic || reset)) {
        result=camera_rgb(rgb,set)==IQ_OK ? J15_OK:J15_WRITE;
        if (!result && set && camera_rgb(rgb,false)) result=J15_WRITE;
    }
    /* 写入后还要读回。两步都成功才通知保存任务，实际写入断电存储还要等待。 */
    profile_end_edit(!result && set);
    *detail=rgb[0] | ((uint32_t)rgb[1]<<8) | ((uint32_t)rgb[2]<<16);
    return result;
}

/**
 * @brief 在预览期间用 USB 控制端点（EP0）处理短请求，避免和升级文件混用收发缓冲区。
 * @param op J15_STATUS 查状态，9 读 RGB，10 写 RGB，J15_POWER 查电源。
 * @param at 电源记录序号，0 取实时数据。其他命令必须传 0。
 * @param buf 写 RGB 时读取前 3 字节。查询时填入 96 字节应答。
 * @return true 表示写入操作成功或查询结果已备好。参数不合法、升级占用或操作失败返回 false。
 */
bool j15_preview_query(uint8_t op,uint32_t at,uint8_t *buf)
{
    if (!j15_live_allowed() || (op!=J15_POWER && at)) return false;
    uint32_t detail=0;
    if (op==10) return buf[0]<=100 && buf[1]<=100 && buf[2]<=100 && !rgb_command(true,buf,&detail);
    if (op!=J15_STATUS && op!=9 && op!=J15_POWER) return false;
    if (op==9 && rgb_command(false,NULL,&detail)!=J15_OK) return false;
    put32(buf,MAGIC); put32(buf+4,op); put32(buf+8,0x32565750);
    put32(buf+12,J15_OK); put32(buf+16,op==J15_POWER?at:detail); put32(buf+20,J15_IDLE);
    /* 从第 24 字节偏移开始的 64 字节，由电源的 16 个整数或当前程序的版本和摘要共用。 */
    if (op==J15_POWER) {
        uint32_t fields[16];
        power_read(at,fields);
        for (int i=0;i<16;i++) put32(buf+24+4*i,fields[i]);
    } else {
        const esp_app_desc_t *desc=esp_app_get_description();
        memcpy(buf+24,desc->version,32);
        memcpy(buf+56,desc->app_elf_sha256,32);
    }
    put32(buf+88,j15_health());
    put32(buf+92,esp_rom_crc32_le(0,buf,92));
    return true;
}
#endif

/**
 * @brief 按本次实际运行的程序重新登记版本。上一次中断的上传需要从头开始。
 * @param description 正在运行的程序描述区地址，保留供后续应答读取。
 * @param pending 引导程序标出的待确认状态。为 true 时只能先处理试运行。
 */
void j15_open(const uint8_t *description,bool pending)
{
    memset(&job,0,sizeof(job));
    job.desc=description;
    job.state=pending ? J15_TRIAL : J15_IDLE;
}

/**
 * @brief 只取消还在收数据或校验后尚未选择启动分区的上传。
 * 取消时安排重启，并清除内存中的进度。若已执行 BOOT，这里不会把启动分区改回去。
 */
void j15_cancel(void)
{
    if (job.state==J15_RECEIVING || job.state==J15_VERIFIED) {
        j15_io(J15_ABORT,NULL,0);
        j15_open(job.desc,false);
    }
}

/**
 * @brief 擦写前检查程序文件头，确认芯片、项目名和版本格式符合这台相机。
 * @param p 文件开头至少 288 字节。偏移 32 起是程序描述区，版本从 48 开始，项目名从 80 开始。
 * @return true 表示通过这一步且版本字段与当前程序不同。这里不比较版本新旧，完整文件稍后再校验。
 */
static bool compatible(const uint8_t *p)
{
    return p[0]==0xe9 && p[1]>0 && p[1]<=16 && p[12]==0x12 && !p[13] && p[23]==1 &&
        get32(p+32)==0xabcd5432 && memcmp(p+80,"function_ev_sc2336",sizeof("function_ev_sc2336"))==0 &&
        memcmp(p+48,"sc2336-j15-",11)==0 && memchr(p+48,0,32)!=NULL &&
        memcmp(p+48,job.desc+16,32)!=0;
}

/**
 * @brief 按当前升级步骤决定是否接受这条命令。每次只执行一条，失败时让电脑根据错误码处理。
 * @param op 命令编号。STATUS 只查状态，不改变上传进度。
 * @param id 电脑给本次上传的非零编号，后续文件块必须带相同编号。
 * @param at 文件中的字节偏移，从 0 开始。DATA、VERIFY 和 BOOT 必须与下一待写位置一致。
 * @param p 请求里的有效数据，内容由命令决定。
 * @param n 有效数据字节数，和固定的报文长度分开计算。
 * @return J15_OK 表示这一步完成。其他返回码见 j15_update.h。
 */
static int command(uint32_t op,uint32_t id,uint32_t at,const uint8_t *p,uint32_t n)
{
    if (op==J15_STATUS) return n||at ? J15_FORMAT : J15_OK;
    if (!id || job.state==J15_RESTART) return J15_STATE;
    if (op==J15_CONFIRM || op==J15_REVERT) {
        /* 确认或回退前，核对当前程序记录的 ELF 摘要，防止处理针对另一版程序的指令。
         * ELF 是编译链接产生的文件，这个摘要和上传的整个固件文件摘要用途不同。 */
        if (job.state!=J15_TRIAL || n!=32 || at || memcmp(p,job.desc+144,32)) return J15_STATE;
        if (op==J15_CONFIRM && (j15_health()&3)!=3) return J15_PROOF; /* 确认前要求板端发完过一帧，也处理过锐度读请求。 */
        if (j15_io(op,NULL,0)) return J15_BOOT_ERROR;
        job.state=op==J15_CONFIRM ? J15_IDLE : J15_RESTART;
        return J15_OK;
    }
    if (op==J15_BEGIN) {
        if (job.state!=J15_IDLE) return J15_STATE;
        /* 开始包依次带文件总长（4 字节）、文件摘要（32 字节）和文件头。先核对，再允许擦写。 */
        if (at || n!=36+HEAD_BYTES || get32(p)<HEAD_BYTES+32 || get32(p)>J15_LIMIT ||
            !compatible(p+36)) return J15_IMAGE;
        if (j15_io(op,NULL,get32(p))) return J15_WRITE;
        job.token=id;
        job.offset=0;
        job.total=get32(p);
        memcpy(job.hash,p+4,32);
        memcpy(job.head,p+36,HEAD_BYTES);
        job.state=J15_RECEIVING;
        return J15_OK;
    }
    if ((job.state!=J15_RECEIVING && job.state!=J15_VERIFIED) || job.token!=id) return J15_STATE;
    if (op==J15_ABORT && !n) {j15_cancel(); return J15_OK;}
    if (at!=job.offset) return J15_SEQUENCE;
    if (op==J15_DATA && job.state==J15_RECEIVING) {
        /* 除最后一块外，每块必须正好 4000 字节。首块从文件头重传，写成功后才更新进度。 */
        uint32_t left=job.total-job.offset;
        if (!n || n!=(left>J15_BLOCK ? J15_BLOCK : left)) return J15_SEQUENCE;
        if (!at && memcmp(p,job.head,HEAD_BYTES)) {j15_cancel(); return J15_IMAGE;} /* 首块复核镜像头 */
        if (j15_io(op,p,n)) {j15_cancel(); return J15_WRITE;}
        job.offset+=n;
        return J15_OK;
    }
    /* 全部字节写完才校验。通过后还要等电脑下达 BOOT 命令，才会改下次启动的分区。 */
    if (op==J15_VERIFY && job.state==J15_RECEIVING && !n && job.offset==job.total) {
        if (j15_io(op,job.hash,job.total)) {j15_cancel(); return J15_INTEGRITY;}
        job.state=J15_VERIFIED;
        return J15_OK;
    }
    if (op==J15_BOOT && job.state==J15_VERIFIED && !n) {
        if (j15_io(op,NULL,0)) {j15_cancel(); return J15_BOOT_ERROR;}
        job.state=J15_RESTART;
        return J15_OK;
    }
    return J15_STATE;
}

/**
 * @brief 收到完整请求后，先检查包头、数据长度和 CRC32 校验值，再分发命令并准备应答。
 * CRC32 用来发现传输中损坏的数据。请求校验覆盖前 20 字节和偏移 24 开始的有效数据。
 * @param packet 请求缓冲区。首 24 字节依次是标记、命令、编号、偏移、有效长度和校验值。
 * @param n 收到的总字节数。不是完整的 4096 字节或校验失败时，保留默认的格式错误。
 * @param reply 输出 96 字节。最后 4 字节是对前 92 字节计算的校验值。
 */
void j15_packet(const uint8_t *packet,uint32_t n,uint8_t *reply)
{
    uint32_t op=0,id=0,rc=J15_FORMAT,detail=0;
    if (n==J15_RECORD && get32(packet)==MAGIC) {
        op=get32(packet+4);
        id=get32(packet+8);
        uint32_t bytes=get32(packet+16);
        if (bytes<=J15_BLOCK &&
            esp_rom_crc32_le(esp_rom_crc32_le(0,packet,20),packet+24,bytes)==get32(packet+20)) {
#ifdef ESP_PLATFORM
            if (op==J15_POWER) {
                detail=get32(packet+12);
                rc=(!id || bytes) ? J15_FORMAT : job.state==J15_IDLE ? J15_OK:J15_STATE;
            } else if (op==9 || op==10) {
                if (!id || get32(packet+12) || bytes!=(op==9?0:3)) rc=J15_FORMAT;
                else if (job.state!=J15_IDLE) rc=J15_STATE;
                else rc=rgb_command(op==10,packet+24,&detail);
            } else
#endif
            rc=command(op,id,get32(packet+12),packet+24,bytes);
        }
    }
    put32(reply,MAGIC); put32(reply+4,op); put32(reply+8,id); put32(reply+12,rc);
    /* 升级回复带下一待写位置。查询或微调命令在相同位置返回序号或 RGB 数值。 */
    put32(reply+16,op>=9?detail:job.offset); put32(reply+20,job.state);
    memcpy(reply+24,job.desc+16,32);   /* 版本串 */
    memcpy(reply+56,job.desc+144,32);  /* ELF SHA-256 */
#ifdef ESP_PLATFORM
    /* 仅 17 号命令成功时复用版本和摘要区。状态查询和升级应答保持原格式。 */
    if (op==J15_POWER && rc==J15_OK) {
        uint32_t fields[16];
        power_read(detail,fields);
        for (int i=0;i<16;i++) put32(reply+24+4*i,fields[i]);
    }
#endif
    put32(reply+88,j15_health());
    put32(reply+92,esp_rom_crc32_le(0,reply,92));
}
