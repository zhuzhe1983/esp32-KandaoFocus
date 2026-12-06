/* cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
 * firmware/tools/test_rtp.c firmware/main/rtp.c -o /tmp/test_rtp && /tmp/test_rtp */
#include "../main/rtp.h"
#include "test_rtp_fixture.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    unsigned count,markers;uint16_t sequence;uint32_t timestamp,ssrc;
    uint8_t reconstructed[20000];size_t length;unsigned expected_type;
    bool jpeg,fail;uint8_t nal;
} capture_t;
static unsigned read16(const uint8_t *p) { return (unsigned)p[0]*256+p[1]; }
static uint32_t read32(const uint8_t *p) { return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3]; }
static bool capture(void *context,const uint8_t *p,size_t n) {
    capture_t *c=context;if(c->fail)return false;
    assert(n>=13 && n<=RTP_PACKET_MAX && p[0]==0x80);
    assert(read16(p+2)==c->sequence++);
    assert(read32(p+4)==c->timestamp && read32(p+8)==c->ssrc);
    if(p[1]&0x80)c->markers++;
    c->count++;
    if(c->jpeg) {
        assert((p[1]&127)==26 && p[12]==0 && p[16]==c->expected_type && p[17]==255 && p[18]==8 && p[19]==4);
        size_t offset=(size_t)p[13]*65536+(size_t)p[14]*256+p[15];assert(offset==c->length);
        size_t h=20;
        if(p[16]>=64) {assert(read16(p+h)==7 && read16(p+h+2)==65535);h+=4;}
        if(!offset) {assert(p[h]==0 && p[h+1]==0 && read16(p+h+2)==128);h+=132;}
        assert(h<n && c->length+n-h<=sizeof(c->reconstructed));
        memcpy(c->reconstructed+c->length,p+h,n-h);c->length+=n-h;
    } else {
        assert((p[1]&127)==96);size_t h=12;
        if((p[12]&31)==28) {
            assert(n>14 && (p[13]&0x20)==0);
            if(p[13]&0x80) {assert(!c->length);c->reconstructed[c->length++]=(p[12]&0xe0)|(p[13]&31);}
            assert(((p[1]&0x80)!=0)==((p[13]&0x40)!=0));h=14;
        }
        assert(c->length+n-h<=sizeof(c->reconstructed));
        memcpy(c->reconstructed+c->length,p+h,n-h);c->length+=n-h;
    }
    return true;
}
static capture_t fresh(bool jpeg) { capture_t c={.sequence=65534,.timestamp=0x12345678,.ssrc=0x98abcdef,.jpeg=jpeg,.expected_type=1};return c; }
static rtp_sender_t sender(void) {rtp_sender_t s={.sequence=65534,.ssrc=0x98abcdef};return s;}
static size_t marker(unsigned char *p,size_t n,unsigned code) {
    for(size_t i=0;i+1<n;i++)if(p[i]==255 && p[i+1]==code)return i;
    assert(!"marker missing");return 0;
}
static void jpeg_tests(void) {
    rtp_jpeg_t j;assert(rtp_jpeg_parse(fixture_jpeg,sizeof(fixture_jpeg),&j)==RTP_OK);
    assert(j.width==64 && j.height==32 && j.type==1 && j.scan_length>1000);
    rtp_sender_t s=sender();capture_t c=fresh(true);
    assert(rtp_send_jpeg(&s,&j,c.timestamp,capture,&c)==RTP_OK);
    assert(c.count>1 && c.markers==1 && c.length==j.scan_length && !memcmp(c.reconstructed,j.scan,c.length));
    assert(s.sequence==c.sequence); /* includes sequence number wrap */
    c=fresh(true);c.fail=true;s=sender();assert(rtp_send_jpeg(&s,&j,0,capture,&c)==RTP_SEND_FAILED);
    unsigned char copy[sizeof(fixture_jpeg)+6];memcpy(copy,fixture_jpeg,sizeof(fixture_jpeg));
    size_t sof=marker(copy,sizeof(fixture_jpeg),0xc0),dht=marker(copy,sizeof(fixture_jpeg),0xc4),sos=marker(copy,sizeof(fixture_jpeg),0xda);
    copy[sof+1]=0xc2;assert(rtp_jpeg_parse(copy,sizeof(fixture_jpeg),&j)==RTP_UNSUPPORTED);copy[sof+1]=0xc0;
    copy[sof+7]=8;copy[sof+8]=0;assert(rtp_jpeg_parse(copy,sizeof(fixture_jpeg),&j)==RTP_UNSUPPORTED);memcpy(copy,fixture_jpeg,sizeof(fixture_jpeg));
    copy[dht+21]^=1;assert(rtp_jpeg_parse(copy,sizeof(fixture_jpeg),&j)==RTP_UNSUPPORTED);memcpy(copy,fixture_jpeg,sizeof(fixture_jpeg));
    copy[sos+6]=1;assert(rtp_jpeg_parse(copy,sizeof(fixture_jpeg),&j)==RTP_UNSUPPORTED);memcpy(copy,fixture_jpeg,sizeof(fixture_jpeg));
    /* A real encoder-generated restart stream checks type65 and full-frame
     * reassembly flags. Its entropy data contains the DRI=7 restart marker. */
    assert(rtp_jpeg_parse(fixture_restart_jpeg,sizeof(fixture_restart_jpeg),&j)==RTP_OK && j.restart_interval==7 && j.type==65);
    c=fresh(true);c.expected_type=65;s=sender();assert(rtp_send_jpeg(&s,&j,c.timestamp,capture,&c)==RTP_OK && c.markers==1);
    /* Every proper prefix of a valid JPEG is truncated and must be rejected. */
    for(size_t n=0;n<sizeof(fixture_jpeg);n++)assert(rtp_jpeg_parse(fixture_jpeg,n,&j)!=RTP_OK);
    /* Bad segment lengths, missing tables, missing EOI, grayscale/4:4:4. */
    memcpy(copy,fixture_jpeg,sizeof(fixture_jpeg));copy[4]=255;copy[5]=255;assert(rtp_jpeg_parse(copy,sizeof(fixture_jpeg),&j)==RTP_INVALID);
    memcpy(copy,fixture_jpeg,sizeof(fixture_jpeg));copy[sof+11]=0x11;assert(rtp_jpeg_parse(copy,sizeof(fixture_jpeg),&j)==RTP_UNSUPPORTED);
    assert(rtp_jpeg_parse(NULL,0,&j)==RTP_INVALID);
}
static void h264_tests(void) {
    assert(rtp_h264_inspect(fixture_h264,sizeof(fixture_h264),NULL,NULL,NULL,NULL,NULL)==RTP_OK);
    const uint8_t nals[]={0,0,0,1,0x67,0x42,0,0x1f,0xac,0,0,1,0x68,0xce,0x06,0xe2,0,0,1,0x65,1,2,3};
    const uint8_t *sp,*pp;size_t sn,pn;bool idr;
    assert(rtp_h264_inspect(nals,sizeof(nals),&sp,&sn,&pp,&pn,&idr)==RTP_OK && sn==5 && pn==4 && idr && sp[1]==0x42 && pp[1]==0xce);
    capture_t c=fresh(false);rtp_sender_t s=sender();
    assert(rtp_send_h264(&s,nals,sizeof(nals),c.timestamp,capture,&c)==RTP_OK && c.count==3 && c.markers==1);
    assert(c.length==13 && !memcmp(c.reconstructed,sp,5) && !memcmp(c.reconstructed+5,pp,4));
    uint8_t huge[5004]={0,0,0,1,0x65};for(size_t i=5;i<sizeof(huge);i++)huge[i]=(uint8_t)(i%253+2);
    c=fresh(false);s=sender();assert(rtp_send_h264(&s,huge,sizeof(huge),c.timestamp,capture,&c)==RTP_OK);
    assert(c.count==5 && c.markers==1 && c.length==sizeof(huge)-4 && !memcmp(c.reconstructed,huge+4,c.length));
    huge[4]|=0x80;assert(rtp_h264_inspect(huge,sizeof(huge),NULL,NULL,NULL,NULL,NULL)==RTP_INVALID);
    huge[4]=24;assert(rtp_h264_inspect(huge,sizeof(huge),NULL,NULL,NULL,NULL,NULL)==RTP_UNSUPPORTED);
    assert(rtp_h264_inspect(huge+4,sizeof(huge)-4,NULL,NULL,NULL,NULL,NULL)==RTP_INVALID);
    const uint8_t empty[]={0,0,1,0,0,1,0x65};assert(rtp_h264_inspect(empty,sizeof(empty),NULL,NULL,NULL,NULL,NULL)==RTP_INVALID);
    const uint8_t short_sps[]={0,0,1,0x67,0x42};assert(rtp_h264_inspect(short_sps,sizeof(short_sps),NULL,NULL,NULL,NULL,NULL)==RTP_INVALID);
    /* Invalid trailing NAL must be rejected before the first packet emits. */
    const uint8_t bad_tail[]={0,0,1,0x65,1,0,0,1,0x80};c=fresh(false);s=sender();assert(rtp_send_h264(&s,bad_tail,sizeof(bad_tail),0,capture,&c)==RTP_INVALID && !c.count);
}
static uint32_t random_state=0x01234567;
static unsigned random_byte(void) {random_state^=random_state<<13;random_state^=random_state>>17;random_state^=random_state<<5;return random_state&255;}
static void malformed_tests(void) {
    uint8_t bytes[sizeof(fixture_jpeg)];rtp_jpeg_t j;
    for(unsigned round=0;round<12000;round++) {
        size_t n=random_byte()*6;
        for(size_t i=0;i<n;i++)bytes[i]=(uint8_t)random_byte();
        rtp_jpeg_parse(bytes,n,&j);rtp_h264_inspect(bytes,n,NULL,NULL,NULL,NULL,NULL);
        memcpy(bytes,fixture_jpeg,sizeof(bytes));
        for(unsigned i=0;i<4;i++)bytes[((size_t)random_byte()*7)%sizeof(bytes)]^=(uint8_t)(random_byte()|1);
        rtp_jpeg_parse(bytes,sizeof(bytes),&j);
    }
}
int main(void) {jpeg_tests();h264_tests();malformed_tests();puts("RTP tests passed: JPEG parsing/reassembly, restart headers, H264 single NAL/FU-A, malformed inputs");return 0;}
