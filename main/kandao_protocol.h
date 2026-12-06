#ifndef KANDAO_PROTOCOL_H
#define KANDAO_PROTOCOL_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum { KF_UP=0, KF_DOWN=1, KF_LEFT=2, KF_RIGHT=3 };
static inline void kf_le32(uint8_t *p, uint32_t v) {
    for (unsigned i=0;i<4;i++) p[i]=(uint8_t)(v>>(8*i));
}
static inline uint32_t kf_u32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}
static inline void kf_setup(uint8_t *p, uint8_t request, uint8_t selector,
                            uint8_t unit, uint8_t interface, uint16_t length) {
    p[0]=(request&0x80)?0xa1:0x21; p[1]=request;
    p[2]=0; p[3]=selector; p[4]=interface; p[5]=unit;
    p[6]=length&255; p[7]=length>>8;
}
static inline size_t kf_frame(uint8_t *p, bool write, uint8_t command,
                             const void *payload, size_t size) {
    if (size>54) return 0;
    kf_le32(p,(uint32_t)size);p[4]=write;p[5]=command;
    if(size)memcpy(p+6,payload,size);
    return size+6;
}
static inline size_t kf_start(uint8_t *p, uint32_t direction, uint32_t speed, uint32_t time_raw) {
    uint8_t payload[12];kf_le32(payload,direction);kf_le32(payload+4,speed);kf_le32(payload+8,time_raw);
    return kf_frame(p,true,1,payload,sizeof(payload));
}
static inline size_t kf_stop(uint8_t *p,uint32_t direction) {
    uint8_t payload[4];kf_le32(payload,direction);return kf_frame(p,true,2,payload,sizeof(payload));
}
// Validate the entire descriptor stream before accepting the known XU.
static inline bool kf_find_vc(const uint8_t *raw,size_t size,uint8_t *vc) {
    static const uint8_t guid[16]={0x6a,0xd1,0x49,0x2c,0xb8,0x32,0x85,0x44,0x3e,0xa8,0x64,0x3a,0x15,0x23,0x62,0xf2};
    if(size<9 || raw[0]!=9 || (raw[1]!=2 && raw[1]!=7) || (raw[2]|(size_t)raw[3]<<8)!=size)return false;
    bool video=false,found=false;uint8_t number=0,match=0;
    for(size_t pos=0;pos<size;) {
        const uint8_t *d=raw+pos;size_t len=d[0];
        if(len<2 || pos+len>size)return false;
        if(d[1]==4) {
            if(len<9)return false;
            video=(d[5]==14 && d[6]==1 && d[3]==0);number=d[2];
        } else if(video && d[1]==0x24) {
            if(len<3)return false;
            if(d[2]==6) {
                if(len<23)return false;
                size_t pins=d[21];
                if(len<24+pins)return false;
                size_t control_size=d[22+pins];
                if(len!=24+pins+control_size)return false;
                if(d[3]==2 && memcmp(d+4,guid,16)==0 && control_size>0 && (d[23+pins]&4)) {
                    if(found)return false;
                    found=true;match=number;
                }
            }
        }
        pos+=len;
    }
    if(found)*vc=match;
    return found;
}
#endif
