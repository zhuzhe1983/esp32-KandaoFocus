#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

enum {PARAM_ZOOM,PARAM_BRIGHTNESS,PARAM_CONTRAST,PARAM_SATURATION,PARAM_SHARPNESS,
      PARAM_FOCUS,PARAM_AUTOFOCUS,PARAM_EXPOSURE_MODE,PARAM_EXPOSURE,
      PARAM_WHITE_BALANCE,PARAM_WHITE_BALANCE_AUTO,PARAM_HUE,PARAM_POWER_LINE,PARAM_COUNT};
enum {PARAM_RANGE,PARAM_BOOL,PARAM_ENUM,PARAM_AE_MODE};
typedef struct {const char *id,*label;uint8_t selector,bit;bool terminal,signed_value;uint8_t bytes,kind;const char *unit;} camera_parameter_spec_t;
static const camera_parameter_spec_t camera_parameter_specs[PARAM_COUNT]={
    {"zoom","相机变焦",0x0b,9,true,false,2,PARAM_RANGE,NULL},
    {"brightness","亮度",0x02,0,false,true,2,PARAM_RANGE,NULL},
    {"contrast","对比度",0x03,1,false,false,2,PARAM_RANGE,NULL},
    {"saturation","饱和度",0x07,3,false,false,2,PARAM_RANGE,NULL},
    {"sharpness","锐度",0x08,4,false,false,2,PARAM_RANGE,NULL},
    {"focus","对焦",0x06,5,true,false,2,PARAM_RANGE,NULL},
    {"autofocus","自动对焦",0x08,17,true,false,1,PARAM_BOOL,NULL},
    {"exposure_mode","曝光模式",0x02,1,true,false,1,PARAM_AE_MODE,NULL},
    {"exposure","曝光时间",0x04,3,true,false,4,PARAM_RANGE,"100µs"},
    {"white_balance","白平衡色温",0x0a,6,false,false,2,PARAM_RANGE,"K"},
    {"white_balance_auto","自动白平衡",0x0b,12,false,false,1,PARAM_BOOL,NULL},
    {"hue","色相",0x06,2,false,true,2,PARAM_RANGE,NULL},
    {"power_line","防频闪",0x05,10,false,false,1,PARAM_ENUM,NULL},
};
typedef struct {uint8_t unit;bool ready,has_default;int64_t value,min,max,step,def;uint32_t choices;} camera_parameter_t;
static inline int64_t camera_parameter_decode_bytes(const uint8_t *b,unsigned bytes,bool is_signed) {
    uint32_t value=0;for(unsigned i=0;i<bytes;i++)value|=(uint32_t)b[i]<<(i*8);
    if(is_signed&&bytes<4&&(value&(1U<<(bytes*8-1))))return (int64_t)value-(INT64_C(1)<<(bytes*8));
    return is_signed?(int64_t)(int32_t)value:(int64_t)value;
}
static inline int camera_parameter_decode(const uint8_t b[2],bool is_signed) {return (int)camera_parameter_decode_bytes(b,2,is_signed);}
static inline bool camera_parameter_valid(const camera_parameter_t *p,int64_t value) {
    if(!p->ready||p->step<=0||p->min>p->max||value<p->min||value>p->max||(value-p->min)%p->step)return false;
    return !p->choices||(value<32&&(p->choices&(1U<<(unsigned)value)));
}
// Only called after kf_find_vc validated the whole descriptor stream.
static inline void camera_parameter_units(const uint8_t *raw,size_t size,uint8_t vc,uint8_t out[PARAM_COUNT]) {
    for(unsigned i=0;i<PARAM_COUNT;i++)out[i]=0;
    bool video=false;
    for(size_t pos=0;pos+2<=size;) {
        const uint8_t *d=raw+pos;size_t n=d[0];if(n<2||n>size-pos)return;
        if(d[1]==4)video=n>=9&&d[2]==vc&&d[3]==0&&d[5]==14&&d[6]==1;
        if(video&&d[1]==0x24&&n>=4) {
            bool ct=d[2]==2&&n>=16&&d[4]==1&&d[5]==2;
            bool pu=d[2]==5&&n>=9;
            if(ct||pu) {
                size_t start=ct?15:8,bytes=ct?d[14]:d[7];
                if(bytes<=n-start)for(unsigned i=0;i<PARAM_COUNT;i++) {
                    unsigned bit=camera_parameter_specs[i].bit;
                    if(camera_parameter_specs[i].terminal==ct&&bit/8<bytes&&(d[start+bit/8]&(1U<<(bit%8))))out[i]=d[3];
                }
            }
        }
        pos+=n;
    }
}
