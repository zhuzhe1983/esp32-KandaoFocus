#pragma once
/* Caller serializes access. No allocation or network calls in this byte ring. */
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#define FOCUS_H264_RING_FRAMES 128
#define FOCUS_H264_RING_BYTES ((CONFIG_KANDAO_MAX_FRAME<2097152)?(CONFIG_KANDAO_MAX_FRAME*2):4194304)
typedef struct {size_t offset,length;uint32_t sequence;unsigned epoch,generation,width,height,fps;uint64_t time_us;bool key;} focus_h264_record_t;
typedef struct {uint8_t *bytes;size_t capacity,used,write;unsigned head,count;focus_h264_record_t record[FOCUS_H264_RING_FRAMES];} focus_h264_ring_t;
static inline void focus_h264_ring_clear(focus_h264_ring_t *r){r->used=r->write=0;r->head=r->count=0;}
static inline bool focus_h264_ring_push(focus_h264_ring_t *r,const uint8_t *data,focus_h264_record_t frame){
    if(!r->bytes||!frame.length||frame.length>r->capacity)return false;
    if(r->count){focus_h264_record_t *last=&r->record[(r->head+r->count-1)%FOCUS_H264_RING_FRAMES];if(last->epoch!=frame.epoch||last->generation!=frame.generation)focus_h264_ring_clear(r);}
    while(r->count&&(r->count==FOCUS_H264_RING_FRAMES||r->capacity-r->used<frame.length)){r->used-=r->record[r->head].length;r->head=(r->head+1)%FOCUS_H264_RING_FRAMES;--r->count;}
    frame.offset=r->write;size_t first=r->capacity-r->write;if(first>frame.length)first=frame.length;
    memcpy(r->bytes+r->write,data,first);memcpy(r->bytes,data+first,frame.length-first);
    r->write=(r->write+frame.length)%r->capacity;r->used+=frame.length;r->record[(r->head+r->count)%FOCUS_H264_RING_FRAMES]=frame;++r->count;return true;
}
static inline const focus_h264_record_t *focus_h264_ring_next(const focus_h264_ring_t *r,uint32_t after){
    if(after)for(unsigned i=0;i<r->count;i++){const focus_h264_record_t *f=&r->record[(r->head+i)%FOCUS_H264_RING_FRAMES];if(f->sequence==after)return i+1<r->count?&r->record[(r->head+i+1)%FOCUS_H264_RING_FRAMES]:NULL;}
    for(unsigned i=r->count;i>0;i--){const focus_h264_record_t *f=&r->record[(r->head+i-1)%FOCUS_H264_RING_FRAMES];if(f->key)return f;}
    return NULL;
}
static inline void focus_h264_ring_copy(const focus_h264_ring_t *r,const focus_h264_record_t *f,uint8_t *out){size_t first=r->capacity-f->offset;if(first>f->length)first=f->length;memcpy(out,r->bytes+f->offset,first);memcpy(out+first,r->bytes,f->length-first);}
