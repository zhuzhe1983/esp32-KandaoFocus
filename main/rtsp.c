/* Minimal RTSP/1.0 server: one bounded client, RTP/RTCP interleaved on TCP.
 * RFC 2326 sections 10, 12 and 10.12:
 * https://www.rfc-editor.org/rfc/rfc2326.html
 * RTP payload details are in rtp.c / RFC 2435 and RFC 6184. UDP, multicast,
 * TLS, audio, seeking, retransmission and RTCP receiver feedback adaptation
 * are deliberately unsupported; SETUP reports 461 for unsupported transports.
 * Network writes happen in this task, never in the USB callback. */
#include "app.h"
#include "rtp.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/time.h>
#include "lwip/sockets.h"
#include "lwip/tcp.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifndef RTSP_PORT
#define RTSP_PORT 8554
#endif
#define RX_CAP 4096
#define SESSION_SECONDS 60
#define WRITE_TIMEOUT_US 3000000LL
#define FRAME_TIMEOUT_US 5000000LL
#define PARAM_CAP 512
static const char *TAG="rtsp";
static bool started;
typedef struct {
    int fd;
    bool setup,playing,waiting_idr;
    uint8_t channel;
    char session[17],base[128];
    cam_codec_t codec;
    unsigned width,height;
    rtp_sender_t rtp;
    uint32_t last_frame,packets,octets,timestamp;
    uint32_t capture_clock_offset;
    bool capture_clock_ready;
    int64_t last_request,last_frame_time,last_sr,frame_deadline;
    uint8_t sps[PARAM_CAP],pps[PARAM_CAP];size_t sps_length,pps_length;
    uint8_t rx[RX_CAP+1];size_t rx_length;
    uint8_t tx[16384];size_t tx_length;
} client_t;
typedef struct {
    char method[24],uri[384],authorization[256],transport[256],session[80];
    unsigned cseq;
    size_t body_length;
    bool cseq_present,invalid_range;
} request_t;
static uint32_t clock90(void) { return (uint32_t)((uint64_t)esp_timer_get_time()*9/100); }
static bool send_bytes(client_t *c,const void *buffer,size_t length) {
    const uint8_t *p=buffer;
    int64_t deadline=esp_timer_get_time()+WRITE_TIMEOUT_US;
    if(c->frame_deadline && c->frame_deadline<deadline)deadline=c->frame_deadline;
    while(length) {
        int64_t left=deadline-esp_timer_get_time();
        if(left<=0)return false;
        fd_set wr;FD_ZERO(&wr);FD_SET(c->fd,&wr);
        struct timeval tv={.tv_sec=(long)(left/1000000),.tv_usec=(long)(left%1000000)};
        int ready=select(c->fd+1,NULL,&wr,NULL,&tv);
        if(ready<0 && errno==EINTR)continue;
        if(ready<=0)return false;
        ssize_t n=send(c->fd,p,length,0);
        if(n<0 && (errno==EINTR || errno==EAGAIN || errno==EWOULDBLOCK))continue;
        if(n<=0)return false;
        p+=n;length-=(size_t)n;
    }
    return true;
}
static bool interleaved(client_t *c,unsigned channel,const uint8_t *p,size_t n) {
    uint8_t prefix[4]={'$',(uint8_t)channel,(uint8_t)(n>>8),(uint8_t)n};
    return n<=65535 && send_bytes(c,prefix,4) && send_bytes(c,p,n);
}
static bool flush_rtp(client_t *c) {
    if(!c->tx_length)return true;
    bool sent=send_bytes(c,c->tx,c->tx_length);c->tx_length=0;return sent;
}
static bool emit_rtp(void *context,const uint8_t *p,size_t n) {
    client_t *c=context;
    /* Keep the RTSP wire packets unchanged, but combine their tiny TCP writes.
     * A separate four-byte write for every RTP packet floods hosted Wi-Fi with
     * small segments and can time out a large IDR before it is complete. */
    if(n+4>sizeof(c->tx))return false;
    if(c->tx_length+n+4>sizeof(c->tx)&&!flush_rtp(c))return false;
    uint8_t *out=c->tx+c->tx_length;
    out[0]='$';out[1]=c->channel;out[2]=(uint8_t)(n>>8);out[3]=(uint8_t)n;
    memcpy(out+4,p,n);c->tx_length+=n+4;
    c->packets++;c->octets+=(uint32_t)(n-12);return true;
}
static bool emit_parameter(void *context,const uint8_t *p,size_t n) {
    uint8_t copy[RTP_PACKET_MAX];
    if(n>sizeof(copy))return false;
    memcpy(copy,p,n);copy[1]&=0x7f;
    return emit_rtp(context,copy,n);
}
static void put32(uint8_t *p,uint32_t n) { p[0]=(uint8_t)(n>>24);p[1]=(uint8_t)(n>>16);p[2]=(uint8_t)(n>>8);p[3]=(uint8_t)n; }
static bool sender_report(client_t *c,bool bye) {
    if(!flush_rtp(c))return false;
    /* RFC 3550: compound SR + SDES CNAME; NTP is zero until wall clock is
     * synchronized, which is permitted for a sender with no wallclock. */
    uint8_t p[80]={0x80,200,0,6};
    put32(p+4,c->rtp.ssrc);
    struct timeval tv;gettimeofday(&tv,NULL);
    if(tv.tv_sec>1577836800) {
        put32(p+8,(uint32_t)((uint64_t)tv.tv_sec+2208988800ULL));
        put32(p+12,(uint32_t)(((uint64_t)tv.tv_usec<<32)/1000000));
    }
    put32(p+16,clock90()+c->capture_clock_offset);put32(p+20,c->packets);put32(p+24,c->octets);
    p[28]=0x81;p[29]=202;p[30]=0;p[31]=6;put32(p+32,c->rtp.ssrc);
    char cname[15];snprintf(cname,sizeof(cname),"focus-%08" PRIx32,c->rtp.ssrc);
    p[36]=1;p[37]=14;memcpy(p+38,cname,14); /* END + padding zero */
    size_t length=56;
    if(bye) { p[56]=0x81;p[57]=203;p[58]=0;p[59]=1;put32(p+60,c->rtp.ssrc);length=64; }
    return interleaved(c,c->channel+1,p,length);
}
static const char *reason(unsigned code) {
    switch(code) {
    case 200:return "OK";case 400:return "Bad Request";case 401:return "Unauthorized";
    case 404:return "Not Found";case 405:return "Method Not Allowed";
    case 454:return "Session Not Found";case 455:return "Method Not Valid in This State";
    case 457:return "Invalid Range";case 459:return "Aggregate Operation Not Allowed";
    case 461:return "Unsupported Transport";case 500:return "Internal Server Error";
    case 503:return "Service Unavailable";default:return "Error";
    }
}
static bool reply(client_t *c,unsigned cseq,unsigned code,const char *extra,const char *body) {
    char header[768];size_t length=body?strlen(body):0;
    int n=snprintf(header,sizeof(header),"RTSP/1.0 %u %s\r\nCSeq: %u\r\nServer: Kandao-USB-Bridge\r\n%sContent-Length: %u\r\n\r\n",code,reason(code),cseq,extra?extra:"",(unsigned)length);
    return n>0 && (size_t)n<sizeof(header) && send_bytes(c,header,(size_t)n) && (!length || send_bytes(c,body,length));
}
static size_t base64(char *out,size_t cap,const uint8_t *in,size_t n) {
    static const char table[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t wanted=4*((n+2)/3);if(cap<=wanted)return 0;
    size_t o=0;
    for(size_t i=0;i<n;i+=3) {
        uint32_t x=(uint32_t)in[i]<<16;
        if(i+1<n)x|=(uint32_t)in[i+1]<<8;
        if(i+2<n)x|=in[i+2];
        out[o++]=table[(x>>18)&63];out[o++]=table[(x>>12)&63];
        out[o++]=i+1<n?table[(x>>6)&63]:'=';out[o++]=i+2<n?table[x&63]:'=';
    }
    out[o]=0;return o;
}
static bool authorized(const char *value) {
    const char *password=app_password();
    if(!password || !password[0] || strlen(password)>128 || strncasecmp(value,"Basic ",6))return false;
    char plain[136],encoded[184];
    int n=snprintf(plain,sizeof(plain),"admin:%s",password);
    size_t length=base64(encoded,sizeof(encoded),(uint8_t*)plain,(size_t)n);
    if(!length || strlen(value+6)!=length)return false;
    unsigned difference=0;
    for(size_t i=0;i<length;i++)difference|=(unsigned char)encoded[i]^(unsigned char)value[6+i];
    return difference==0;
}
static bool decimal(const char *s,unsigned *out) {
    if(!*s)return false;
    uint32_t n=0;
    while(*s) { if(*s<'0'||*s>'9'||n>214748364u)return false;n=n*10+(unsigned)(*s++-'0');if(n>2147483647u)return false; }
    *out=n;return true;
}
static char *trim(char *s) {
    while(*s==' '||*s=='\t')s++;
    size_t n=strlen(s);while(n && (s[n-1]==' '||s[n-1]=='\t'))s[--n]=0;
    return s;
}
static bool field(char *dest,size_t cap,const char *value) {
    size_t n=strlen(value);if(dest[0] || n>=cap)return false;
    memcpy(dest,value,n+1);return true;
}
static bool live_range(const char *value) {
    if(!strcmp(value,"npt=now-") || !strcmp(value,"npt=0-"))return true;
    if(strncmp(value,"npt=0.",6))return false;
    const char *p=value+6;
    if(*p!='0')return false;
    while(*p=='0')p++;
    return p[0]=='-' && p[1]==0;
}
static bool parse_request(char *text,request_t *r) {
    memset(r,0,sizeof(*r));
    char *line=strstr(text,"\r\n");if(!line)return false;*line=0;
    char version[16],tail;
    if(sscanf(text,"%23s %383s %15s %c",r->method,r->uri,version,&tail)!=3 || strcmp(version,"RTSP/1.0"))return false;
    text=line+2;
    bool have_length=false;
    while(*text) {
        line=strstr(text,"\r\n");if(!line)return false;*line=0;
        if(!*text)break;
        char *colon=strchr(text,':');if(!colon || colon==text)return false;*colon=0;
        char *value=trim(colon+1);
        if(!strcasecmp(text,"CSeq")) {
            if(r->cseq_present || !decimal(value,&r->cseq))return false;
            r->cseq_present=true;
        } else if(!strcasecmp(text,"Content-Length")) {
            unsigned n;if(have_length || !decimal(value,&n) || n>1024)return false;
            r->body_length=n;have_length=true;
        } else if(!strcasecmp(text,"Authorization")) {
            if(!field(r->authorization,sizeof(r->authorization),value))return false;
        } else if(!strcasecmp(text,"Transport")) {
            if(!field(r->transport,sizeof(r->transport),value))return false;
        } else if(!strcasecmp(text,"Session")) {
            if(!field(r->session,sizeof(r->session),value))return false;
        } else if(!strcasecmp(text,"Range") && !live_range(value)) {
            /* Live streams cannot seek. Preserve a sentinel for process(). */
            r->invalid_range=true;
        }
        text=line+2;
    }
    return r->cseq_present;
}
static const char *uri_path(const char *uri) {
    if(!strncmp(uri,"rtsp://",7)) { const char *p=strchr(uri+7,'/');return p?p:"/"; }
    return uri;
}
static bool aggregate(const char *path) { return !strcmp(path,"/live") || !strcmp(path,"/live/"); }
static bool track(const char *path) { return !strcmp(path,"/live/trackID=0") || !strcmp(path,"/live/track0"); }
static bool session_matches(client_t *c,const char *value) {
    size_t n=strcspn(value,"; \t");return c->setup && n==strlen(c->session) && !strncmp(value,c->session,n);
}
static bool transport_channels(const char *value,uint8_t *channel) {
    /* Accept only one explicit unicast TCP alternative. Never silently choose
     * TCP after a client requested UDP, multicast, arbitrary ports or RECORD. */
    char copy[256];if(strlen(value)>=sizeof(copy))return false;strcpy(copy,value);
    char *save=NULL,*token=strtok_r(copy,";",&save);
    if(!token || strcasecmp(trim(token),"RTP/AVP/TCP"))return false;
    bool channels=false,unicast=false;
    while((token=strtok_r(NULL,";",&save))) {
        token=trim(token);
        if(!strcasecmp(token,"unicast")) { if(unicast)return false;unicast=true; }
        else if(!strncasecmp(token,"interleaved=",12)) {
            unsigned a,b;int end=0;
            if(channels || sscanf(token+12,"%u-%u%n",&a,&b,&end)!=2 || token[12+end] || a>254 || b!=a+1)return false;
            *channel=(uint8_t)a;channels=true;
        } else if(strcasecmp(token,"mode=play") && strcasecmp(token,"mode=\"PLAY\""))return false;
    }
    return channels && unicast;
}
static bool inspect_frame(client_t *c,const uint8_t *data,size_t length,const camera_info_t *info) {
    if(!info->connected || !info->streaming)return false;
    if(c->setup && (info->codec!=c->codec || info->width!=c->width || info->height!=c->height))return false;
    if(info->codec==CAM_JPEG) {
        rtp_jpeg_t j;if(rtp_jpeg_parse(data,length,&j)!=RTP_OK || j.width!=info->width || j.height!=info->height)return false;
    } else if(info->codec==CAM_H264) {
        const uint8_t *sps,*pps;size_t sn,pn;
        if(rtp_h264_inspect(data,length,&sps,&sn,&pps,&pn,NULL)!=RTP_OK || sn>PARAM_CAP || pn>PARAM_CAP)return false;
        if(sps) { memcpy(c->sps,sps,sn);c->sps_length=sn; }
        if(pps) { memcpy(c->pps,pps,pn);c->pps_length=pn; }
    } else return false;
    c->codec=info->codec;c->width=info->width;c->height=info->height;return true;
}
static bool media_ready(client_t *c) {
    camera_info_t state=camera_info();
    if(!state.connected || !state.streaming || (state.codec!=CAM_JPEG && state.codec!=CAM_H264))return false;
    if(!c->setup && c->codec!=state.codec) { c->sps_length=0;c->pps_length=0; }
    int64_t until=esp_timer_get_time()+1200000;uint32_t after=0;
    do {
        uint8_t *data=NULL;size_t length=0;camera_info_t info;
        esp_err_t err=camera_copy_frame(after,&data,&length,&info,100);
        bool valid=false;
        if(err==ESP_OK) { after=info.sequence;valid=inspect_frame(c,data,length,&info); }
        free(data);
        if(valid && (c->codec==CAM_JPEG || (c->sps_length && c->pps_length)))return true;
        if(err!=ESP_OK && err!=ESP_ERR_TIMEOUT && err!=ESP_ERR_NOT_FOUND)return false;
    } while(esp_timer_get_time()<until);
    return false;
}
static bool describe(client_t *c,request_t *r) {
    if(!media_ready(c))return reply(c,r->cseq,503,"Retry-After: 2\r\n",NULL);
    char codec[1600];
    if(c->codec==CAM_JPEG)snprintf(codec,sizeof(codec),"m=video 0 RTP/AVP 26\r\na=rtpmap:26 JPEG/90000\r\n");
    else {
        char sps[4*((PARAM_CAP+2)/3)+1],pps[4*((PARAM_CAP+2)/3)+1];
        if(!base64(sps,sizeof(sps),c->sps,c->sps_length) || !base64(pps,sizeof(pps),c->pps,c->pps_length))return reply(c,r->cseq,500,NULL,NULL);
        int n=snprintf(codec,sizeof(codec),"m=video 0 RTP/AVP 96\r\na=rtpmap:96 H264/90000\r\na=fmtp:96 packetization-mode=1;profile-level-id=%02x%02x%02x;sprop-parameter-sets=%s,%s\r\n",c->sps[1],c->sps[2],c->sps[3],sps,pps);
        if(n<0 || (size_t)n>=sizeof(codec))return reply(c,r->cseq,500,NULL,NULL);
    }
    char sdp[2048],extra[256];
    int n=snprintf(sdp,sizeof(sdp),"v=0\r\no=- %" PRIu32 " 1 IN IP4 0.0.0.0\r\ns=Kandao Focus USB\r\nc=IN IP4 0.0.0.0\r\nt=0 0\r\na=control:*\r\na=range:npt=now-\r\n%sa=control:trackID=0\r\na=framesize:%u %u-%u\r\n",c->rtp.ssrc,codec,c->codec==CAM_JPEG?26:96,c->width,c->height);
    snprintf(extra,sizeof(extra),"Content-Type: application/sdp\r\nContent-Base: %s/\r\n",c->base);
    return n>0 && (size_t)n<sizeof(sdp) && reply(c,r->cseq,200,extra,sdp);
}
/* Returns false to close the connection, including after a successful teardown. */
static bool process(client_t *c,request_t *r) {
    const char *path=uri_path(r->uri);
    if(!strcmp(r->method,"OPTIONS"))return reply(c,r->cseq,200,"Public: OPTIONS, DESCRIBE, SETUP, PLAY, GET_PARAMETER, TEARDOWN\r\n",NULL);
    if(!authorized(r->authorization))return reply(c,r->cseq,401,"WWW-Authenticate: Basic realm=\"Kandao Focus\"\r\n",NULL);
    c->last_request=esp_timer_get_time();
    if(!aggregate(path) && !track(path))return reply(c,r->cseq,404,NULL,NULL);
    if(r->invalid_range)return reply(c,r->cseq,457,NULL,NULL);
    if(!strcmp(r->method,"DESCRIBE")) {
        if(!aggregate(path))return reply(c,r->cseq,459,NULL,NULL);
        return describe(c,r);
    }
    if(!strcmp(r->method,"SETUP")) {
        if(!track(path))return reply(c,r->cseq,459,NULL,NULL);
        if(r->session[0] && !session_matches(c,r->session))return reply(c,r->cseq,454,NULL,NULL);
        if(c->setup)return reply(c,r->cseq,455,NULL,NULL);
        uint8_t channel=0;
        if(!transport_channels(r->transport,&channel))return reply(c,r->cseq,461,NULL,NULL);
        if(!media_ready(c))return reply(c,r->cseq,503,"Retry-After: 2\r\n",NULL);
        c->setup=true;c->channel=channel;
        char extra[256];
        snprintf(extra,sizeof(extra),"Transport: RTP/AVP/TCP;unicast;interleaved=%u-%u;ssrc=%08" PRIX32 "\r\nSession: %s;timeout=%u\r\n",channel,channel+1,c->rtp.ssrc,c->session,SESSION_SECONDS);
        return reply(c,r->cseq,200,extra,NULL);
    }
    if(!strcmp(r->method,"PLAY") || !strcmp(r->method,"GET_PARAMETER") || !strcmp(r->method,"TEARDOWN")) {
        if(!session_matches(c,r->session))return reply(c,r->cseq,454,NULL,NULL);
        if(!aggregate(path))return reply(c,r->cseq,459,NULL,NULL);
        char extra[320];
        snprintf(extra,sizeof(extra),"Session: %s;timeout=%u\r\n",c->session,SESSION_SECONDS);
        if(!strcmp(r->method,"PLAY")) {
            if(c->playing)return reply(c,r->cseq,455,NULL,NULL);
            if(!media_ready(c))return reply(c,r->cseq,503,"Retry-After: 2\r\n",NULL);
            c->timestamp=clock90();c->last_frame=0;c->last_frame_time=esp_timer_get_time();
            c->capture_clock_ready=false;c->capture_clock_offset=0;
            c->playing=true;c->waiting_idr=c->codec==CAM_H264;
            snprintf(extra,sizeof(extra),"Session: %s;timeout=%u\r\nRange: npt=now-\r\nRTP-Info: url=%s/trackID=0;seq=%u;rtptime=%" PRIu32 "\r\n",c->session,SESSION_SECONDS,c->base,c->rtp.sequence,c->timestamp);
            return reply(c,r->cseq,200,extra,NULL);
        }
        if(!strcmp(r->method,"TEARDOWN")) {
            if(reply(c,r->cseq,200,extra,NULL) && c->playing)sender_report(c,true);
            return false;
        }
        return reply(c,r->cseq,200,extra,NULL);
    }
    return reply(c,r->cseq,405,"Allow: OPTIONS, DESCRIBE, SETUP, PLAY, GET_PARAMETER, TEARDOWN\r\n",NULL);
}
/* Consume complete RTSP requests or interleaved RTCP. Short reads and pipelined
 * messages remain in the per-client buffer. No unbounded header/body allocation. */
static bool consume(client_t *c) {
    while(c->rx_length) {
        if(c->rx[0]=='$') {
            if(c->rx_length<4)return true;
            size_t n=4+(size_t)c->rx[2]*256+c->rx[3];
            if(!c->setup || c->rx[1]!=c->channel+1 || n>RX_CAP)return false;
            if(c->rx_length<n)return true;
            memmove(c->rx,c->rx+n,c->rx_length-n);c->rx_length-=n;continue;
        }
        size_t headers=0;
        for(size_t i=0;i+3<c->rx_length;i++)if(!memcmp(c->rx+i,"\r\n\r\n",4)) {headers=i+4;break;}
        if(!headers)return c->rx_length<RX_CAP;
        if(memchr(c->rx,0,headers))return false;
        char *copy=malloc(headers+1);if(!copy)return false;
        memcpy(copy,c->rx,headers);copy[headers]=0;
        request_t r;bool valid=parse_request(copy,&r);free(copy);
        if(!valid) { reply(c,r.cseq_present?r.cseq:0,400,NULL,NULL);return false; }
        size_t body=r.body_length;
        if(headers+body>RX_CAP)return false;
        if(c->rx_length<headers+body)return true;
        if(!process(c,&r))return false;
        memmove(c->rx,c->rx+headers+body,c->rx_length-headers-body);c->rx_length-=headers+body;
    }
    return true;
}
static bool stream_frame(client_t *c) {
    uint8_t *data=NULL;size_t length=0;camera_info_t info;
    uint64_t capture_us=0;
    esp_err_t err=c->codec==CAM_H264?
        camera_copy_preview_frame(c->last_frame,&data,&length,&info,&capture_us,0):
        camera_copy_frame(c->last_frame,&data,&length,&info,0);
    if(err!=ESP_OK) { free(data);return esp_timer_get_time()-c->last_frame_time<FRAME_TIMEOUT_US; }
    if(c->codec==CAM_H264&&c->last_frame&&info.sequence!=(c->last_frame==UINT32_MAX?1:c->last_frame+1))c->waiting_idr=true;
    c->last_frame=info.sequence;
    if(!inspect_frame(c,data,length,&info)) { free(data);return false; }
    uint32_t timestamp=c->packets?clock90():c->timestamp;
    c->frame_deadline=esp_timer_get_time()+WRITE_TIMEOUT_US;
    rtp_result_t result;
    if(c->codec==CAM_JPEG) {
        rtp_jpeg_t j;result=rtp_jpeg_parse(data,length,&j);
        if(result==RTP_OK)result=rtp_send_jpeg(&c->rtp,&j,timestamp,emit_rtp,c);
    } else {
        bool idr=false;rtp_h264_inspect(data,length,NULL,NULL,NULL,NULL,&idr);
        if(c->waiting_idr && !idr) { c->frame_deadline=0;free(data);return esp_timer_get_time()-c->last_frame_time<FRAME_TIMEOUT_US; }
        /* Preserve USB capture timing while draining queued frames. Using the
         * send clock compresses their spacing after a large IDR write. */
        uint32_t captured=(uint32_t)(capture_us*9/100);
        if(!c->capture_clock_ready){c->capture_clock_offset=c->timestamp-captured;c->capture_clock_ready=true;}
        timestamp=captured+c->capture_clock_offset;
        /* Repeat verified cached parameter sets at the first IDR. They may
         * have arrived before PLAY, and SDP is not used by every receiver. */
        if(c->waiting_idr) {
            uint8_t params[2*PARAM_CAP+8];size_t n=0;
            memcpy(params+n,"\0\0\0\1",4);n+=4;memcpy(params+n,c->sps,c->sps_length);n+=c->sps_length;
            memcpy(params+n,"\0\0\0\1",4);n+=4;memcpy(params+n,c->pps,c->pps_length);n+=c->pps_length;
            /* Clear markers on the prefix; the final IDR fragment ends the
             * access unit. This uses no second full-frame allocation. */
            result=rtp_send_h264(&c->rtp,params,n,timestamp,emit_parameter,c);
            if(result==RTP_OK)result=rtp_send_h264(&c->rtp,data,length,timestamp,emit_rtp,c);
            if(result==RTP_OK)c->waiting_idr=false;
        } else result=rtp_send_h264(&c->rtp,data,length,timestamp,emit_rtp,c);
    }
    if(result==RTP_OK&&!flush_rtp(c))result=RTP_SEND_FAILED;
    c->frame_deadline=0;free(data);
    if(result!=RTP_OK)return false;
    c->last_frame_time=esp_timer_get_time();
    if(c->last_frame_time-c->last_sr>5000000) { c->last_sr=c->last_frame_time;if(!sender_report(c,false))return false; }
    return true;
}
static void serve(int fd) {
    client_t *c=calloc(1,sizeof(*c));if(!c) {close(fd);return;}
    c->fd=fd;c->rtp.ssrc=esp_random();c->rtp.sequence=(uint16_t)esp_random();
    snprintf(c->session,sizeof(c->session),"%08" PRIx32 "%08" PRIx32,esp_random(),esp_random());
    struct sockaddr_in local;socklen_t local_length=sizeof(local);char ip[48];
    if(!getsockname(fd,(struct sockaddr*)&local,&local_length))inet_ntop(AF_INET,&local.sin_addr,ip,sizeof(ip));
    else network_ip(ip,sizeof(ip));
    snprintf(c->base,sizeof(c->base),"rtsp://%s:%d/live",ip,RTSP_PORT);
    c->last_request=esp_timer_get_time();
    fcntl(fd,F_SETFL,fcntl(fd,F_GETFL,0)|O_NONBLOCK);
    int on=1;setsockopt(fd,IPPROTO_TCP,TCP_NODELAY,&on,sizeof(on));
    for(;;) {
        int64_t now=esp_timer_get_time();
        if(now-c->last_request>(c->setup?SESSION_SECONDS:15)*1000000LL)break;
        fd_set rd;FD_ZERO(&rd);FD_SET(fd,&rd);
        struct timeval tv={.tv_sec=0,.tv_usec=c->playing?10000:250000};
        int ready=select(fd+1,&rd,NULL,NULL,&tv);
        if(ready<0 && errno==EINTR)continue;
        if(ready<0)break;
        if(ready) {
            ssize_t n=recv(fd,c->rx+c->rx_length,RX_CAP-c->rx_length,0);
            if(n<0 && (errno==EAGAIN || errno==EWOULDBLOCK || errno==EINTR))continue;
            if(n<=0)break;
            c->rx_length+=(size_t)n;
            if(!consume(c))break;
        }
        if(c->playing && !stream_frame(c))break;
    }
    shutdown(fd,SHUT_RDWR);close(fd);free(c);
}
static void rtsp_task(void *unused) {
    (void)unused;
    for(;;) {
        int listener=socket(AF_INET,SOCK_STREAM,IPPROTO_IP);
        if(listener<0) {vTaskDelay(pdMS_TO_TICKS(2000));continue;}
        int on=1;setsockopt(listener,SOL_SOCKET,SO_REUSEADDR,&on,sizeof(on));
        struct sockaddr_in address={.sin_family=AF_INET,.sin_port=htons(RTSP_PORT),.sin_addr.s_addr=htonl(INADDR_ANY)};
        if(bind(listener,(struct sockaddr*)&address,sizeof(address)) || listen(listener,1)) {
            ESP_LOGE(TAG,"listen failed: %d",errno);close(listener);vTaskDelay(pdMS_TO_TICKS(2000));continue;
        }
        ESP_LOGI(TAG,"RTSP on %d/live; TCP interleaved; one client",RTSP_PORT);
        for(;;) {
            int fd=accept(listener,NULL,NULL);
            if(fd<0) { if(errno==EINTR)continue;break; }
            serve(fd);
        }
        close(listener);vTaskDelay(pdMS_TO_TICKS(500));
    }
}
void rtsp_start(void) {
    if(started)return;
    if(xTaskCreate(rtsp_task,"rtsp",12288,NULL,4,NULL)==pdPASS)started=true;
    else ESP_LOGE(TAG,"task allocation failed");
}
