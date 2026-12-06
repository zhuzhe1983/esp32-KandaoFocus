#include "test_ota_shim.h"
#define OTA_HOST_TEST 1
#include "../main/ota.c"

static void u16(uint8_t*p,unsigned n){p[0]=(uint8_t)n;p[1]=(uint8_t)(n>>8);}
static void u32(uint8_t*p,uint32_t n){for(unsigned i=0;i<4;i++)p[i]=(uint8_t)(n>>(8*i));}
static httpd_req_t request(void){return(httpd_req_t){.content_len=image_size,.header="1",.host="192.168.4.1",.origin="http://192.168.4.1",.type="application/octet-stream",.site="same-origin"};}
static void reset(void){
 memset(&s_ota,0,sizeof(s_ota));s_ota.state="idle";s_ota.boot_checked=true;s_ota.routes_ready=true;
 run_part=boot_part=&factory;next_part=&slot0;strcpy(app_desc.version,"0.2.0+stamp_p4_usbc");app_desc.secure_version=0;
 recovery_mode=recoveries=0;status_code=200;completed=closed=begins=writes=ends=aborts=boot_sets=pauses=resumes=restarts=marks=rollbacks=read_calls=0;
 fail_begin=fail_write=fail_end=fail_verify=fail_boot=fail_prepare=fail_task=fail_async=fail_read=fail_routes=fail_state=fail_mark=0;
 web_ready=net_ready=onvif_ready=device_ready=layout_ok=true;pending_boot=gateheld=false;queued_task=NULL;queued_arg=NULL;now_us=network_ready_after=0;
 image_size=read_limit=verified_length=512;read_pos=0;response[0]=0;
 memset(image,0,sizeof(image));image[0]=0xe9;image[1]=3;image[23]=1;u16(image+12,18);u16(image+15,100);u16(image+17,199);u32(image+28,256);u32(image+32,0xabcd5432);strcpy((char*)image+48,"0.3.0+stamp_p4_usbc");strcpy((char*)image+80,"kandao_bridge");
}
static void upload(void){httpd_req_t r=request();assert(upload_handler(&r)==ESP_OK);if(queued_task)run_queued();}
static void failed_before_write(unsigned code){assert(status_code==(int)code);assert(!begins&&!writes&&!boot_sets);assert(boot_part==run_part);assert(!ota_update_active()&&!gateheld);}
static unsigned tests;
#define CHECK(name,body) do{reset();body;++tests;printf("PASS %s\n",name);}while(0)
int main(void){
 CHECK("same-chip wrong-board rejected before flash",{strcpy((char*)image+48,"0.3.0+stamp_p4");upload();failed_before_write(400);assert(!pauses);});
 CHECK("other chip rejected before flash",{u16(image+12,9);upload();failed_before_write(400);});
 CHECK("other silicon revision rejected",{u16(image+15,301);u16(image+17,399);upload();failed_before_write(400);});
 CHECK("foreign application rejected",{strcpy((char*)image+80,"other_app");upload();failed_before_write(400);});
 CHECK("unterminated and absent profile rejected",{memset(image+48,'a',32);upload();failed_before_write(400);});
 CHECK("missing integrity hash rejected",{image[23]=0;upload();failed_before_write(400);});
 CHECK("merged flash header rejected",{image[0]=0xff;upload();failed_before_write(400);});
 CHECK("security version change rejected",{u32(image+36,1);upload();failed_before_write(400);});
 CHECK("header interruption never erases",{read_limit=100;upload();failed_before_write(408);assert(!pauses);});
 CHECK("upload interruption aborts inactive slot and resumes",{read_limit=400;upload();assert(status_code==408&&begins==1&&writes&&aborts==1&&!ends&&!boot_sets&&resumes==1);assert(!gateheld&&boot_part==run_part);});
 CHECK("oversize rejected without worker",{httpd_req_t r=request();r.content_len=0x200001;upload_handler(&r);failed_before_write(413);assert(!queued_task);});
 CHECK("wrong Origin blocked",{httpd_req_t r=request();r.origin="http://192.168.4.1.evil";upload_handler(&r);failed_before_write(403);});
 CHECK("missing custom header blocked",{httpd_req_t r=request();r.header=NULL;upload_handler(&r);failed_before_write(403);});
 CHECK("cross-site fetch blocked",{httpd_req_t r=request();r.site="cross-site";upload_handler(&r);failed_before_write(403);});
 CHECK("wrong content type blocked",{httpd_req_t r=request();r.type="multipart/form-data";upload_handler(&r);failed_before_write(415);});
 CHECK("non-browser custom-header client accepted",{httpd_req_t r=request();r.origin=NULL;r.site=NULL;upload_handler(&r);run_queued();assert(status_code==200&&boot_sets==1&&s_ota.reboot_required);});
 CHECK("concurrent upload cannot enter",{httpd_req_t r=request();upload_handler(&r);assert(queued_task&&ota_update_active()&&gateheld);httpd_req_t second=request();upload_handler(&second);assert(status_code==409&&!begins);status_handler(&second);assert(strstr(response,"\"busy\":true"));run_queued();assert(status_code==200&&boot_sets==1);});
 CHECK("external reboot gate blocks upload",{gateheld=true;gateowner=DEVICE_MAINTENANCE_REBOOT;httpd_req_t r=request();upload_handler(&r);assert(status_code==409&&!begins&&!queued_task&&gateheld&&!ota_update_active());});
 CHECK("running partition never overwritten",{next_part=run_part;upload();failed_before_write(409);});
 CHECK("pending next-boot partition never overwritten",{boot_part=&slot0;upload();assert(status_code==409&&!begins&&!boot_sets&&!gateheld);});
 CHECK("camera must quiesce before writing",{fail_prepare=1;upload();failed_before_write(503);assert(pauses==1&&resumes==1);});
 CHECK("USB recovery retries normal quiesce before flash",{fail_prepare=1;recovery_mode=1;upload();assert(status_code==200&&recoveries==1&&pauses==2&&begins==1&&boot_sets==1);});
 CHECK("USB reset alone cannot authorize flash",{fail_prepare=1;recovery_mode=2;upload();failed_before_write(503);assert(recoveries==1&&pauses==2);});
 CHECK("erase failure resumes camera",{fail_begin=1;upload();assert(status_code==503&&begins==1&&!writes&&!boot_sets&&resumes==1&&!aborts&&!gateheld);});
 CHECK("write failure aborts and resumes",{fail_write=1;upload();assert(status_code==503&&aborts==1&&resumes==1&&!boot_sets&&!gateheld);});
 CHECK("hash failure cannot select boot",{fail_end=1;upload();assert(status_code==400&&ends==1&&!aborts&&!boot_sets&&resumes==1&&!gateheld);});
 CHECK("verified image length mismatch rejected",{verified_length=480;upload();assert(status_code==400&&ends==1&&!boot_sets&&resumes==1&&!gateheld);});
 CHECK("whole image verification failure rejected",{fail_verify=1;upload();assert(status_code==400&&!boot_sets&&resumes==1&&!gateheld);});
 CHECK("boot selection failure resumes",{fail_boot=1;upload();assert(status_code==503&&boot_sets==1&&boot_part==run_part&&resumes==1&&!gateheld);});
 CHECK("worker allocation failure releases maintenance",{fail_task=1;upload();failed_before_write(503);assert(completed==1);});
 CHECK("async allocation failure releases maintenance",{fail_async=1;upload();failed_before_write(503);assert(!completed);});
 CHECK("first-boot verification blocks new update",{s_ota.boot_checked=false;httpd_req_t r=request();upload_handler(&r);failed_before_write(409);});
 CHECK("successful OTA remains paused until explicit reboot",{upload();assert(status_code==200&&begins==1&&ends==1&&boot_sets==1&&boot_part==next_part&&resumes==0&&gateheld&&s_ota.reboot_required);assert(strstr(response,"0.3.0+stamp_p4_usbc"));httpd_req_t r=request();r.content_len=0;reboot_handler(&r);assert(status_code==200&&queued_task&&restarts==0);reboot_handler(&r);assert(status_code==409);run_queued();assert(restarts==1);});
 CHECK("normal reboot quiesces asynchronously with HTTP responsive",{httpd_req_t r=request();r.content_len=0;reboot_handler(&r);assert(queued_task&&pauses==0&&gateheld&&gateowner==DEVICE_MAINTENANCE_REBOOT);status_handler(&r);assert(status_code==200&&strstr(response,"rebooting"));run_queued();assert(restarts==1&&pauses==1&&completed==1);});
 CHECK("unsafe reboot canceled and camera resumed",{fail_prepare=1;httpd_req_t r=request();r.content_len=0;reboot_handler(&r);assert(pauses==0);run_queued();assert(status_code==503&&resumes==1&&!restarts&&!gateheld&&!ota_update_active());});
 CHECK("reboot worker allocation failure releases gate",{fail_task=1;httpd_req_t r=request();r.content_len=0;reboot_handler(&r);assert(status_code==503&&!pauses&&!restarts&&!gateheld&&completed==1);});
 CHECK("no reboot while upload active",{httpd_req_t r=request();upload_handler(&r);r.content_len=0;reboot_handler(&r);assert(status_code==409&&!restarts);run_queued();});
 CHECK("boot verification needs actual AP and HTTP ready",{pending_boot=true;net_ready=false;ota_boot_check_start();run_queued();assert(!marks&&rollbacks==1&&s_ota.boot_pending&&!s_ota.boot_checked);});
 CHECK("missing OTA routes triggers rollback",{pending_boot=true;fail_routes=1;ota_register(NULL);ota_boot_check_start();run_queued();assert(!marks&&rollbacks==1);});
 CHECK("missing ONVIF routes triggers rollback",{pending_boot=true;onvif_ready=false;ota_boot_check_start();run_queued();assert(!marks&&rollbacks==1);});
 CHECK("device initialization failure triggers rollback",{pending_boot=true;device_ready=false;ota_boot_check_start();run_queued();assert(!marks&&rollbacks==1);});
 CHECK("camera absence does not prevent healthy boot",{pending_boot=true;ota_boot_check_start();run_queued();assert(marks==1&&!rollbacks&&!s_ota.boot_pending&&s_ota.boot_checked&&now_us==2000000);});
 CHECK("slow valid-image AP cold start can become ready",{net_ready=false;network_ready_after=35000000;ota_boot_check_start();run_queued();assert(!marks&&!rollbacks&&s_ota.boot_checked&&now_us==37000000);});
 CHECK("unknown OTA image state is never marked checked",{run_part=boot_part=&slot0;fail_state=1;ota_boot_check_start();run_queued();assert(!marks&&!s_ota.boot_checked&&s_ota.error[0]);});
 CHECK("failed valid-state commit requests rollback",{pending_boot=true;fail_mark=1;ota_boot_check_start();run_queued();assert(marks==1&&rollbacks==1&&!s_ota.boot_checked);});
 CHECK("failed boot worker creation requests rollback",{pending_boot=true;fail_task=1;ota_boot_check_start();assert(rollbacks==1&&!marks);});
 CHECK("malformed prefix fuzz remains bounded",{uint32_t rng=1;for(unsigned k=0;k<20000;k++){uint8_t bytes[FOCUS_OTA_PREFIX_SIZE];for(unsigned i=0;i<sizeof(bytes);i++){rng=rng*1664525+1013904223;bytes[i]=(uint8_t)(rng>>24);}assert(focus_ota_validate_prefix(bytes,sizeof(bytes),"stamp_p4_usbc",18,103,0));}});
 printf("%u OTA contract checks passed\n",tests);return 0;
}
