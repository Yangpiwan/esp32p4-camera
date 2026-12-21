/* 解析 J15 发送的固定长 USB 记录，按会话和偏移串行写入备用应用。
 * USB 收齐、镜像验证、选择下次启动、试运行确认分别应答。此文件不操作物理 Flash。 */
#include "j15_update.h"
#include <string.h>
#include "esp_rom_crc.h"
#ifdef ESP_PLATFORM
#include "camera_iq.h"
#include "camera_profile.h"
#include "power_log.h"
#include "esp_app_desc.h"
#endif

#define MAGIC 0x31554353u
#define HEAD_BYTES 288u
static struct {
    const uint8_t *desc;
    uint32_t state, token, total, offset;
    uint8_t hash[32], head[HEAD_BYTES];
} job;

static uint32_t get32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}

static void put32(uint8_t *p,uint32_t value)
{
    for (unsigned i=0;i<4;i++) p[i]=(uint8_t)(value>>(8*i));
}

#ifdef ESP_PLATFORM
/* EP0 和原批量接口共用校色检查，只有实际生效且能回读的设置才进入持久化流程。 */
static uint32_t rgb_command(bool set,const uint8_t *value,uint32_t *detail)
{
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
    profile_end_edit(!result && set);
    *detail=rgb[0] | ((uint32_t)rgb[1]<<8) | ((uint32_t)rgb[2]<<16);
    return result;
}

/* 预览只用 EP0 小报文，避开视频 IN 和升级 Bulk 同时排队。不会接收升级指令。 */
bool j15_preview_query(uint8_t op,uint32_t at,uint8_t *buf)
{
    if (!j15_live_allowed() || (op!=J15_POWER && at)) return false;
    uint32_t detail=0;
    if (op==10) return buf[0]<=100 && buf[1]<=100 && buf[2]<=100 && !rgb_command(true,buf,&detail);
    if (op!=J15_STATUS && op!=9 && op!=J15_POWER) return false;
    if (op==9 && rgb_command(false,NULL,&detail)!=J15_OK) return false;
    put32(buf,MAGIC); put32(buf+4,op); put32(buf+8,0x32565750);
    put32(buf+12,J15_OK); put32(buf+16,op==J15_POWER?at:detail); put32(buf+20,J15_IDLE);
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

/* 重新启动时只相信 IDF 选定的运行分区和待确认标志。 */
void j15_open(const uint8_t *description,bool pending)
{
    memset(&job,0,sizeof(job));
    job.desc=description;
    job.state=pending ? J15_TRIAL : J15_IDLE;
}

/* 中断仅丢弃未提交的候选镜像，已选定的启动分区不在这里回写。 */
void j15_cancel(void)
{
    if (job.state==J15_RECEIVING || job.state==J15_VERIFIED) {
        j15_io(J15_ABORT,NULL,0);
        j15_open(job.desc,false);
    }
}

/* 只接收本系列 P4 APP。这里检查格式和归属，完整性还需经 IDF 和整包 SHA 检查。 */
static bool compatible(const uint8_t *p)
{
    return p[0]==0xe9 && p[1]>0 && p[1]<=16 && p[12]==0x12 && !p[13] && p[23]==1 &&
        get32(p+32)==0xabcd5432 && memcmp(p+80,"function_ev_sc2336",sizeof("function_ev_sc2336"))==0 &&
        memcmp(p+48,"sc2336-j15-",11)==0 && memchr(p+48,0,32)!=NULL &&
        memcmp(p+48,job.desc+16,32)!=0;
}

/* 同一时刻只允许一笔事务。开始帧附带完整 APP 头，在擦写前核对项目与芯片。 */
static int command(uint32_t op,uint32_t id,uint32_t at,const uint8_t *p,uint32_t n)
{
    if (op==J15_STATUS) return n||at ? J15_FORMAT : J15_OK;
    if (!id || job.state==J15_RESTART) return J15_STATE;
    if (op==J15_CONFIRM || op==J15_REVERT) {
        if (job.state!=J15_TRIAL || n!=32 || at || memcmp(p,job.desc+144,32)) return J15_STATE;
        if (op==J15_CONFIRM && (j15_health()&3)!=3) return J15_PROOF;
        if (j15_io(op,NULL,0)) return J15_BOOT_ERROR;
        job.state=op==J15_CONFIRM ? J15_IDLE : J15_RESTART;
        return J15_OK;
    }
    if (op==J15_BEGIN) {
        if (job.state!=J15_IDLE) return J15_STATE;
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
        uint32_t left=job.total-job.offset;
        if (!n || n!=(left>J15_BLOCK ? J15_BLOCK : left)) return J15_SEQUENCE;
        if (!at && memcmp(p,job.head,HEAD_BYTES)) {j15_cancel(); return J15_IMAGE;}
        if (j15_io(op,p,n)) {j15_cancel(); return J15_WRITE;}
        job.offset+=n;
        return J15_OK;
    }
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

/* 包长固定，CRC 覆盖请求头前 20 字节和有效负载。应答包含运行镜像的 ELF 摘要。
 * esp_app_desc_t 的版本、项目名和 ELF SHA 偏移由设备文件的静态断言核对。 */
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
    put32(reply+16,op>=9?detail:job.offset); put32(reply+20,job.state);
    memcpy(reply+24,job.desc+16,32);
    memcpy(reply+56,job.desc+144,32);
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
