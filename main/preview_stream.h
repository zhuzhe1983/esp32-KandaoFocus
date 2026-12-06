#pragma once
/* Header is network-byte-order: KF01, length/u32, sequence/u32, flags/u32,
 * time-us/u64, width/u16, height/u16, nominal-fps/u16, reserved/u16. */
#include <stdint.h>
#include <string.h>
#include "rtp.h"
static inline void focus_preview_header(uint8_t out[32],uint32_t length,uint32_t sequence,bool key,uint64_t time_us,unsigned width,unsigned height,unsigned fps) {
    memcpy(out,"KF01",4);
    const uint32_t words[]={length,sequence,key?1U:0U,(uint32_t)(time_us>>32),(uint32_t)time_us};
    for(unsigned i=0;i<5;i++)for(unsigned j=0;j<4;j++)out[4+i*4+j]=(uint8_t)(words[i]>>(24-j*8));
    const unsigned values[]={width,height,fps,0};
    for(unsigned i=0;i<4;i++){out[24+i*2]=(uint8_t)(values[i]>>8);out[25+i*2]=(uint8_t)values[i];}
}
