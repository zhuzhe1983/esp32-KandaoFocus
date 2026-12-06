/* IPv4 WS-Discovery 2005/04 Probe responder. No Resolve, remote Discovery,
 * Hello/Bye or certified ONVIF Profile conformance is advertised. */
#include "app.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "nvs.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DISC_GROUP "239.255.255.250"
#define DISC_PORT 3702
#define DISC_BODY_MAX 8192
#define DISC_RESPONSE_MAX 4096
#define NS_DISC "http://schemas.xmlsoap.org/ws/2005/04/discovery"
#define NS_WSA "http://schemas.xmlsoap.org/ws/2004/08/addressing"
extern bool onvif_discovery_probe(const char *,size_t,char *,size_t);
static const char *TAG="discovery";
static bool started;

static bool escape_xml(const char *input,char *out,size_t cap) {
    size_t used=0;
    for (;*input;++input) {
        const char *e=NULL;
        switch (*input) { case '&':e="&amp;";break;case '<':e="&lt;";break;case '>':e="&gt;";break;case '\'':e="&apos;";break;case '"':e="&quot;";break; }
        size_t n=e?strlen(e):1;if (used+n>=cap) return false;
        if (e) memcpy(out+used,e,n);else out[used]=*input;used+=n;
    }
    out[used]=0;return true;
}
static void device_uuid(char *out,size_t cap) {
    uint8_t mac[6]={0};
    if (esp_read_mac(mac,ESP_MAC_BASE)!=ESP_OK) { out[0]=0;return; }
    snprintf(out,cap,"00000000-0000-4000-8000-%02x%02x%02x%02x%02x%02x",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
}
static uint32_t boot_instance(void) {
    nvs_handle_t handle;uint32_t instance=0;
    if (nvs_open("discovery",NVS_READWRITE,&handle)!=ESP_OK) return 0;
    esp_err_t err=nvs_get_u32(handle,"instance",&instance);
    if (err!=ESP_OK && err!=ESP_ERR_NVS_NOT_FOUND) {nvs_close(handle);return 0;}
    ++instance;if (!instance) instance=1;
    err=nvs_set_u32(handle,"instance",instance);
    if (err==ESP_OK) err=nvs_commit(handle);
    nvs_close(handle);return err==ESP_OK?instance:0;
}
typedef struct { esp_netif_t *netif; esp_netif_ip_info_t info; uint32_t joined; int index; } iface_t;
static void refresh_interfaces(int sock,iface_t *ifs) {
    const char *keys[]={"WIFI_STA_DEF","WIFI_AP_DEF"};
    for (unsigned i=0;i<2;++i) {
        iface_t *f=&ifs[i];
        f->netif=esp_netif_get_handle_from_ifkey(keys[i]);
        memset(&f->info,0,sizeof(f->info));f->index=0;
        if (f->netif && esp_netif_is_netif_up(f->netif) && esp_netif_get_ip_info(f->netif,&f->info)==ESP_OK)
            f->index=esp_netif_get_netif_impl_index(f->netif);
        uint32_t addr=f->index>0?f->info.ip.addr:0;
        if (f->joined==addr) continue;
        struct ip_mreq m={.imr_multiaddr.s_addr=inet_addr(DISC_GROUP),.imr_interface.s_addr=f->joined};
        if (f->joined) setsockopt(sock,IPPROTO_IP,IP_DROP_MEMBERSHIP,&m,sizeof(m));
        f->joined=0;
        if (addr) {
            m.imr_interface.s_addr=addr;
            if (!setsockopt(sock,IPPROTO_IP,IP_ADD_MEMBERSHIP,&m,sizeof(m))) f->joined=addr;
            else ESP_LOGW(TAG,"multicast join failed on %s: %d",keys[i],errno);
        }
    }
}
static uint32_t receiving_ip(const iface_t *ifs,unsigned index,uint32_t source) {
    for (unsigned i=0;i<2;++i) if (index && ifs[i].index==(int)index) return ifs[i].info.ip.addr;
    /* Only a fallback for builds without ancillary data. Prefer matching subnet,
     * never return a STA address to a client on the setup AP. */
    for (unsigned i=0;i<2;++i)
        if (ifs[i].index>0 && ifs[i].info.ip.addr &&
            (source&ifs[i].info.netmask.addr)==(ifs[i].info.ip.addr&ifs[i].info.netmask.addr)) return ifs[i].info.ip.addr;
    return 0; /* Do not advertise an arbitrary, unreachable address. */
}
static void send_match(const struct sockaddr_in *peer,uint32_t local_ip,const char *uuid,
                       uint32_t instance,uint32_t message,const char *relates,char *response) {
    char escaped[1536],ip[INET_ADDRSTRLEN];struct in_addr addr={.s_addr=local_ip};
    if (!escape_xml(relates,escaped,sizeof(escaped)) || !inet_ntop(AF_INET,&addr,ip,sizeof(ip))) return;
    int n=snprintf(response,DISC_RESPONSE_MAX,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<s:Envelope xmlns:s=\"http://www.w3.org/2003/05/soap-envelope\" xmlns:a=\"%s\" xmlns:d=\"%s\" xmlns:dn=\"http://www.onvif.org/ver10/network/wsdl\" xmlns:tds=\"http://www.onvif.org/ver10/device/wsdl\">"
        "<s:Header><a:MessageID>urn:uuid:%08lx-%04lx-4000-8000-%012lx</a:MessageID>"
        "<a:RelatesTo>%s</a:RelatesTo><a:To>%s/role/anonymous</a:To>"
        "<a:Action>%s/ProbeMatches</a:Action><d:AppSequence InstanceId=\"%lu\" MessageNumber=\"%lu\"/></s:Header>"
        "<s:Body><d:ProbeMatches><d:ProbeMatch><a:EndpointReference><a:Address>urn:uuid:%s</a:Address></a:EndpointReference>"
        "<d:Types>dn:NetworkVideoTransmitter tds:Device</d:Types>"
        "<d:Scopes>onvif://www.onvif.org/type/video_encoder onvif://www.onvif.org/type/ptz onvif://www.onvif.org/name/KandaoFocus onvif://www.onvif.org/hardware/ESP32USBHost</d:Scopes>"
        "<d:XAddrs>http://%s/onvif/device_service</d:XAddrs><d:MetadataVersion>1</d:MetadataVersion>"
        "</d:ProbeMatch></d:ProbeMatches></s:Body></s:Envelope>",
        NS_WSA,NS_DISC,(unsigned long)instance,(unsigned long)(message&0xffff),
        (unsigned long)esp_random(),escaped,NS_WSA,NS_DISC,(unsigned long)instance,(unsigned long)message,uuid,ip);
    if (n<0 || n>=DISC_RESPONSE_MAX) return;
    /* Binding the reply socket to the actual receiving local address also
     * ensures replies leave the AP for AP probes when STA is the default route.
     * SO_REUSEADDR permits its 3702 source port alongside the listener. */
    int tx=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);if (tx<0) return;
    int yes=1;setsockopt(tx,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof(yes));
    struct sockaddr_in local={.sin_family=AF_INET,.sin_port=htons(DISC_PORT),.sin_addr.s_addr=local_ip};
    if (!bind(tx,(struct sockaddr*)&local,sizeof(local))) sendto(tx,response,(size_t)n,0,(const struct sockaddr*)peer,sizeof(*peer));
    close(tx);
}
static void discovery_task(void *arg) {
    (void)arg;
    char *body=malloc(DISC_BODY_MAX),*response=malloc(DISC_RESPONSE_MAX);
    char uuid[40];device_uuid(uuid,sizeof(uuid));
    if (!body || !response || !uuid[0]) { ESP_LOGE(TAG,"allocation or MAC identity failed");goto done; }
    uint32_t instance=boot_instance(),message=0;
    if (!instance) {ESP_LOGE(TAG,"cannot persist discovery boot sequence");goto done;}
    for (;;) {
        int sock=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
        if (sock<0) { vTaskDelay(pdMS_TO_TICKS(1000));continue; }
        int yes=1;setsockopt(sock,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof(yes));
        setsockopt(sock,IPPROTO_IP,IP_PKTINFO,&yes,sizeof(yes));
        struct timeval timeout={.tv_sec=1};setsockopt(sock,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout));
        struct sockaddr_in listen_addr={.sin_family=AF_INET,.sin_port=htons(DISC_PORT),.sin_addr.s_addr=htonl(INADDR_ANY)};
        if (bind(sock,(struct sockaddr*)&listen_addr,sizeof(listen_addr))) {ESP_LOGW(TAG,"bind: %d",errno);close(sock);vTaskDelay(pdMS_TO_TICKS(1000));continue;}
        iface_t ifs[2]={0};TickType_t window=xTaskGetTickCount();unsigned replies=0;
        ESP_LOGI(TAG,"WS-Discovery IPv4 Probe listener on UDP3702");
        for (;;) {
            refresh_interfaces(sock,ifs);
            struct sockaddr_in peer={0};struct iovec iov={.iov_base=body,.iov_len=DISC_BODY_MAX};
            union { struct cmsghdr align; char bytes[CMSG_SPACE(sizeof(struct in_pktinfo))]; } ancillary;
            struct msghdr msg={.msg_name=&peer,.msg_namelen=sizeof(peer),.msg_iov=&iov,.msg_iovlen=1,.msg_control=ancillary.bytes,.msg_controllen=sizeof(ancillary.bytes)};
            int n=recvmsg(sock,&msg,0);
            if (n<0) { if (errno==EAGAIN || errno==EWOULDBLOCK || errno==EINTR) continue;break; }
            if (n<=0 || msg.msg_flags&(MSG_TRUNC|MSG_CTRUNC) || peer.sin_family!=AF_INET || !peer.sin_addr.s_addr) continue;
            TickType_t now=xTaskGetTickCount();if ((now-window)>=pdMS_TO_TICKS(1000)) {window=now;replies=0;}
            if (replies>=5) continue;
            unsigned index=0;
            for (struct cmsghdr *c=CMSG_FIRSTHDR(&msg);c;c=CMSG_NXTHDR(&msg,c))
                if (c->cmsg_level==IPPROTO_IP && c->cmsg_type==IP_PKTINFO && c->cmsg_len>=CMSG_LEN(sizeof(struct in_pktinfo))) index=((struct in_pktinfo*)CMSG_DATA(c))->ipi_ifindex;
            uint32_t local=receiving_ip(ifs,index,peer.sin_addr.s_addr);if (!local) continue;
            char relates[256];if (!onvif_discovery_probe(body,(size_t)n,relates,sizeof(relates))) continue;
            ++replies;vTaskDelay(pdMS_TO_TICKS(esp_random()%101));
            send_match(&peer,local,uuid,instance,++message,relates,response);
        }
        close(sock);vTaskDelay(pdMS_TO_TICKS(1000));
    }
done:
    free(body);free(response);started=false;vTaskDelete(NULL);
}
void discovery_start(void) {
    if (started) return;
    started=true;
    if (xTaskCreate(discovery_task,"wsdiscovery",6144,NULL,3,NULL)!=pdPASS) {started=false;ESP_LOGE(TAG,"task allocation failed");}
}
