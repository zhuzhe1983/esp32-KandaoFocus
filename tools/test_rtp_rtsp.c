/* Host integration harness; built by test_rtp_rtsp.py with tiny IDF shims.
 * Exercises production rtsp.c unchanged against real loopback TCP sockets. */
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include "../main/rtsp.c"
#include "test_rtp_fixture.h"
static int64_t born;
static bool disconnected;
static bool h264_mode;
static bool forced_preview,forced_key;
static uint32_t forced_sequence;
static uint64_t forced_capture_us;
int64_t esp_timer_get_time(void) {struct timespec ts;clock_gettime(CLOCK_MONOTONIC,&ts);return (int64_t)ts.tv_sec*1000000+ts.tv_nsec/1000;}
uint32_t esp_random(void) {static uint32_t state=7654321;state^=state<<13;state^=state>>17;state^=state<<5;return state;}
const char *app_password(void) {return "12345678";}
void network_ip(char *out,size_t n) {snprintf(out,n,"127.0.0.1");}
camera_info_t camera_info(void) {camera_info_t i={.connected=!disconnected,.streaming=!disconnected,.codec=h264_mode?CAM_H264:CAM_JPEG,.width=64,.height=32,.fps=10,.sequence=(uint32_t)((esp_timer_get_time()-born)/100000+1),.length=sizeof(fixture_jpeg)};return i;}
esp_err_t camera_copy_frame(uint32_t after,uint8_t **out,size_t *n,camera_info_t *info,unsigned wait_ms) {
    assert(!forced_preview); /* Streaming H264 must use the ordered API. */
    *out=NULL;*n=0;int64_t until=esp_timer_get_time()+(int64_t)wait_ms*1000;
    do {
        *info=camera_info();
        if(!info->connected)return ESP_ERR_NOT_FOUND;
        if(after!=info->sequence) {
            *n=h264_mode?sizeof(fixture_h264):sizeof(fixture_jpeg);*out=malloc(*n);assert(*out);memcpy(*out,h264_mode?fixture_h264:fixture_jpeg,*n);return ESP_OK;
        }
        if(wait_ms)usleep(1000);
    }while(esp_timer_get_time()<until);
    return ESP_ERR_TIMEOUT;
}
esp_err_t camera_copy_preview_frame(uint32_t after,uint8_t **out,size_t *n,camera_info_t *info,uint64_t *capture_us,unsigned wait_ms) {
    if(forced_preview) {
        static const uint8_t delta[]={0,0,0,1,0x41,0x88};
        *info=(camera_info_t){.connected=true,.streaming=true,.codec=CAM_H264,.width=64,.height=32,.fps=25,.sequence=forced_sequence};
        *n=forced_key?sizeof(fixture_h264):sizeof(delta);*out=malloc(*n);assert(*out);
        memcpy(*out,forced_key?fixture_h264:delta,*n);*capture_us=forced_capture_us;return ESP_OK;
    }
    esp_err_t error=camera_copy_frame(after,out,n,info,wait_ms);
    if(error==ESP_OK) {
        /* Represent retained history instead of jumping to the latest frame. */
        if(after&&info->sequence>after+1)info->sequence=after+1;
        *capture_us=(uint64_t)(born+(int64_t)(info->sequence-1)*100000);
    }
    return error;
}
static void assert_packet_time(int fd,unsigned packets,uint32_t expected) {
    for(unsigned i=0;i<packets;i++) {
        uint8_t prefix[4],packet[RTP_PACKET_MAX];
        assert(recv(fd,prefix,4,MSG_WAITALL)==4&&prefix[0]=='$');
        size_t n=(size_t)prefix[2]*256+prefix[3];assert(n>=12&&n<=sizeof(packet));
        assert(recv(fd,packet,n,MSG_WAITALL)==(ssize_t)n);
        assert(((uint32_t)packet[4]<<24|(uint32_t)packet[5]<<16|(uint32_t)packet[6]<<8|packet[7])==expected);
    }
}
static void ordered_stream_test(void) {
    int pair[2];assert(!socketpair(AF_UNIX,SOCK_STREAM,0,pair));
    client_t c={.fd=pair[0],.codec=CAM_H264,.waiting_idr=true,.timestamp=123400,.last_sr=esp_timer_get_time(),.last_frame_time=esp_timer_get_time()};
    forced_preview=true;forced_key=true;forced_sequence=1;forced_capture_us=1000000;
    assert(stream_frame(&c));assert_packet_time(pair[1],c.packets,123400);
    unsigned before=c.packets;forced_key=false;forced_sequence=2;forced_capture_us=1040000;
    assert(stream_frame(&c));assert_packet_time(pair[1],c.packets-before,127000);
    before=c.packets;forced_sequence=5;forced_capture_us=1160000;
    assert(stream_frame(&c)&&c.waiting_idr&&c.packets==before);
    forced_key=true;forced_sequence=6;forced_capture_us=1200000;
    assert(stream_frame(&c)&&!c.waiting_idr);assert_packet_time(pair[1],c.packets-before,141400);
    forced_preview=false;close(pair[0]);close(pair[1]);
}
void vTaskDelay(unsigned ms) {usleep(ms*1000);}
static void *task_entry(void *p) {void (**entry)(void*)=p;void (*f)(void*)=*entry;free(p);f(NULL);return NULL;}
int xTaskCreate(void (*entry)(void*),const char *name,unsigned stack,void *arg,unsigned priority,void *handle) {
    (void)name;(void)stack;(void)arg;(void)priority;(void)handle;
    void (**stored)(void*)=malloc(sizeof(entry));assert(stored);*stored=entry;
    pthread_t thread;int error=pthread_create(&thread,NULL,task_entry,stored);if(error)free(stored);else pthread_detach(thread);return error?0:1;
}
int main(int argc,char **argv) {
    born=esp_timer_get_time();disconnected=argc>1 && !strcmp(argv[1],"none");h264_mode=argc>1 && !strcmp(argv[1],"h264");
    /* Parser and transport edge cases before network testing. */
    uint8_t ch;
    assert(transport_channels("RTP/AVP/TCP;unicast;interleaved=2-3",&ch) && ch==2);
    assert(!transport_channels("RTP/AVP;unicast;client_port=1000-1001",&ch));
    assert(!transport_channels("RTP/AVP/TCP;multicast;interleaved=0-1",&ch));
    assert(!transport_channels("RTP/AVP/TCP;unicast;interleaved=255-256",&ch));
    assert(!transport_channels("RTP/AVP/TCP;unicast;interleaved=0-1;mode=RECORD",&ch));
    char request[]="PLAY /live RTSP/1.0\r\nCSeq: 3\r\nRange: npt=42-\r\nContent-Length: 3\r\n\r\n";
    request_t parsed;assert(parse_request(request,&parsed) && parsed.invalid_range && parsed.body_length==3);
    char duplicate[]="OPTIONS * RTSP/1.0\r\nCSeq: 2\r\nCSeq: 3\r\n\r\n";assert(!parse_request(duplicate,&parsed));
    /* A peer that stops reading must hit the total write deadline. */
    int pair[2];assert(!socketpair(AF_UNIX,SOCK_STREAM,0,pair));
    int sendbuf=1024;assert(!setsockopt(pair[0],SOL_SOCKET,SO_SNDBUF,&sendbuf,sizeof(sendbuf)));
    assert(!fcntl(pair[0],F_SETFL,O_NONBLOCK));
    uint8_t *bulk=calloc(1,1024*1024);assert(bulk);
    client_t slow={.fd=pair[0],.frame_deadline=esp_timer_get_time()+50000};
    int64_t before=esp_timer_get_time();
    assert(!send_bytes(&slow,bulk,1024*1024));
    assert(esp_timer_get_time()-before<500000);
    free(bulk);close(pair[0]);close(pair[1]);
    ordered_stream_test();
    rtsp_start();puts("READY");fflush(stdout);for(;;)pause();
}
