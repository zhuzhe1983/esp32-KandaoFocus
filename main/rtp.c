#include "rtp.h"
#include <string.h>

/* ITU-T T.81 Annex K default Huffman tables; first 16 bytes are the counts
 * of symbols at each code length, followed by those symbols. These table
 * definitions are format constants, not a JPEG encoder/decoder. */
static const uint8_t dc_y[] = {
 0,1,5,1,1,1,1,1,1,0,0,0,0,0,0,0,
 0,1,2,3,4,5,6,7,8,9,10,11 };
static const uint8_t dc_c[] = {
 0,3,1,1,1,1,1,1,1,1,1,0,0,0,0,0,
 0,1,2,3,4,5,6,7,8,9,10,11 };
static const uint8_t ac_y[] = {
 0,2,1,3,3,2,4,3,5,5,4,4,0,0,1,125,
 0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,
 0x13,0x51,0x61,0x07,0x22,0x71,0x14,0x32,0x81,0x91,0xa1,0x08,
 0x23,0x42,0xb1,0xc1,0x15,0x52,0xd1,0xf0,0x24,0x33,0x62,0x72,
 0x82,0x09,0x0a,0x16,0x17,0x18,0x19,0x1a,0x25,0x26,0x27,0x28,
 0x29,0x2a,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,
 0x46,0x47,0x48,0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,
 0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,0x73,0x74,0x75,
 0x76,0x77,0x78,0x79,0x7a,0x83,0x84,0x85,0x86,0x87,0x88,0x89,
 0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,
 0xa4,0xa5,0xa6,0xa7,0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,
 0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,
 0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xe1,0xe2,
 0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf1,0xf2,0xf3,0xf4,
 0xf5,0xf6,0xf7,0xf8,0xf9,0xfa };
static const uint8_t ac_c[] = {
 0,2,1,2,4,4,3,4,7,5,4,4,0,1,2,119,
 0x00,0x01,0x02,0x03,0x11,0x04,0x05,0x21,0x31,0x06,0x12,0x41,
 0x51,0x07,0x61,0x71,0x13,0x22,0x32,0x81,0x08,0x14,0x42,0x91,
 0xa1,0xb1,0xc1,0x09,0x23,0x33,0x52,0xf0,0x15,0x62,0x72,0xd1,
 0x0a,0x16,0x24,0x34,0xe1,0x25,0xf1,0x17,0x18,0x19,0x1a,0x26,
 0x27,0x28,0x29,0x2a,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,
 0x45,0x46,0x47,0x48,0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,
 0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,0x73,0x74,
 0x75,0x76,0x77,0x78,0x79,0x7a,0x82,0x83,0x84,0x85,0x86,0x87,
 0x88,0x89,0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,
 0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,
 0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7,
 0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,
 0xe2,0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf2,0xf3,0xf4,
 0xf5,0xf6,0xf7,0xf8,0xf9,0xfa };
static unsigned be16(const uint8_t *p) { return (unsigned)p[0]*256+p[1]; }
static void put16(uint8_t *p, unsigned n) { p[0]=(uint8_t)(n>>8); p[1]=(uint8_t)n; }
static void put32(uint8_t *p, uint32_t n) { p[0]=(uint8_t)(n>>24);p[1]=(uint8_t)(n>>16);p[2]=(uint8_t)(n>>8);p[3]=(uint8_t)n; }
static rtp_result_t check_dht(const uint8_t *p, size_t n) {
    while (n) {
        if (n<17) return RTP_INVALID;
        unsigned symbols=0;
        for (unsigned i=1;i<=16;i++) symbols+=p[i];
        if (symbols>256 || n<17+symbols) return RTP_INVALID;
        const uint8_t *standard=NULL; size_t expected=0;
        switch (p[0]) {
            case 0x00: standard=dc_y;expected=sizeof(dc_y);break;
            case 0x01: standard=dc_c;expected=sizeof(dc_c);break;
            case 0x10: standard=ac_y;expected=sizeof(ac_y);break;
            case 0x11: standard=ac_c;expected=sizeof(ac_c);break;
            default: return RTP_UNSUPPORTED;
        }
        if (expected!=16+symbols || memcmp(p+1,standard,expected)) return RTP_UNSUPPORTED;
        p+=17+symbols;n-=17+symbols;
    }
    return RTP_OK;
}
rtp_result_t rtp_jpeg_parse(const uint8_t *jpeg, size_t length, rtp_jpeg_t *out) {
    if (!jpeg || !out || length<4 || jpeg[0]!=0xff || jpeg[1]!=0xd8) return RTP_INVALID;
    rtp_jpeg_t j={0}; unsigned tables=0; bool sof=false; uint8_t ids[3]={0};
    size_t pos=2;
    while (pos<length) {
        if (jpeg[pos++]!=0xff) return RTP_INVALID;
        while (pos<length && jpeg[pos]==0xff) pos++;
        if (pos==length) return RTP_INVALID;
        unsigned marker=jpeg[pos++];
        if (marker==0 || marker==0xd8 || marker==0xd9 || (marker>=0xd0 && marker<=0xd7)) return RTP_INVALID;
        if (length-pos<2) return RTP_INVALID;
        size_t segment=be16(jpeg+pos);
        if (segment<2 || segment>length-pos) return RTP_INVALID;
        const uint8_t *p=jpeg+pos+2; size_t n=segment-2;
        if (marker==0xdb) {
            while (n) {
                if (n<65) return RTP_INVALID;
                if (p[0]>1) return RTP_UNSUPPORTED;
                for (size_t k=1;k<=64;k++) if (!p[k]) return RTP_INVALID;
                memcpy(j.quantization+64*p[0],p+1,64);tables|=1u<<p[0];p+=65;n-=65;
            }
        } else if (marker==0xc4) {
            rtp_result_t r=check_dht(p,n); if (r!=RTP_OK) return r;
        } else if (marker==0xc0) {
            if (sof || n!=15) return RTP_INVALID;
            if (p[0]!=8 || p[5]!=3) return RTP_UNSUPPORTED;
            j.height=be16(p+1);j.width=be16(p+3);
            if (!j.width || !j.height || j.width>2040 || j.height>2040 || (j.width%8) || (j.height%8)) return RTP_UNSUPPORTED;
            if ((p[7]!=0x21 && p[7]!=0x22) || p[8]!=0 || p[10]!=0x11 || p[11]!=1 || p[13]!=0x11 || p[14]!=1) return RTP_UNSUPPORTED;
            ids[0]=p[6];ids[1]=p[9];ids[2]=p[12];
            if (ids[0]==ids[1] || ids[0]==ids[2] || ids[1]==ids[2]) return RTP_INVALID;
            j.type=p[7]==0x21?0:1;sof=true;
        } else if (marker==0xdd) {
            if (n!=2) return RTP_INVALID;
            j.restart_interval=(uint16_t)be16(p);
        } else if (marker==0xda) {
            if (!sof || tables!=3 || n!=10) return RTP_INVALID;
            if (p[0]!=3 || p[1]!=ids[0] || p[2]!=0 || p[3]!=ids[1] || p[4]!=0x11 || p[5]!=ids[2] || p[6]!=0x11 || p[7]!=0 || p[8]!=63 || p[9]!=0) return RTP_UNSUPPORTED;
            size_t start=pos+segment, end=start;
            while (end<length) {
                if (jpeg[end++]!=0xff) continue;
                size_t mark=end-1;
                if (end==length) return RTP_INVALID;
                while (end<length && jpeg[end]==0xff) end++;
                if (end==length) return RTP_INVALID;
                unsigned code=jpeg[end++];
                if (code==0) continue;
                if (code>=0xd0 && code<=0xd7) {
                    if (!j.restart_interval) return RTP_INVALID;
                    continue;
                }
                if (code!=0xd9) return RTP_UNSUPPORTED; /* multiple scans unsupported */
                if (end!=length || mark==start) return RTP_INVALID;
                j.scan=jpeg+start;j.scan_length=mark-start;
                if (j.scan_length>0xffffffu) return RTP_UNSUPPORTED;
                if (j.restart_interval) j.type+=64;
                *out=j;return RTP_OK;
            }
            return RTP_INVALID;
        } else if (!((marker>=0xe0 && marker<=0xef) || marker==0xfe)) {
            return RTP_UNSUPPORTED; /* SOF2/progressive, arithmetic, DNL etc. */
        }
        pos+=segment;
    }
    return RTP_INVALID;
}
static void header(uint8_t *p, rtp_sender_t *sender, uint8_t payload, bool marker, uint32_t timestamp) {
    p[0]=0x80;p[1]=(uint8_t)(payload|(marker?0x80:0));
    put16(p+2,sender->sequence++);put32(p+4,timestamp);put32(p+8,sender->ssrc);
}
rtp_result_t rtp_send_jpeg(rtp_sender_t *sender, const rtp_jpeg_t *j, uint32_t timestamp, rtp_emit_fn emit, void *context) {
    if (!sender || !j || !emit || !j->scan || !j->scan_length || j->scan_length>0xffffffu || !j->width || !j->height || j->width>2040 || j->height>2040 || j->width%8 || j->height%8 || (j->type!=0 && j->type!=1 && j->type!=64 && j->type!=65) || ((j->type>=64)!=(j->restart_interval!=0))) return RTP_INVALID;
    uint8_t packet[RTP_PACKET_MAX];size_t offset=0;
    while (offset<j->scan_length) {
        size_t h=20;
        packet[12]=0;packet[13]=(uint8_t)(offset>>16);packet[14]=(uint8_t)(offset>>8);packet[15]=(uint8_t)offset;
        packet[16]=j->type;packet[17]=255;packet[18]=(uint8_t)(j->width/8);packet[19]=(uint8_t)(j->height/8);
        if (j->restart_interval) { put16(packet+h,j->restart_interval);put16(packet+h+2,0xffff);h+=4; }
        if (!offset) { packet[h]=0;packet[h+1]=0;put16(packet+h+2,128);memcpy(packet+h+4,j->quantization,128);h+=132; }
        size_t n=j->scan_length-offset; if (n>sizeof(packet)-h) n=sizeof(packet)-h;
        header(packet,sender,26,offset+n==j->scan_length,timestamp);
        memcpy(packet+h,j->scan+offset,n);
        if (!emit(context,packet,h+n)) return RTP_SEND_FAILED;
        offset+=n;
    }
    return RTP_OK;
}
/* Find Annex-B prefixes without reading past the input. A returned prefix
 * includes any extra leading zero bytes so they cannot leak into a NAL. */
static bool start_code(const uint8_t *p,size_t n,size_t from,size_t *at,size_t *after) {
    size_t zeros=0;
    for (size_t i=from;i<n;i++) {
        if (p[i]==0) { zeros++;continue; }
        if (p[i]==1 && zeros>=2) { *at=i-zeros;*after=i+1;return true; }
        zeros=0;
    }
    return false;
}
static bool next_nal(const uint8_t *p,size_t n,size_t *cursor,const uint8_t **nal,size_t *len,bool *last) {
    size_t at,start;
    if (!start_code(p,n,*cursor,&at,&start)) return false;
    size_t next,next_start;
    if (start_code(p,n,start,&next,&next_start)) { (void)next_start;*cursor=next;*last=false; }
    else { next=n;while(next>start && p[next-1]==0) next--;*cursor=n;*last=true; }
    *nal=p+start;*len=next-start;return true;
}
rtp_result_t rtp_h264_inspect(const uint8_t *p,size_t n,const uint8_t **sps,size_t *sn,const uint8_t **pps,size_t *pn,bool *idr) {
    if (sps) *sps=NULL;
    if (pps) *pps=NULL;
    if (sn) *sn=0;
    if (pn) *pn=0;
    if (idr) *idr=false;
    if (!p || !n) return RTP_INVALID;
    size_t at,start;
    if (!start_code(p,n,0,&at,&start) || at!=0) return RTP_INVALID;
    size_t cursor=0,length,count=0; const uint8_t *nal;bool last;
    while (next_nal(p,n,&cursor,&nal,&length,&last)) {
        if (++count>128 || !length || (nal[0]&0x80)) return RTP_INVALID;
        unsigned type=nal[0]&31;
        if (!type || type>13) return RTP_UNSUPPORTED;
        if ((type==7 && length<4) || (type==8 && length<2)) return RTP_INVALID;
        if (type==7) { if(sps)*sps=nal;if(sn)*sn=length; }
        if (type==8) { if(pps)*pps=nal;if(pn)*pn=length; }
        if (type==5 && idr) *idr=true;
        if(last) break;
    }
    return count?RTP_OK:RTP_INVALID;
}
rtp_result_t rtp_send_h264(rtp_sender_t *sender,const uint8_t *p,size_t n,uint32_t timestamp,rtp_emit_fn emit,void *context) {
    if (!sender || !emit) return RTP_INVALID;
    rtp_result_t valid=rtp_h264_inspect(p,n,NULL,NULL,NULL,NULL,NULL);
    if (valid!=RTP_OK) return valid;
    uint8_t packet[RTP_PACKET_MAX];size_t cursor=0,length;const uint8_t *nal;bool last;
    while (next_nal(p,n,&cursor,&nal,&length,&last)) {
        if (length<=sizeof(packet)-12) {
            header(packet,sender,96,last,timestamp);memcpy(packet+12,nal,length);
            if(!emit(context,packet,12+length)) return RTP_SEND_FAILED;
        } else {
            size_t offset=1;
            while(offset<length) {
                size_t chunk=length-offset;if(chunk>sizeof(packet)-14)chunk=sizeof(packet)-14;
                bool end=offset+chunk==length;
                header(packet,sender,96,last&&end,timestamp);
                packet[12]=(nal[0]&0xe0)|28;
                packet[13]=(nal[0]&31)|(offset==1?0x80:0)|(end?0x40:0);
                memcpy(packet+14,nal+offset,chunk);
                if(!emit(context,packet,14+chunk)) return RTP_SEND_FAILED;
                offset+=chunk;
            }
        }
        if(last)break;
    }
    return RTP_OK;
}
