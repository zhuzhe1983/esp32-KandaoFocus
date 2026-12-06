#!/usr/bin/env python3
"""Compile the production SOAP/parser source with host I/O stubs and test it.

No camera or network access. OpenSSL supplies real SHA-1/Base64 in place of the
ESP mbedTLS APIs. Cross-build still verifies the production mbedTLS integration.
Run: python3 firmware/tools/test_onvif.py
"""
import base64
import ctypes
import hashlib
import json
import os
from pathlib import Path
import random
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
SOAP = "http://www.w3.org/2003/05/soap-envelope"
DEV = "http://www.onvif.org/ver10/device/wsdl"
MED = "http://www.onvif.org/ver10/media/wsdl"
PTZ = "http://www.onvif.org/ver20/ptz/wsdl"
IMG = "http://www.onvif.org/ver20/imaging/wsdl"
TT = "http://www.onvif.org/ver10/schema"
WSSE = "http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-wssecurity-secext-1.0.xsd"
WSU = "http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-wssecurity-utility-1.0.xsd"
DISC = "http://schemas.xmlsoap.org/ws/2005/04/discovery"
WSA = "http://schemas.xmlsoap.org/ws/2004/08/addressing"
SECRET = "12345678"

STUBS = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <openssl/evp.h>
#include "cJSON.h"
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_INVALID_STATE 259
#define ESP_ERR_INVALID_ARG 258
#define ESP_ERR_NOT_SUPPORTED 262
#define ESP_ERR_TIMEOUT 263
#define pdPASS 1
#define HTTPD_400_BAD_REQUEST 400
#define HTTPD_500_INTERNAL_SERVER_ERROR 500
#define HTTP_POST 1
#define ESP_LOGE(...) ((void)0)
typedef void *httpd_handle_t;
typedef struct {size_t content_len;void *user_ctx;} httpd_req_t;
typedef struct {const char *uri;int method;esp_err_t (*handler)(httpd_req_t*);void *user_ctx;} httpd_uri_t;
typedef enum { CAM_NONE=0,CAM_JPEG=1,CAM_H264=2 } cam_codec_t;
typedef struct {bool connected,streaming;cam_codec_t codec;unsigned width,height,fps;uint32_t sequence;size_t length;} camera_info_t;
static camera_info_t cam;
static int moves,stops,basic_allowed,io_offset,response_status,usb_result;
static float last_pan,last_tilt;
static unsigned last_duration;
static char response_body[16384];
static const char *request_body;
static int64_t fake_us;
static time_t fake_now=1796392800;
static char options_text[24000];
static int parameter_writes,video_writes,confirmation_error,device_error,async_begins,async_completes,registered_routes,registration_error_at;
static char last_parameter[40],saved_hostname[64]="Focus-001122",saved_ntp[254]="pool.ntp.org";
static int64_t last_parameter_value;
static unsigned selected_mode;
static bool defer_worker,fail_worker,fail_async;
static void (*queued_worker)(void*);
static void *queued_arg;
time_t test_time(time_t *out) {if(out)*out=fake_now;return fake_now;}
#define time test_time
int64_t esp_timer_get_time(void) {return fake_us;}
bool esp_sntp_enabled(void) {return false;}
camera_info_t camera_info(void){return cam;}
cJSON *camera_options_json(void){return cJSON_Parse(options_text);}
esp_err_t camera_apply_parameter_confirmed(unsigned epoch,const char *id,int64_t value,unsigned timeout){
 (void)timeout;parameter_writes++;snprintf(last_parameter,sizeof(last_parameter),"%s",id);last_parameter_value=value;
 if(confirmation_error)return confirmation_error;
 cJSON *o=camera_options_json(),*e=cJSON_GetObjectItemCaseSensitive(o,"epoch");
 if(!cJSON_IsNumber(e)||(unsigned)e->valuedouble!=epoch){cJSON_Delete(o);return ESP_ERR_INVALID_STATE;}
 cJSON *row;cJSON_ArrayForEach(row,cJSON_GetObjectItemCaseSensitive(o,"controls")){
  cJSON *name=cJSON_GetObjectItemCaseSensitive(row,"id");if(cJSON_IsString(name)&&!strcmp(name->valuestring,id))cJSON_SetNumberValue(cJSON_GetObjectItemCaseSensitive(row,"value"),(double)value);
 }
 char *s=cJSON_PrintUnformatted(o);if(s){snprintf(options_text,sizeof(options_text),"%s",s);free(s);}cJSON_Delete(o);return 0;
}
esp_err_t camera_select_video_confirmed(unsigned epoch,unsigned mode,unsigned timeout){(void)epoch;(void)timeout;video_writes++;selected_mode=mode;return confirmation_error;}
typedef enum {DEVICE_TIME_MANUAL=0,DEVICE_TIME_NTP=1} device_time_mode_t;
typedef struct {int year,month,day,hour,minute,second;} device_datetime_t;
typedef struct {bool from_dhcp;char server[254];} device_ntp_config_t;
typedef struct {device_time_mode_t mode;bool clock_set,ntp_running,ntp_synced,daylight_savings;char timezone[5];time_t utc,last_sync_utc;esp_err_t last_ntp_error;} device_time_status_t;
static device_time_mode_t selected_time_mode;
esp_err_t device_get_hostname(char *out,size_t cap){snprintf(out,cap,"%s",saved_hostname);return device_error;}
esp_err_t device_set_hostname(const char *s){if(device_error)return device_error;if(!s[0]||strchr(s,' '))return ESP_ERR_INVALID_ARG;snprintf(saved_hostname,sizeof(saved_hostname),"%s",s);return 0;}
esp_err_t device_get_ntp(device_ntp_config_t *o){o->from_dhcp=false;snprintf(o->server,sizeof(o->server),"%s",saved_ntp);return device_error;}
esp_err_t device_set_ntp(const char *s){if(device_error)return device_error;if(!s[0]||strchr(s,' '))return ESP_ERR_INVALID_ARG;snprintf(saved_ntp,sizeof(saved_ntp),"%s",s);return 0;}
esp_err_t device_get_time(device_time_status_t *o){memset(o,0,sizeof(*o));o->mode=selected_time_mode;o->utc=fake_now;return device_error;}
esp_err_t device_set_time(device_time_mode_t mode,bool dst,const char *zone,const device_datetime_t *utc){
 if(device_error)return device_error;if(dst||(strcmp(zone,"UTC")&&strcmp(zone,"UTC0")))return ESP_ERR_NOT_SUPPORTED;
 if(mode==DEVICE_TIME_MANUAL&&(!utc||utc->year<2000||utc->year>2099))return ESP_ERR_INVALID_ARG;
 selected_time_mode=mode;return 0;
}
esp_err_t device_schedule_reboot(unsigned delay){(void)delay;return device_error;}
esp_err_t camera_move(float p,float t,unsigned ms){moves++;last_pan=p;last_tilt=t;last_duration=ms;return usb_result;}
esp_err_t camera_stop(void){stops++;return usb_result;}
void network_identity(char *out,size_t cap){snprintf(out,cap,"001122aabbcc");}
void network_ip(char *out,size_t cap){snprintf(out,cap,"192.168.4.1");}
const char *app_password(void){return "12345678";}
const char *app_firmware_version(void){return "0.2.0+native-test";}
const char *app_board_profile(void){return "native-test-board";}
bool protocol_authorize(httpd_req_t *r){(void)r;if(!basic_allowed){response_status=401;strcpy(response_body,"Unauthorized");}return basic_allowed;}
int httpd_req_recv(httpd_req_t *r,char *out,size_t n){(void)r;memcpy(out,request_body+io_offset,n);io_offset+=(int)n;return (int)n;}
int httpd_req_to_sockfd(httpd_req_t *r){(void)r;return -1;}
esp_err_t httpd_resp_send_err(httpd_req_t *r,int status,const char *s){(void)r;response_status=status;snprintf(response_body,sizeof(response_body),"%s",s);return 0;}
esp_err_t httpd_resp_set_status(httpd_req_t *r,const char *s){(void)r;response_status=atoi(s);return 0;}
esp_err_t httpd_resp_set_type(httpd_req_t *r,const char *s){(void)r;(void)s;return 0;}
esp_err_t httpd_resp_set_hdr(httpd_req_t *r,const char *a,const char *b){(void)r;(void)a;(void)b;return 0;}
esp_err_t httpd_resp_send(httpd_req_t *r,const char *s,size_t n){(void)r;if(n>=sizeof(response_body))abort();memcpy(response_body,s,n);response_body[n]=0;return 0;}
esp_err_t httpd_register_uri_handler(httpd_handle_t h,const httpd_uri_t *u){(void)h;(void)u;return ++registered_routes==registration_error_at?-1:0;}
esp_err_t httpd_req_async_handler_begin(httpd_req_t *req,httpd_req_t **out){if(fail_async)return -1;*out=malloc(sizeof(**out));if(!*out)return -1;**out=*req;async_begins++;return 0;}
esp_err_t httpd_req_async_handler_complete(httpd_req_t *req){async_completes++;free(req);return 0;}
int xTaskCreate(void (*fn)(void*),const char *name,unsigned stack,void *arg,unsigned pri,void *handle){(void)name;(void)stack;(void)pri;(void)handle;if(fail_worker)return 0;if(defer_worker){queued_worker=fn;queued_arg=arg;}else fn(arg);return pdPASS;}
void vTaskDelete(void *arg){(void)arg;}
typedef int mbedtls_md_info_t;
#define MBEDTLS_MD_SHA1 1
const mbedtls_md_info_t *mbedtls_md_info_from_type(int t){static const int v=1;return t==1?&v:NULL;}
int mbedtls_md(const mbedtls_md_info_t *md,const unsigned char *p,size_t n,unsigned char *out){(void)md;unsigned olen=0;return EVP_Digest(p,n,out,&olen,EVP_sha1(),NULL)==1&&olen==20?0:-1;}
int mbedtls_base64_decode(unsigned char *out,size_t cap,size_t *olen,const unsigned char *in,size_t n){
 unsigned char tmp[256];if(!n||n%4||n>252)return -1;
 for(size_t i=0;i<n;i++)if(!((in[i]>='a'&&in[i]<='z')||(in[i]>='A'&&in[i]<='Z')||(in[i]>='0'&&in[i]<='9')||in[i]=='+'||in[i]=='/'||(in[i]=='='&&i>=n-2)))return -1;
 int len=EVP_DecodeBlock(tmp,in,(int)n);if(len<0)return -1;if(in[n-1]=='=')len--;if(in[n-2]=='=')len--;if((size_t)len>cap)return -1;memcpy(out,tmp,len);*olen=(size_t)len;return 0;
}
#define ONVIF_HOST_TEST 1
'''
WRAPPERS = r'''
const char *test_request(const char *xml,const char *service,int basic,int connected,int streaming,int codec){
 request_body=xml;basic_allowed=basic;io_offset=0;response_status=200;response_body[0]=0;
 cam=(camera_info_t){.connected=connected,.streaming=streaming,.codec=codec,.width=1280,.height=720,.fps=10};
 const char *stable=!strcmp(service,"media")?"media":!strcmp(service,"ptz")?"ptz":!strcmp(service,"imaging")?"imaging":"device";
 httpd_req_t req={.content_len=strlen(xml),.user_ctx=(void*)stable};soap_handler(&req);return response_body;
}
void test_reset(void){moves=stops=usb_result=parameter_writes=video_writes=confirmation_error=device_error=async_begins=async_completes=registered_routes=registration_error_at=0;defer_worker=fail_worker=fail_async=false;selected_time_mode=DEVICE_TIME_MANUAL;fake_now=1796392800;fake_us=0;memset(nonce_windows,0,sizeof(nonce_windows));nonce_epoch_set=false;atomic_store(&write_worker_active,false);strcpy(saved_hostname,"Focus-001122");strcpy(saved_ntp,"pool.ntp.org");}
void test_clock(int64_t utc,int64_t tick){fake_now=(time_t)utc;fake_us=tick;}
int test_status(void){return response_status;}
int test_moves(void){return moves;}
int test_stops(void){return stops;}
float test_pan(void){return last_pan;}
float test_tilt(void){return last_tilt;}
unsigned test_duration(void){return last_duration;}
void test_usb_error(int e){usb_result=e;}
int test_probe(const char *xml){char id[256];return onvif_discovery_probe(xml,strlen(xml),id,sizeof(id));}
int test_created_epoch(const char *s,int64_t *epoch){return created_epoch(s,epoch);}
void test_options(const char *s){snprintf(options_text,sizeof(options_text),"%s",s);}
int test_parameter_writes(void){return parameter_writes;}
int test_video_writes(void){return video_writes;}
const char *test_last_parameter(void){return last_parameter;}
int64_t test_parameter_value(void){return last_parameter_value;}
unsigned test_selected_mode(void){return selected_mode;}
void test_confirmation_error(int e){confirmation_error=e;}
void test_device_error(int e){device_error=e;}
void test_defer_worker(int e){defer_worker=e;}
void test_worker_failure(int create,int begin){fail_worker=create;fail_async=begin;}
void test_run_worker(void){void (*fn)(void*)=queued_worker;void *a=queued_arg;queued_worker=NULL;queued_arg=NULL;if(fn)fn(a);}
const char *test_response(void){return response_body;}
int test_async_balance(void){return async_begins-async_completes;}
int test_worker_active(void){return atomic_load(&write_worker_active);}
int test_register(int failure){registered_routes=0;registration_error_at=failure;onvif_register(NULL);return onvif_is_ready();}
'''


def envelope(method, namespace=DEV, args="", header="", prefix="t"):
    return (f'<s:Envelope xmlns:s="{SOAP}" xmlns:{prefix}="{namespace}" xmlns:tt="{TT}">'
            f'{"<s:Header>" + header + "</s:Header>" if header else ""}'
            f'<s:Body><{prefix}:{method}>{args}</{prefix}:{method}></s:Body></s:Envelope>')


def wsse(nonce=b"0123456789abcdef", created="2026-12-04T14:00:00Z", secret=SECRET):
    digest = base64.b64encode(hashlib.sha1(nonce + created.encode() + secret.encode()).digest()).decode()
    return (f'<w:Security xmlns:w="{WSSE}" xmlns:u="{WSU}" s:mustUnderstand="1"><w:UsernameToken>'
            '<w:Username>admin</w:Username>'
            f'<w:Password Type="http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-username-token-profile-1.0#PasswordDigest">{digest}</w:Password>'
            f'<w:Nonce>{base64.b64encode(nonce).decode()}</w:Nonce><u:Created>{created}</u:Created>'
            '</w:UsernameToken></w:Security>')


def probe(types="", scopes="", action=DISC + "/Probe"):
    return (f'<s:Envelope xmlns:s="{SOAP}" xmlns:d="{DISC}" xmlns:a="{WSA}" xmlns:n="http://www.onvif.org/ver10/network/wsdl">'
            f'<s:Header><a:Action>{action}</a:Action><a:MessageID>urn:uuid:abc</a:MessageID></s:Header>'
            f'<s:Body><d:Probe>{types}{scopes}</d:Probe></s:Body></s:Envelope>')


def default_options(zoom=False):
    controls = [{"id": name, "ready": True, "writable": True, "value": 10,
                 "min": 0, "max": 100, "step": 1, "kind": "range"}
                for name in ["brightness", "contrast", "saturation", "sharpness"]]
    controls.extend([
        {"id": "zoom", "ready": zoom, "writable": zoom, "value": 150, "min": 100, "max": 400, "step": 10},
        {"id": "exposure_mode", "ready": True, "writable": True, "value": 2,
         "choices": [{"value": 1}, {"value": 2}]},
        {"id": "exposure", "ready": True, "writable": False, "blocked_by": "exposure_mode",
         "value": 100, "min": 1, "max": 4294967295, "step": 1},
        {"id": "autofocus", "ready": True, "writable": True, "value": 1,
         "choices": [{"value": 0}, {"value": 1}]},
        {"id": "white_balance_auto", "ready": True, "writable": True, "value": 1,
         "choices": [{"value": 0}, {"value": 1}]},
    ])
    return {"epoch": 7, "controls": controls, "video": {"selected": 0, "modes": [
        {"id": 0, "codec": "MJPEG", "width": 1280, "height": 720, "fps": 10},
        {"id": 1, "codec": "MJPEG", "width": 640, "height": 480, "fps": 30},
        {"id": 2, "codec": "H264", "width": 1920, "height": 1080, "fps": 30},
    ]}}


def encoder_set_xml(codec="JPEG", width=640, height=480, fps=30, persistence="true"):
    config = (f'<t:Configuration token="encoder0"><tt:Name>USB passthrough</tt:Name><tt:UseCount>1</tt:UseCount>'
              f'<tt:Encoding>{codec}</tt:Encoding><tt:Resolution><tt:Width>{width}</tt:Width><tt:Height>{height}</tt:Height></tt:Resolution>'
              f'<tt:Quality>0</tt:Quality><tt:RateControl><tt:FrameRateLimit>{fps}</tt:FrameRateLimit><tt:EncodingInterval>1</tt:EncodingInterval><tt:BitrateLimit>0</tt:BitrateLimit></tt:RateControl>'
              '<tt:Multicast><tt:Address><tt:Type>IPv4</tt:Type><tt:IPv4Address>0.0.0.0</tt:IPv4Address></tt:Address><tt:Port>0</tt:Port><tt:TTL>1</tt:TTL><tt:AutoStart>false</tt:AutoStart></tt:Multicast><tt:SessionTimeout>PT60S</tt:SessionTimeout></t:Configuration>'
              f'<t:ForcePersistence>{persistence}</t:ForcePersistence>')
    return envelope("SetVideoEncoderConfiguration", MED, config)


def imaging_set_xml(settings, persistence="false"):
    return envelope("SetImagingSettings", IMG, '<t:VideoSourceToken>video0</t:VideoSourceToken>'
                    f'<t:ImagingSettings>{settings}</t:ImagingSettings><t:ForcePersistence>{persistence}</t:ForcePersistence>')


class OnvifTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="kandao-onvif-test-")
        folder = Path(cls.temp.name)
        src = folder / "harness.c"
        src.write_text(STUBS + f'\n#include "{ROOT / "main/onvif.c"}"\n' + WRAPPERS)
        lib = folder / "onvif.so"
        cjson = ROOT / "managed_components/espressif__cjson/cJSON"
        cmd = [os.environ.get("CC", "cc"), "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-shared", "-fPIC", "-Wall", "-Wextra", "-Werror", "-O1", str(src), str(cjson / "cJSON.c"), "-I", str(cjson), "-o", str(lib)]
        brew = Path("/opt/homebrew/opt/openssl@3")
        if brew.is_dir():
            cmd.extend([f"-I{brew}/include", f"-L{brew}/lib", f"-Wl,-rpath,{brew}/lib"])
        cmd.append("-lcrypto")
        cmd.append("-lm")
        subprocess.run(cmd, check=True)
        cls.lib = ctypes.CDLL(str(lib))
        cls.lib.test_request.argtypes = [ctypes.c_char_p, ctypes.c_char_p] + [ctypes.c_int] * 4
        cls.lib.test_request.restype = ctypes.c_char_p
        cls.lib.test_probe.argtypes = [ctypes.c_char_p]
        cls.lib.test_clock.argtypes = [ctypes.c_int64, ctypes.c_int64]
        cls.lib.test_created_epoch.argtypes = [ctypes.c_char_p, ctypes.POINTER(ctypes.c_int64)]
        cls.lib.test_options.argtypes = [ctypes.c_char_p]
        cls.lib.test_last_parameter.restype = cls.lib.test_response.restype = ctypes.c_char_p
        cls.lib.test_parameter_value.restype = ctypes.c_int64
        cls.lib.test_pan.restype = cls.lib.test_tilt.restype = ctypes.c_float

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def setUp(self):
        self.lib.test_reset()
        self.set_options(default_options())

    def set_options(self, options):
        self.lib.test_options(json.dumps(options).encode())

    def request(self, xml, service="device", basic=1, connected=1, streaming=1, codec=1):
        return self.lib.test_request(xml.encode(), service.encode(), basic, connected, streaming, codec).decode()

    def assert_success(self, xml, **kw):
        out = self.request(xml, **kw)
        self.assertEqual(self.lib.test_status(), 200, out)
        return ET.fromstring(out)

    def assert_fault(self, xml, code=None, **kw):
        out = self.request(xml, **kw)
        self.assertEqual(self.lib.test_status(), 500, out)
        ET.fromstring(out)
        if code:
            self.assertIn(code, out)
        return out

    def test_device_actions(self):
        for method, args in [("GetDeviceInformation", ""), ("GetSystemDateAndTime", ""), ("GetScopes", ""), ("GetServices", "<t:IncludeCapability>true</t:IncludeCapability>"), ("GetCapabilities", ""), ("GetServiceCapabilities", "")]:
            with self.subTest(method=method):
                self.assert_success(envelope(method, args=args))
        self.assert_fault(envelope("GetServices", args="<t:IncludeCapability>maybe</t:IncludeCapability>"), "InvalidArgVal")
        info = self.request(envelope("GetDeviceInformation"))
        self.assertIn("0.2.0+native-test", info)
        self.assertIn("native-test-board", info)

    def test_basic_auth_and_time_bootstrap(self):
        self.request(envelope("GetDeviceInformation"), basic=0)
        self.assertEqual(self.lib.test_status(), 401)
        self.assert_success(envelope("GetSystemDateAndTime"), basic=0)

    def test_namespace_dispatch_and_structure(self):
        self.assert_success(envelope("GetDeviceInformation", prefix="other"))
        self.assert_fault(envelope("GetDeviceInformation", namespace="urn:evil"), "ActionNotSupported")
        self.assert_fault(envelope("GetDeviceInformation").replace("</s:Body>", '<t:Reboot/></s:Body>'), "InvalidArgVal")
        self.assert_fault(envelope("GetDeviceInformation").replace("</s:Body>", '</s:Body><s:Body/>'), "InvalidArgVal")
        self.assert_fault(envelope("GetDeviceInformation").replace('xmlns:t=', 'xmlns:t="urn:wrong" xmlns:t='), "InvalidArgVal")
        self.assert_fault('<!DOCTYPE x [<!ENTITY x SYSTEM "file:///etc/passwd">]>' + envelope("GetDeviceInformation"), "InvalidArgVal")
        self.assert_fault(envelope("GetDeviceInformation").replace('<t:GetDeviceInformation>', '<t:GetDeviceInformation xmlns:t="urn:evil">'), "ActionNotSupported")
        self.assert_fault(envelope("GetDeviceInformation").replace('</s:Envelope>', '</s:Envelope><x/>'), "InvalidArgVal")

    def test_media_dynamic_codec_and_availability(self):
        args = '<t:ProfileToken>profile0</t:ProfileToken>'
        root = self.assert_success(envelope("GetProfiles", MED), service="media")
        self.assertEqual(root.find('.//{' + TT + '}Encoding').text, "JPEG")
        root = self.assert_success(envelope("GetProfiles", MED), service="media", codec=2)
        self.assertEqual(root.find('.//{' + TT + '}Encoding').text, "H264")
        for method in ["GetProfiles", "GetVideoSources", "GetVideoEncoderConfigurations", "GetVideoSourceConfigurations", "GetVideoEncoderConfigurationOptions"]:
            self.assert_success(envelope(method, MED), service="media")
        self.assert_fault(envelope("GetSnapshotUri", MED, args), service="media", codec=2, code="ActionNotSupported")
        self.assert_fault(envelope("GetSnapshotUri", MED, args), service="media", streaming=0, code="Action")
        self.assert_success(envelope("GetVideoEncoderConfigurationOptions", MED), service="media", codec=2)
        options = default_options()
        options["video"]["modes"] = [options["video"]["modes"][-1]]
        self.set_options(options)
        self.assert_fault(envelope("GetVideoEncoderConfigurationOptions", MED), service="media", codec=2, code="ActionNotSupported")
        self.assert_fault(envelope("GetProfile", MED, args.replace("profile0", "other")), service="media", code="NoProfile")
        self.assertNotIn("trt:Profiles", self.request(envelope("GetProfiles", MED), service="media", connected=0))

    def test_stream_transport_and_snapshot(self):
        args = '<t:ProfileToken>profile0</t:ProfileToken><t:StreamSetup><tt:Stream>RTP-Unicast</tt:Stream><tt:Transport><tt:Protocol>RTSP</tt:Protocol></tt:Transport></t:StreamSetup>'
        out = ET.tostring(self.assert_success(envelope("GetStreamUri", MED, args), service="media")).decode()
        self.assertIn("rtsp://192.168.4.1:8554/live", out)
        self.assert_fault(envelope("GetStreamUri", MED, args.replace("RTSP</", "UDP</")), service="media", code="InvalidArgVal")
        self.assert_success(envelope("GetSnapshotUri", MED, '<t:ProfileToken>profile0</t:ProfileToken>'), service="media")

    def move_xml(self, x="0.5", y="-0.25", timeout="PT0.25S", extra="", token="profile0"):
        return envelope("ContinuousMove", PTZ, f'<t:ProfileToken>{token}</t:ProfileToken><t:Velocity><tt:PanTilt x="{x}" y="{y}"/>{extra}</t:Velocity><t:Timeout>{timeout}</t:Timeout>')

    def test_ptz_moves_stops_and_status(self):
        self.assert_success(self.move_xml(timeout="PT1S"), service="ptz")
        self.assertEqual(self.lib.test_moves(), 1)
        self.assertEqual(self.lib.test_duration(), 1000)
        self.assertAlmostEqual(self.lib.test_pan(), 0.5)
        self.assertAlmostEqual(self.lib.test_tilt(), -0.25)
        self.assert_success(self.move_xml(x="0", y="0"), service="ptz")
        self.assertEqual(self.lib.test_stops(), 1)
        self.assert_success(envelope("Stop", PTZ, '<t:ProfileToken>profile0</t:ProfileToken>'), service="ptz")
        out = self.request(envelope("GetStatus", PTZ, '<t:ProfileToken>profile0</t:ProfileToken>'), service="ptz")
        self.assertIn("UNKNOWN", out)
        self.assertNotIn("<tt:Position", out)
        for method, arg in [("GetConfigurations", ""), ("GetNodes", ""), ("GetConfigurationOptions", '<t:ConfigurationToken>ptz0</t:ConfigurationToken>')]:
            self.assert_success(envelope(method, PTZ, arg), service="ptz")

    def test_ptz_invalid_arguments_never_move(self):
        cases = [self.move_xml(x="nan"), self.move_xml(x="0x1"), self.move_xml(x="1.1"), self.move_xml(timeout="PT1.001S"), self.move_xml(timeout="PT0S"), self.move_xml(timeout="PT10S"), self.move_xml(timeout="PT0.0001S"), self.move_xml(extra='<tt:Zoom x="1"/>'), self.move_xml(token="bad"), self.move_xml().replace('<tt:PanTilt', '<tt:PanTilt x="0" z="0" a="0" a="1"/><tt:PanTilt'), self.move_xml().replace('x="0.5"', 'x="0.5" xmlns:z="urn:x" xmlns:q="urn:x" z:a="0" q:a="1"')]
        for xml in cases:
            with self.subTest(xml=xml):
                self.assert_fault(xml, service="ptz")
        self.assertEqual(self.lib.test_moves(), 0)
        self.assertEqual(self.lib.test_stops(), 0)
        for action in ["RelativeMove", "SetPreset", "GotoPreset", "GetPresets", "GotoHomePosition"]:
            self.assert_fault(envelope(action, PTZ), service="ptz", code="ActionNotSupported")

    def test_media_set_exact_discovered_mode_and_confirmation(self):
        self.assert_success(encoder_set_xml(), service="media")
        self.assertEqual(self.lib.test_video_writes(), 1)
        self.assertEqual(self.lib.test_selected_mode(), 1)
        self.assert_success(encoder_set_xml(codec="H264", width=1920, height=1080), service="media")
        self.assertEqual(self.lib.test_selected_mode(), 2)
        for duration in ["PT1M", "PT0H1M0S", "P0DT0H1M0.0S"]:
            self.assert_success(encoder_set_xml().replace("PT60S", duration), service="media")
        self.lib.test_confirmation_error(263)
        self.assert_fault(encoder_set_xml(), service="media", code="Action")
        self.assertEqual(self.lib.test_async_balance(), 0)

    def test_media_invalid_requests_do_not_write(self):
        valid = encoder_set_xml()
        cases = [encoder_set_xml(fps=20), encoder_set_xml(codec="MPEG4"), encoder_set_xml(width=1920),
                 valid.replace("<tt:Quality>0", "<tt:Quality>1"), valid.replace("<tt:BitrateLimit>0", "<tt:BitrateLimit>1000"),
                 valid.replace('token="encoder0"', 'token="bad"'), encoder_set_xml(persistence="maybe"),
                 valid.replace("<tt:Width>640</tt:Width>", "<tt:Width>640</tt:Width><tt:Width>640</tt:Width>"),
                 valid.replace("</t:Configuration>", "<tt:H264><tt:GovLength>30</tt:GovLength><tt:H264Profile>Main</tt:H264Profile></tt:H264></t:Configuration>")]
        cases.extend(valid.replace("PT60S", value) for value in ["PT1M1S", "P1M", "PT60M", "PT-60S", "P0.1D", "PT1M0H"])
        for xml in cases:
            with self.subTest(xml=xml):
                self.assert_fault(xml, service="media")
        self.assertEqual(self.lib.test_video_writes(), 0)

    def test_imaging_capabilities_and_confirmed_int64(self):
        args = '<t:VideoSourceToken>video0</t:VideoSourceToken>'
        out = self.assert_success(envelope("GetOptions", IMG, args), service="imaging")
        self.assertEqual(out.find('.//{' + TT + '}ExposureTime/{' + TT + '}Max').text, "429496729500")
        self.assert_success(envelope("GetImagingSettings", IMG, args), service="imaging")
        self.assert_success(imaging_set_xml('<tt:Exposure><tt:Mode>MANUAL</tt:Mode><tt:ExposureTime>429496729500</tt:ExposureTime></tt:Exposure>'), service="imaging")
        self.assertEqual(self.lib.test_parameter_writes(), 2)
        self.assertEqual(self.lib.test_last_parameter(), b"exposure")
        self.assertEqual(self.lib.test_parameter_value(), 4294967295)
        out = self.assert_success(envelope("GetImagingSettings", IMG, args), service="imaging")
        self.assertEqual(out.find('.//{' + TT + '}ExposureTime').text, "429496729500")
        self.assert_success(imaging_set_xml('<tt:Brightness>20</tt:Brightness><tt:Focus><tt:AutoFocusMode>MANUAL</tt:AutoFocusMode></tt:Focus><tt:WhiteBalance><tt:Mode>MANUAL</tt:Mode></tt:WhiteBalance>'), service="imaging")

    def test_imaging_preflight_rejects_before_any_write(self):
        cases = [imaging_set_xml('<tt:Brightness>20</tt:Brightness>', persistence="true"),
                 imaging_set_xml('<tt:Brightness>101</tt:Brightness>'), imaging_set_xml('<tt:Brightness>20.5</tt:Brightness>'),
                 imaging_set_xml('<tt:Brightness>20</tt:Brightness><tt:Hue>2</tt:Hue>'),
                 imaging_set_xml('<tt:Brightness>20</tt:Brightness><tt:WhiteBalance><tt:Mode>MANUAL</tt:Mode><tt:CrGain>3</tt:CrGain></tt:WhiteBalance>'),
                 imaging_set_xml('<tt:Exposure><tt:Mode>AUTO</tt:Mode><tt:ExposureTime>10000</tt:ExposureTime></tt:Exposure>'),
                 imaging_set_xml('<tt:Exposure><tt:Mode>MANUAL</tt:Mode><tt:ExposureTime>101</tt:ExposureTime></tt:Exposure>'),
                 imaging_set_xml('<tt:Focus><tt:AutoFocusMode>MANUAL</tt:AutoFocusMode></tt:Focus><tt:Brightness>999</tt:Brightness>'),
                 imaging_set_xml('<tt:Brightness>1</tt:Brightness><tt:Brightness>2</tt:Brightness>')]
        for xml in cases:
            with self.subTest(xml=xml):
                self.assert_fault(xml, service="imaging")
        self.assertEqual(self.lib.test_parameter_writes(), 0)
        self.lib.test_confirmation_error(263)
        self.assert_fault(imaging_set_xml('<tt:Brightness>20</tt:Brightness>'), service="imaging", code="Action")
        self.assertEqual(self.lib.test_parameter_writes(), 1)

    def test_imaging_unsupported_capabilities_are_not_invented(self):
        options = default_options()
        for row in options["controls"]:
            row["ready"] = False
        self.set_options(options)
        args = '<t:VideoSourceToken>video0</t:VideoSourceToken>'
        for method in ["GetOptions", "GetImagingSettings"]:
            out = self.request(envelope(method, IMG, args), service="imaging")
            self.assertEqual(self.lib.test_status(), 200, out)
            self.assertNotIn("<tt:Brightness>", out)
            self.assertNotIn("<tt:Focus>", out)
            self.assertNotIn("<tt:Exposure>", out)
        self.assert_fault(imaging_set_xml('<tt:Brightness>20</tt:Brightness>'), service="imaging", code="ActionNotSupported")
        self.assertEqual(self.lib.test_parameter_writes(), 0)

    def test_zoom_only_absolute_and_real_readback(self):
        self.set_options(default_options(zoom=True))
        args = '<t:ProfileToken>profile0</t:ProfileToken><t:Position><tt:Zoom x="0.5"/></t:Position>'
        self.assert_success(envelope("AbsoluteMove", PTZ, args), service="ptz")
        self.assertEqual(self.lib.test_last_parameter(), b"zoom")
        self.assertEqual(self.lib.test_parameter_value(), 250)
        out = self.assert_success(envelope("GetStatus", PTZ, '<t:ProfileToken>profile0</t:ProfileToken>'), service="ptz")
        self.assertEqual(out.find('.//{' + TT + '}Position/{' + TT + '}Zoom').attrib["x"], "0.5")
        for bad in [args.replace('x="0.5"', 'x="-0.1"'), args.replace('</t:Position>', '<tt:PanTilt x="0" y="0"/></t:Position>'), args + '<t:Speed><tt:Zoom x="1"/></t:Speed>']:
            self.assert_fault(envelope("AbsoluteMove", PTZ, bad), service="ptz")
        self.assertEqual(self.lib.test_parameter_writes(), 1)

    def test_async_write_does_not_block_stop_and_is_bounded(self):
        self.lib.test_defer_worker(1)
        self.assertEqual(self.request(encoder_set_xml(), service="media"), "")
        self.assertEqual(self.lib.test_worker_active(), 1)
        self.assertEqual(self.lib.test_video_writes(), 0)
        self.assert_fault(imaging_set_xml('<tt:Brightness>20</tt:Brightness>'), service="imaging", code="Action")
        self.assert_success(envelope("Stop", PTZ, '<t:ProfileToken>profile0</t:ProfileToken>'), service="ptz")
        self.assertEqual(self.lib.test_stops(), 1)
        self.lib.test_run_worker()
        self.assertEqual(self.lib.test_status(), 200, self.lib.test_response())
        self.assertEqual(self.lib.test_video_writes(), 1)
        self.assertEqual(self.lib.test_worker_active(), 0)
        self.assertEqual(self.lib.test_async_balance(), 0)

    def test_async_allocation_failure_cleans_worker(self):
        for creation, beginning in [(1, 0), (0, 1)]:
            self.lib.test_worker_failure(creation, beginning)
            self.assert_fault(encoder_set_xml(), service="media", code="Action")
            self.assertEqual(self.lib.test_async_balance(), 0)
            self.assertEqual(self.lib.test_worker_active(), 0)
        self.assertEqual(self.lib.test_video_writes(), 0)

    def test_all_four_routes_are_required_for_readiness(self):
        self.assertEqual(self.lib.test_register(0), 1)
        for n in range(1, 5):
            self.assertEqual(self.lib.test_register(n), 0)

    def test_device_management_maps_true_backend_and_errors(self):
        self.assert_success(envelope("SetHostname", args='<t:Name>Camera-New</t:Name>'))
        self.assertIn("Camera-New", self.request(envelope("GetHostname")))
        self.assert_success(envelope("SetNTP", args='<t:FromDHCP>false</t:FromDHCP><t:NTPManual><tt:Type>DNS</tt:Type><tt:DNSname>time.example.org</tt:DNSname></t:NTPManual>'))
        self.assertIn("time.example.org", self.request(envelope("GetNTP")))
        self.assert_fault(envelope("SetNTP", args='<t:FromDHCP>true</t:FromDHCP>'), code="ActionNotSupported")
        self.assert_success(envelope("SetSystemDateAndTime", args='<t:DateTimeType>NTP</t:DateTimeType><t:DaylightSavings>false</t:DaylightSavings><t:TimeZone><tt:TZ>UTC0</tt:TZ></t:TimeZone>'))
        self.assertIn("<tt:DateTimeType>NTP", self.request(envelope("GetSystemDateAndTime")))
        self.assert_fault(envelope("SetSystemDateAndTime", args='<t:DateTimeType>NTP</t:DateTimeType><t:DaylightSavings>true</t:DaylightSavings>'), code="ActionNotSupported")
        self.assertIn("Reboot scheduled", self.request(envelope("SystemReboot")))
        self.lib.test_device_error(263)
        self.assert_fault(envelope("SetHostname", args='<t:Name>Camera-Other</t:Name>'), code="Action")

    def test_ptz_usb_failure_is_fault(self):
        self.lib.test_usb_error(259)
        self.assert_fault(self.move_xml(), service="ptz", code="Action")

    def test_wsse_digest_and_replay(self):
        xml = envelope("GetDeviceInformation", header=wsse())
        self.assert_success(xml, basic=0)
        self.request(xml, basic=0)
        self.assertEqual(self.lib.test_status(), 401)
        fresh = envelope("GetDeviceInformation", header=wsse(nonce=b"fedcba9876543210"))
        self.assert_success(fresh, basic=0)

    def test_wsse_bad_digest_clock_and_namespace(self):
        for header in [wsse(secret="wrong"), wsse(created="2026-12-04T13:54:59Z"), wsse(created="2026-12-04T14:05:01Z"), wsse(created="2026-02-30T14:00:00Z"), wsse(nonce=b"short"), wsse().replace(WSSE, "urn:forged"), wsse().replace("#PasswordDigest", "#PasswordText")]:
            self.request(envelope("GetDeviceInformation", header=header), basic=0)
            self.assertEqual(self.lib.test_status(), 401, header)
        self.assert_success(envelope("GetDeviceInformation", header=wsse()), basic=0)

    def test_created_timezone_parser(self):
        equivalent = [
            "2026-12-04T14:00:00Z", "2026-12-04T14:00:00+00:00",
            "2026-12-04T14:00:00-00:00", "2026-12-04T22:00:00+08:00",
            "2026-12-04T09:00:00-05:00", "2026-12-04T19:45:00+05:45",
            "2026-12-04T10:30:00-03:30", "2026-12-05T04:00:00+14:00",
            "2026-12-04T00:00:00-14:00", "2026-12-04T14:00:00.123456+00:00",
        ]
        epoch = ctypes.c_int64()
        for created in equivalent:
            with self.subTest(created=created):
                self.assertEqual(self.lib.test_created_epoch(created.encode(), ctypes.byref(epoch)), 1)
                self.assertEqual(epoch.value, 1796392800)
        # The offset conversion also crosses year/leap-day boundaries correctly.
        for created, expected in [("2027-01-01T01:00:00+01:00", 1798761600),
                                  ("2024-03-01T00:00:00+01:00", 1709247600)]:
            with self.subTest(created=created):
                self.assertEqual(self.lib.test_created_epoch(created.encode(), ctypes.byref(epoch)), 1)
                self.assertEqual(epoch.value, expected)

    def test_wsse_timezone_digest_freshness_and_replay(self):
        valid = ["2026-12-04T14:00:00+00:00", "2026-12-04T22:00:00+08:00",
                 "2026-12-04T09:00:00-05:00", "2026-12-05T04:00:00+14:00",
                 "2026-12-04T00:00:00-14:00", "2026-12-04T14:00:00.123456+00:00",
                 "2026-12-04T21:55:00+08:00", "2026-12-04T22:05:00+08:00"]
        for created in valid:
            with self.subTest(created=created):
                self.lib.test_reset()
                self.assert_success(envelope("GetDeviceInformation", header=wsse(created=created)), basic=0)
                # Changing the textual timezone and recomputing a valid digest
                # cannot reuse an already accepted nonce.
                self.request(envelope("GetDeviceInformation", header=wsse()), basic=0)
                self.assertEqual(self.lib.test_status(), 401)
        for created in ["2026-12-04T21:54:59+08:00", "2026-12-04T22:05:01+08:00",
                        "2026-12-04T14:00:00+08:00", "2026-12-04T14:00:00-08:00"]:
            with self.subTest(created=created):
                self.lib.test_reset()
                self.request(envelope("GetDeviceInformation", header=wsse(created=created)), basic=0)
                self.assertEqual(self.lib.test_status(), 401)
        self.lib.test_reset()
        # Equivalent epochs must not make different Created text interchangeable
        # inside PasswordDigest. A rejected digest must not consume the nonce.
        header = wsse(created="2026-12-04T14:00:00+00:00")
        self.request(envelope("GetDeviceInformation", header=header.replace("14:00:00+00:00", "14:00:00Z")), basic=0)
        self.assertEqual(self.lib.test_status(), 401)
        self.assert_success(envelope("GetDeviceInformation", header=header), basic=0)

    def test_created_invalid_timezone_boundaries(self):
        invalid = ["2026-12-04T14:00:00+14:01", "2026-12-04T14:00:00-14:01",
                   "2026-12-04T14:00:00+15:00", "2026-12-04T14:00:00-15:00",
                   "2026-12-04T14:00:00+00:60", "2026-12-04T14:00:00+0:00",
                   "2026-12-04T14:00:00+0000", "2026-12-04T14:00:00+00:00Z",
                   "2026-12-04T14:00:00+aa:00", "2026-12-04T14:00:00+00:0a",
                   "2026-12-04T14:00:00", "2026-12-04T14:00:00.+00:00",
                   "2026-12-04T14:00:00.1234567+00:00"]
        epoch = ctypes.c_int64()
        # Parsing must reject bad offsets even before the system has a trusted
        # clock, when freshness checks are deliberately disabled.
        self.lib.test_clock(0, 0)
        for created in invalid:
            with self.subTest(created=created):
                self.assertEqual(self.lib.test_created_epoch(created.encode(), ctypes.byref(epoch)), 0)
                self.request(envelope("GetDeviceInformation", header=wsse(created=created)), basic=0)
                self.assertEqual(self.lib.test_status(), 401)

    def test_wsse_nonce_window_lifecycle(self):
        self.lib.test_clock(0, 0)
        xml = envelope("GetDeviceInformation", header=wsse(created="1970-01-01T00:00:00Z"))
        self.assert_success(xml, basic=0)
        self.lib.test_clock(599, 599_000_000)
        self.request(xml, basic=0)
        self.assertEqual(self.lib.test_status(), 401)
        self.lib.test_clock(900, 900_000_000)
        self.assert_success(xml, basic=0)

    def test_discovery_namespace_filters(self):
        for xml in [probe(), probe('<d:Types>n:NetworkVideoTransmitter</d:Types>'), probe(scopes='<d:Scopes>onvif://www.onvif.org/type/ptz</d:Scopes>')]:
            self.assertEqual(self.lib.test_probe(xml.encode()), 1)
        for xml in [probe('<d:Types>n:Wrong</d:Types>'), probe('<d:Types xmlns:n="urn:evil">n:NetworkVideoTransmitter</d:Types>'), probe(scopes='<d:Scopes>onvif://www.onvif.org/name/Unknown</d:Scopes>'), probe(action="urn:evil"), probe().replace("</s:Body>", "<d:Probe/></s:Body>"), probe(scopes='<d:Scopes MatchBy="urn:unsupported"/>')]:
            self.assertEqual(self.lib.test_probe(xml.encode()), 0, xml)

    def test_bounded_random_xml_never_moves(self):
        random.seed(305)
        valid = self.move_xml()
        for _ in range(400):
            point = random.randrange(len(valid))
            mutated = valid[:point] + random.choice(['<', '>', '&bogus;', '\x00', '"', '/', '<!DOCTYPE x>']) + valid[point + 1:]
            self.request(mutated, service="device")
        self.assertEqual(self.lib.test_moves(), 0)


if __name__ == "__main__":
    unittest.main(verbosity=2)
