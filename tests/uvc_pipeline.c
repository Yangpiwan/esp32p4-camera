// 测试替身记录参数和返回状态，使控制请求能沿生产代码进入 ISP。运行结果只能说明模拟输入下的行为。
/* 离线回归。使用真实 IDF 的类型、生成的 ECO5 配置、板端 EP0 处理与 ISP 映射。
 * 只替代硬件传输、设备读写、锁和 AGC 状态接口。单线程，不模拟真实时序。 */
#include "pipeline_types.h"
#include "camera_iq.h"
#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
#undef ESP_LOGE
#undef ESP_LOGI
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGI(...) ((void)0)
#define _lock_acquire(p) ((void)(p))
#define _lock_release(p) ((void)(p))

void *memset(void *out,int x,size_t n) { for(size_t i=0;i<n;i++) ((uint8_t*)out)[i]=x; return out; }
void *memcpy(void *dst,const void *src,size_t n) {
    for(size_t i=0;i<n;i++) ((uint8_t*)dst)[i]=((const uint8_t*)src)[i];
    return dst;
}
int strcmp(const char *a,const char *b) { while(*a && *a==*b){a++;b++;} return (unsigned char)*a-(unsigned char)*b; }

int memcmp(const void *a,const void *b,size_t n) {
    const unsigned char *x=a,*y=b;
    for(size_t i=0;i<n;i++) if(x[i]!=y[i]) return (int)x[i]-y[i];
    return 0;
}
static esp_video_isp_ccm_t ccm;
/* 模拟器不映射 NVS，持久化由 ProfileProbe 在实际板上单独核验。 */
bool profile_begin_edit(void) {return true;}
void profile_end_edit(bool ok) {(void)ok;}
static int colors[4],gain,rows=560,agc=1;
static bool fail_write,fail_agc,fail_read;
static bool fail_sharp_once;
static esp_video_isp_sharpen_t edges;
static esp_video_isp_bf_t bayer;
static esp_video_isp_wb_t wb;
static esp_video_isp_gamma_ext_t gamma_buffer;

/* 只接受官方接口类型、节点和数据长度。读失败和写失败分别注入。 */
static int mock_ioctl(int fd,uint32_t cmd,struct v4l2_ext_controls *group)
{
    if (group->count!=1 || (cmd!=(uint32_t)VIDIOC_S_EXT_CTRLS && cmd!=(uint32_t)VIDIOC_G_EXT_CTRLS)) return -1;
    struct v4l2_ext_control *c=group->controls;
    bool wr=cmd==(uint32_t)VIDIOC_S_EXT_CTRLS;
    if (wr?fail_write:fail_read) return -1;
    if (c->id==V4L2_CID_EXPOSURE) {
        if (fd!=12 || group->ctrl_class!=V4L2_CID_CAMERA_CLASS) return -1;
        if (wr) { if (c->value<8 || c->value>1194) return -1; rows=c->value; }
        else c->value=rows;
        return 0;
    }
    if (c->id==V4L2_CID_GAIN) {
        if (fd!=12 || group->ctrl_class!=V4L2_CID_USER_CLASS) return -1;
        if (wr) {if (c->value<0 || c->value>192) return -1; gain=c->value;}
        else c->value=gain;
        return 0;
    }
    if (fd!=11 || group->ctrl_class!=V4L2_CID_USER_CLASS) return -1;
    if (c->id==V4L2_CID_USER_ESP_ISP_CCM && c->size==sizeof(ccm)) {
        if(wr) memcpy(&ccm,c->p_u8,sizeof(ccm)); else memcpy(c->p_u8,&ccm,sizeof(ccm));
    } else if (c->id==V4L2_CID_USER_ESP_ISP_BF && c->size==sizeof(bayer)) {
        if (wr) memcpy(&bayer,c->p_u8,sizeof(bayer)); else memcpy(c->p_u8,&bayer,sizeof(bayer));
    } else if (c->id==V4L2_CID_USER_ESP_ISP_SHARPEN && c->size==sizeof(edges)) {
        if (wr && fail_sharp_once) {fail_sharp_once=false; return -1;}
        if (wr) memcpy(&edges,c->p_u8,sizeof(edges)); else memcpy(c->p_u8,&edges,sizeof(edges));
    } else if (c->id==V4L2_CID_USER_ESP_ISP_WB && c->size==sizeof(wb)) {
        if (wr) memcpy(&wb,c->p_u8,sizeof(wb)); else memcpy(c->p_u8,&wb,sizeof(wb));
    } else if (c->id==V4L2_CID_USER_ESP_ISP_GAMMA_EXT && c->size==sizeof(gamma_buffer)) {
        if (wr) memcpy(&gamma_buffer,c->p_u8,sizeof(gamma_buffer));
        else memcpy(c->p_u8,&gamma_buffer,sizeof(gamma_buffer));
    } else {
        int i=c->id==V4L2_CID_BRIGHTNESS?0:c->id==V4L2_CID_CONTRAST?1:c->id==V4L2_CID_SATURATION?2:c->id==V4L2_CID_HUE?3:-1;
        if (i<0) return -1;
        if (wr) colors[i]=c->value; else c->value=colors[i];
    }
    return 0;
}
static int mock_ipa(void *pipeline,uint32_t cmd,void *data)
{
    if (fail_agc || cmd!=(uint32_t)ESP_IPA_AGC_S_STATUS) return -1;
    agc=*(int*)data;
    return 0;
}
#undef ioctl
#define ioctl mock_ioctl
#define esp_ipa_pipeline_ioctl mock_ipa
#define CAMERA_ISP_TEST 1
#include "camera_isp_controls.inc"
static void config_isp_and_camera(esp_video_isp_t *isp,esp_ipa_metadata_t *m) { (void)isp; (void)m; }

#define CONTROL_STAGE_SETUP 1
#define CONTROL_STAGE_DATA  2
#define CONTROL_STAGE_ACK   3
#define TU_U16_HIGH(x) ((x)>>8)
#define VIDEO_REQUEST_SET_CUR 1
typedef struct { uint8_t bmRequestType,bRequest; uint16_t wValue,wIndex,wLength; } tusb_control_request_t;
static uint8_t *buffer;
static uint16_t received;
static bool xfer_fails;
uint16_t sc2336_ep0_received(void) { return received; }
static bool tud_control_xfer(uint8_t port,const tusb_control_request_t *req,void *data,uint16_t n)
{
    buffer=data;
    return n<=4 && req->wLength==n && !xfer_fails;
}
#include "sc2336_control.inc"

static const int entities[]={3,3,3,3,3,3,1,1,3,3,3};
static const int selectors[]={2,3,7,8,10,11,4,2,6,9,4};
static const int sizes[]={2,2,2,2,2,1,4,1,2,2,2};
static const int low[]={-128,0,0,0,2600,0,3,1,-18000,1,0}, high[]={127,255,255,255,10000,1,331,8,18000,500,192};
static const int inc[]={1,1,1,1,100,1,1,9,100,1,1}, initial[]={0,128,128,52,IQ_DEFAULT_WB_K,IQ_DEFAULT_AWB,156,8,0,100,0};
static int last;
static int transfer(int id,int cmd,int value,int missing)
{
    int n=cmd==0x86?1:cmd==0x85?2:sizes[id];
    tusb_control_request_t req={cmd==1?0x21:0xa1,cmd,selectors[id]<<8,entities[id]<<8,n};
    int rc=sc2336_entity_request(0,CONTROL_STAGE_SETUP,&req);
    if(rc) return rc;
    received=n-missing;
    if(cmd==1) {
        for(int i=0;i<received;i++) buffer[i]=(uint32_t)value>>(8*i);
    } else {
        uint32_t result=0;
        for(int i=0;i<n;i++) result|=(uint32_t)buffer[i]<<(8*i);
        last=(id==IQ_LIGHT || id==IQ_HUE) && cmd!=0x85 && cmd!=0x86?(int16_t)result:(int32_t)result;
    }
    rc=sc2336_entity_request(0,CONTROL_STAGE_DATA,&req);
    return rc ? rc : sc2336_entity_request(0,CONTROL_STAGE_ACK,&req);
}
#define GET(id,cmd,x) (transfer(id,cmd,0,0)==0 && last==(x))
#define PUT(id,x) transfer(id,1,x,0)
volatile int32_t samples[2482][4];
static unsigned pos;
static void save(int id,int value,int a,int b)
{
    samples[pos][0]=id; samples[pos][1]=value; samples[pos][2]=a; samples[pos][3]=b;
    pos++;
}

int main(void)
{
    static esp_video_isp_t isp;
    s_esp_video_isp=&isp;
    isp.isp_fd=11;isp.cam_fd=12;isp.sensor_attr.exposure=1;isp.sensor_attr.gain=1;
    CHECK(!camera_iq_start());
    CHECK(PUT(IQ_LIGHT,20)==IQ_BUSY);
    isp.sensor_tline_ns=27777;isp.sensor.cur_exposure=15555;
    CHECK(camera_iq_start());
    const esp_ipa_config_t *cfg=esp_ipa_pipeline_get_config("SC2336");
#ifdef TEST_EDITED_CFG
    /* 配置 B 仅在测试目录生成。中点必须采用新表，不能被写死的参数覆盖。 */
    CHECK(cfg->agc->luma_target==61 && cfg->agc->luma_low==58 && cfg->agc->luma_high==68);
    CHECK(edges.h_coeff==1.875f && colors[1]==140 && colors[2]==136);
    CHECK(!PUT(IQ_SHARP,0) && edges.h_coeff==0 && !PUT(IQ_SHARP,52) && edges.h_coeff==1.875f);
    CHECK(!PUT(IQ_CONTRAST,64) && colors[1]==70 && !PUT(IQ_CONTRAST,128) && colors[1]==140);
    CHECK(!PUT(IQ_SAT,0) && colors[2]==0 && !PUT(IQ_SAT,128) && colors[2]==136);
    CHECK(!PUT(IQ_AWB,0) && !PUT(IQ_WB,5000) && wb.blue_gain>1.90f && wb.blue_gain<1.92f);
    return 0;
#endif
    CHECK(cfg->agc->luma_target==EXPECT_TARGET && cfg->agc->luma_low==EXPECT_LOW && cfg->agc->luma_high==EXPECT_HIGH);
    int center=cfg->aen->con_table[0].contrast;
    float high_coeff=cfg->aen->sharpen_table[0].sharpen.h_coeff;
    CHECK(colors[0]==0 && colors[1]==center && colors[2]==128 && edges.h_coeff==high_coeff);
    CHECK(GET(IQ_AWB,0x81,IQ_DEFAULT_AWB));
    CHECK(!PUT(IQ_AWB,1));
    /* 先独立核对试验档数值，再检查全量控制传递。 */
    CHECK(edges.h_thresh==68 && edges.l_thresh==2 && edges.m_coeff==6.0f/32 && edges.h_coeff==36.0f/32);
    const uint8_t kernel[3][3]={{2,1,2},{1,4,1},{2,1,2}};
    for(int y=0;y<3;y++) for(int x=0;x<3;x++) CHECK(edges.matrix[y][x]==kernel[y][x]);
    for (int id=0;id<IQ_COUNT;id++) {
        CHECK(GET(id,0x82,low[id]) && GET(id,0x83,high[id]) && GET(id,0x84,inc[id]));
        CHECK(GET(id,0x85,sizes[id]) && GET(id,0x87,initial[id]));
        CHECK(GET(id,0x86,(id==IQ_WB || id==IQ_EXPOSURE)?15:(id==IQ_GAIN || id==IQ_AE)?11:3));
        CHECK(PUT(id,high[id]+1)==IQ_RANGE);
        if (low[id]>0 || id==IQ_LIGHT) CHECK(PUT(id,low[id]-1)==IQ_RANGE);
    }
    CHECK(PUT(IQ_EXPOSURE,40)==IQ_AUTO && PUT(IQ_WB,5000)==IQ_AUTO);
    fail_agc=true;
    CHECK(PUT(IQ_GAIN,5)==IQ_BUSY && GET(IQ_AE,0x81,8) && gain==0);
    fail_agc=false;
    CHECK(!PUT(IQ_GAIN,5) && GET(IQ_AE,0x81,1) && !agc && gain==5);
    CHECK(!PUT(IQ_GAIN,0) && !PUT(IQ_AE,8) && agc);
    CHECK(!PUT(IQ_SHARP,0) && bayer.enable && bayer.level==20 && edges.h_coeff==0);
    CHECK(!PUT(IQ_SHARP,26) && bayer.level==(20+cfg->adn->bf_table[0].bf.level+1)/2);
    CHECK(!PUT(IQ_SHARP,52) && bayer.level==cfg->adn->bf_table[0].bf.level);
    CHECK(!PUT(IQ_SHARP,255) && edges.h_coeff==96.0f/32 && edges.m_coeff==48.0f/32 &&
          edges.h_thresh==24 && edges.l_thresh==9);
    CHECK(!PUT(IQ_SHARP,128) && edges.m_coeff==22.0f/32 && edges.l_thresh==9);
    CHECK(!PUT(IQ_SHARP,192) && edges.m_coeff==35.0f/32 && edges.l_thresh==9);
    CHECK(colors[0]==0 && colors[1]==center && colors[2]==128 && GET(IQ_GAMMA,0x81,100));
    CHECK(!PUT(IQ_SHARP,52) && edges.h_thresh==68 && edges.m_coeff==6.0f/32);
    CHECK(PUT(IQ_AE,2)==IQ_RANGE && PUT(IQ_WB,5001)==IQ_RANGE);
    CHECK(transfer(IQ_LIGHT,1,50,1)==IQ_BAD_REQUEST && colors[0]==0);
    tusb_control_request_t wrong={0xa1,1,2<<8,3<<8,2};
    CHECK(sc2336_entity_request(0,1,&wrong)==IQ_BAD_REQUEST);
    wrong.bRequest=0x81;wrong.wValue++;
    CHECK(sc2336_entity_request(0,1,&wrong)==IQ_BAD_REQUEST);
    xfer_fails=true;CHECK(PUT(IQ_LIGHT,60)==IQ_BUSY);xfer_fails=false;
    fail_write=true;CHECK(PUT(IQ_CONTRAST,60)==IQ_BUSY);fail_write=false;
    CHECK(transfer(IQ_CONTRAST,0x81,0,0)==IQ_BUSY && colors[1]==center);
    CHECK(!PUT(IQ_CONTRAST,128) && GET(IQ_CONTRAST,0x81,128));
    fail_read=true;CHECK(PUT(IQ_SHARP,44)==IQ_BUSY);fail_read=false;
    CHECK(transfer(IQ_SHARP,0x81,0,0)==IQ_BUSY && edges.h_coeff==high_coeff);
    CHECK(!PUT(IQ_SHARP,52) && GET(IQ_SHARP,0x81,52));
    fail_agc=true;CHECK(PUT(IQ_AE,1)==IQ_BUSY);fail_agc=false;
    CHECK(GET(IQ_AE,0x81,8));
    CHECK(!PUT(IQ_AE,1) && !agc && !PUT(IQ_AWB,0));
    CHECK(GET(IQ_WB,0x86,11) && GET(IQ_EXPOSURE,0x86,11));
    for(int id=0;id<IQ_COUNT;id++) {
        if(id==IQ_AWB || id==IQ_AE) continue;
        for(int p=low[id];p<=high[id];p+=inc[id]) {
            CHECK(!PUT(id,p) && GET(id,0x81,p));
            if (id<3) save(id,p,colors[id],0);
            if (id==IQ_SHARP) {
                CHECK((int)(edges.h_coeff*32)==(p<=52 ? (36*p+26)/52 : 36+(60*(p-52)+101)/203) && edges.m_coeff>=0 && edges.m_coeff<=48.0f/32);
                save(id,p,(int)(edges.h_coeff*32),(int)(edges.m_coeff*32));
            }
            if (id==IQ_WB) save(id,p,(int)(wb.red_gain*10000),(int)(wb.blue_gain*10000));
            if (id==IQ_HUE) {
                CHECK(colors[3]==(p/100+360)%360);
                save(id,p,colors[3],0);
            }
            if (id==IQ_GAIN) {
                CHECK(gain==p && isp.prev_gain_index==p);
                save(id,p,(int)(isp.sensor.cur_gain*1000+0.5f),gain);
            }
            if (id==IQ_GAMMA) {
                CHECK(gamma_buffer.enable && gamma_buffer.green_points[7].x==128);
                for(int k=1;k<16;k++) CHECK(gamma_buffer.green_points[k-1].y<=gamma_buffer.green_points[k].y);
                save(id,p,gamma_buffer.green_points[7].y,gamma_buffer.green_points[2].y);
            }
            if (id==IQ_EXPOSURE) {
                CHECK(rows==(p*100000+13888)/27777 && isp.prev_exposure_val==(unsigned)rows);
                save(id,p,rows,isp.sensor.cur_exposure);
            }
        }
        CHECK(!PUT(id,initial[id]));
    }
    CHECK(pos==2482);
    static esp_ipa_metadata_t raw;
    raw.flags=IPA_METADATA_FLAGS_ET|IPA_METADATA_FLAGS_GN|IPA_METADATA_FLAGS_RG|IPA_METADATA_FLAGS_BG|
        IPA_METADATA_FLAGS_CN|IPA_METADATA_FLAGS_ST|IPA_METADATA_FLAGS_SH|IPA_METADATA_FLAGS_BR;
    raw.red_gain=1.8f;raw.blue_gain=1.9f;
    for(int j=0;j<4;j++) {
        raw.contrast=cfg->aen->con_table[j].contrast;
        raw.saturation=cfg->acc->sat_table[j%2].saturation;
        raw.sharpen=cfg->aen->sharpen_table[j].sharpen;
        /* 先按 UVC 设置，再由 IPA 切换增益档。直接写入和异步重配必须选中同一组参数。 */
        CHECK(!PUT(IQ_SHARP,255));
        esp_ipa_sharpen_t top=camera_iq_filter(&raw)->sharpen;
        CHECK(top.h_coeff==(j<2 ? 96 : 80)/32.0f && top.m_coeff==(j<2 ? 48 : 32)/32.0f);
        CHECK(top.l_thresh==(j<2 ? 9 : 12) && top.h_thresh==(j<2 ? 24 : 30));
        CHECK(!memcmp(top.matrix,raw.sharpen.matrix,sizeof(top.matrix)));
        /* 保留标定模板和 16 的总权重。输入越大，中频系数不能回退或越界。 */
        float last=0, last_h=0;
        for(int k=52;k<=255;k++) {
            esp_ipa_sharpen_t test=iq_edges(k);
            CHECK(test.m_coeff>=last && test.m_coeff<=test.h_coeff && test.h_thresh>test.l_thresh);
            CHECK(test.h_coeff>=last_h && test.h_coeff<=top.h_coeff && test.m_coeff<=top.m_coeff);
            CHECK(!memcmp(test.matrix,raw.sharpen.matrix,sizeof(test.matrix)));
            last_h=test.h_coeff;
            int sum=0;
            for(int y=0;y<3;y++) for(int x=0;x<3;x++) sum+=test.matrix[y][x];
            CHECK(sum==16);
            last=test.m_coeff;
        }
        CHECK(!PUT(IQ_SHARP,255) && edges.m_coeff==top.m_coeff && edges.h_coeff==top.h_coeff &&
              edges.l_thresh==top.l_thresh && edges.h_thresh==top.h_thresh);
        CHECK(!PUT(IQ_SHARP,111) && !memcmp(edges.matrix,raw.sharpen.matrix,sizeof(top.matrix)));
        CHECK(!PUT(IQ_SHARP,112) && !memcmp(edges.matrix,top.matrix,sizeof(top.matrix)));
        CHECK(!PUT(IQ_SHARP,52) && edges.m_coeff==raw.sharpen.m_coeff && edges.h_coeff==raw.sharpen.h_coeff &&
              edges.h_thresh==raw.sharpen.h_thresh && edges.l_thresh==raw.sharpen.l_thresh);
        CHECK(!memcmp(edges.matrix,raw.sharpen.matrix,sizeof(top.matrix)));
        CHECK(!PUT(IQ_CONTRAST,64) && !PUT(IQ_SAT,0) && !PUT(IQ_SHARP,60));
        for(int repeat=0;repeat<20;repeat++) {
            esp_ipa_metadata_t *out=camera_iq_filter(&raw);
            CHECK(out->contrast==(raw.contrast+1)/2 && !out->saturation);
            int start=(int)(raw.sharpen.h_coeff*32);
            CHECK(out->sharpen.h_coeff==(start+(((j<2 ? 96 : 80)-start)*8+101)/203)/32.0f);
            CHECK(out->sharpen.matrix[0][1]==raw.sharpen.matrix[0][1]);
            CHECK(out->flags==(IPA_METADATA_FLAGS_CN|IPA_METADATA_FLAGS_ST|IPA_METADATA_FLAGS_SH));
            CHECK(raw.sharpen.h_coeff==cfg->aen->sharpen_table[j].sharpen.h_coeff && raw.contrast==cfg->aen->con_table[j].contrast);
        }
        CHECK(!PUT(IQ_CONTRAST,128) && !PUT(IQ_SAT,128) && !PUT(IQ_SHARP,52));
        CHECK(colors[1]==(int)raw.contrast && colors[2]==(int)raw.saturation);
        CHECK(edges.h_coeff==raw.sharpen.h_coeff && edges.m_coeff==raw.sharpen.m_coeff);
    }
    /* 高增益正档保留 BF。进入柔化段后锐化写入失败时，连同已写入的 BF 一起回滚。 */
    raw.flags=IPA_METADATA_FLAGS_BF;
    raw.bf=cfg->adn->bf_table[3].bf;
    CHECK(raw.bf.level==8 && camera_iq_filter(&raw)->bf.level==8);
    CHECK(!PUT(IQ_SHARP,0) && bayer.level==20);
    CHECK(!PUT(IQ_SHARP,128) && bayer.level==8);
    CHECK(!PUT(IQ_SHARP,192) && bayer.level==8);
    CHECK(!PUT(IQ_SHARP,255) && bayer.level==8);
    CHECK(camera_iq_filter(&raw)->bf.level==8 && raw.bf.level==8);
    fail_sharp_once=true;
    CHECK(PUT(IQ_SHARP,0)==IQ_BUSY && GET(IQ_SHARP,0x81,255) && bayer.level==8);
    CHECK(!PUT(IQ_SHARP,52) && bayer.level==8 && camera_iq_filter(&raw)->bf.level==8);
    /* 长按到 255 时仍按增益限制实际系数。手动接管和存盘不能带回已撤销的模式。 */
    raw.flags=IPA_METADATA_FLAGS_BF|IPA_METADATA_FLAGS_SH;

    for(int i=0;i<3;++i) {
        raw.bf=cfg->adn->bf_table[i*2].bf;
        raw.sharpen=cfg->aen->sharpen_table[i].sharpen;
        camera_iq_filter(&raw);
        CHECK(!PUT(IQ_SHARP,37));
        fail_sharp_once=true;
        CHECK(!camera_clarity_toggle() && GET(IQ_SHARP,0x81,37));
        CHECK(camera_clarity_toggle() && GET(IQ_SHARP,0x81,255));
        CHECK(camera_clarity_flags()==(255u<<16 | 1u<<13));
        CHECK(edges.h_coeff==(i<2 ? 96 : 80)/32.0f && edges.m_coeff==(i<2 ? 48 : 32)/32.0f);
        CHECK(edges.h_thresh==(i<2 ? 24 : 30) && edges.l_thresh==(i<2 ? 9 : 12));
        int32_t snapshot[IQ_COUNT]; uint8_t rgb[3];
        camera_snapshot(snapshot,rgb);
        CHECK(snapshot[IQ_SHARP]==37);
        CHECK(camera_clarity_toggle() && GET(IQ_SHARP,0x81,37));
        CHECK(camera_clarity_toggle() && !PUT(IQ_SHARP,52));
        CHECK(camera_clarity_flags()==(52u<<16));
    }
    /* 每次从同一矩阵重新缩放，逐一覆盖 RGB 三通道的全部档位。 */
    raw.flags=IPA_METADATA_FLAGS_CCM;
    for (int c=0;c<3;c++) raw.ccm.matrix[c][c]=1.0f;
    camera_iq_filter(&raw);
    for (int c=0;c<3;c++) for (int t=0;t<=100;t++) {
        uint8_t trims[3]={50,50,50},readback[3]={0};
        trims[c]=t;
        CHECK(camera_rgb(trims,true)==IQ_OK && camera_rgb(readback,false)==IQ_OK);
        for(int i=0;i<3;i++){
            CHECK(readback[i]==trims[i]);
            CHECK(ccm.matrix[i][i]==(150+trims[i])/200.0f);
            CHECK(camera_iq_filter(&raw)->ccm.matrix[i][i]==ccm.matrix[i][i]);
            CHECK(raw.ccm.matrix[i][i]==1.0f);
        }
    }
    uint8_t invalid[3]={0,101,0},mid[3]={50,50,50};
    CHECK(camera_rgb(invalid,true)==IQ_RANGE && camera_rgb(mid,true)==IQ_OK);
    raw.flags=IPA_METADATA_FLAGS_GAMMA;
    raw.gamma=cfg->aen->gamma->gamma_table[1].gamma;
    raw.gamma.flags=IPA_GAMMA_FLAGS_GREEN;
    CHECK(!PUT(IQ_GAMMA,180));
    CHECK(camera_iq_filter(&raw)->gamma.green.y[7]>raw.gamma.green.y[7]);
    CHECK(!PUT(IQ_GAMMA,100) && gamma_buffer.green_points[7].y==raw.gamma.green.y[7]);
    CHECK(gamma_buffer.red_points[7].y==cfg->aen->gamma->gamma_table[0].gamma.red.y[7]);
    raw.flags=IPA_METADATA_FLAGS_ET|IPA_METADATA_FLAGS_GN|IPA_METADATA_FLAGS_RG|IPA_METADATA_FLAGS_BG|IPA_METADATA_FLAGS_BR;
    CHECK(!PUT(IQ_AE,8) && agc && !PUT(IQ_AWB,1));
    CHECK(wb.red_gain==raw.red_gain && wb.blue_gain==raw.blue_gain);
    CHECK(camera_iq_filter(&raw)->flags==(raw.flags & ~IPA_METADATA_FLAGS_BR));
    CHECK(GET(IQ_EXPOSURE,0x81,156) && GET(IQ_EXPOSURE,0x86,15));
    raw.gain=46.0f;
    CHECK(camera_iq_filter(&raw)->gain==16.0f && raw.gain==46.0f);
    raw.gain=8.0f;
    CHECK(camera_iq_filter(&raw)->gain==8.0f);
    return 0;
}
