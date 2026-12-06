#!/usr/bin/env python3
"""Exercise the production USB port selector without touching a USB device."""
from pathlib import Path
import os, subprocess, tempfile

ROOT=Path(__file__).resolve().parents[1]
SHIM=r'''
#pragma once
#include <assert.h>
#include <stdbool.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL 1
#define ESP_INTR_FLAG_LOWMED 3
#define GPIO_NUM_24 24
#define GPIO_NUM_25 25
#define GPIO_DRIVE_CAP_3 3
typedef struct {bool skip_phy_setup; int intr_flags; unsigned peripheral_map;} usb_host_config_t;
typedef struct {int unused;} usb_wrap_dev_t;
extern usb_wrap_dev_t USB_WRAP;
esp_err_t gpio_set_drive_capability(int,int);
void usb_wrap_ll_phy_select(usb_wrap_dev_t*,unsigned);
esp_err_t usb_host_install(const usb_host_config_t*);
'''
MAIN=r'''
#include "usb_host_port.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
usb_wrap_dev_t USB_WRAP;
static unsigned n;static char events[8];static int fail;
esp_err_t gpio_set_drive_capability(int pin,int drive){assert(drive==3);assert(pin==24||pin==25);events[n++]=pin==24?'x':'y';return (fail==1&&pin==24)||(fail==2&&pin==25)?ESP_FAIL:ESP_OK;}
void usb_wrap_ll_phy_select(usb_wrap_dev_t *hw,unsigned phy){assert(hw==&USB_WRAP&&phy<2);events[n++]=phy?'B':'A';}
esp_err_t usb_host_install(const usb_host_config_t *cfg){
 assert(!cfg->skip_phy_setup&&cfg->intr_flags==ESP_INTR_FLAG_LOWMED);
#if CONFIG_KANDAO_P4_USBC_FS
 assert(cfg->peripheral_map==2);
#else
 assert(cfg->peripheral_map==0);
#endif
 events[n++]='H';return fail==3?ESP_FAIL:ESP_OK;
}
int main(int argc,char **argv){assert(argc==2);fail=atoi(argv[1]);esp_err_t e=kandao_usb_host_install();
#if CONFIG_KANDAO_P4_USBC_FS
 const char *expected[]={"xyAH","x","xy","xyAHB"};assert(fail>=0&&fail<=3);assert(!strcmp(events,expected[fail]));assert(e==(fail?ESP_FAIL:ESP_OK));assert(!strcmp(kandao_usb_host_port(),"p4-usbc-fs-gpio24-25"));
#elif CONFIG_IDF_TARGET_ESP32P4
 assert(!strcmp(events,"H")&&e==ESP_OK);assert(!strcmp(kandao_usb_host_port(),"p4-hs-dedicated"));
#else
 assert(!strcmp(events,"H")&&e==ESP_OK);assert(!strcmp(kandao_usb_host_port(),"s3-fs-gpio19-20"));
#endif
 puts("USB host selection/order/failure cleanup passed");
}
'''
with tempfile.TemporaryDirectory(prefix='focus-usb-port-') as directory:
    tmp=Path(directory);(tmp/'shim.h').write_text(SHIM);(tmp/'main.c').write_text(MAIN)
    for name in ['sdkconfig.h','esp_intr_alloc.h','usb/usb_host.h','driver/gpio.h','hal/usb_wrap_ll.h','soc/usb_wrap_struct.h']:
        p=tmp/name;p.parent.mkdir(parents=True,exist_ok=True);p.write_text('#include "shim.h"\n')
    base=[os.environ.get('CC','cc'),'-std=gnu11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-g','-I',str(tmp),'-I',str(ROOT/'main')]
    fs=['-DCONFIG_KANDAO_P4_USBC_FS=1','-DCONFIG_IDF_TARGET_ESP32P4=1','-DCONFIG_ESP_CONSOLE_UART_DEFAULT=1','-DCONFIG_ESP_CONSOLE_SECONDARY_NONE=1']
    for mode,flags,cases in [('usbc',fs,range(4)),('hs',['-DCONFIG_IDF_TARGET_ESP32P4=1'],[0]),('s3',['-DCONFIG_IDF_TARGET_ESP32S3=1'],[0])]:
        binary=tmp/mode;command=base+flags+[str(tmp/'main.c'),'-o',str(binary)]
        subprocess.run(command,check=True)
        for case in cases:subprocess.run([str(binary),str(case)],check=True)
    for flag in ['-DCONFIG_IDF_TARGET_ESP32P4=1','-DCONFIG_ESP_CONSOLE_UART_DEFAULT=1','-DCONFIG_ESP_CONSOLE_SECONDARY_NONE=1']:
        command=base+[x for x in fs if x!=flag]+[str(tmp/'main.c'),'-o',str(tmp/'bad')]
        r=subprocess.run(command,capture_output=True,text=True)
        assert r.returncode and 'requires ESP32-P4 and UART-only console' in r.stderr
    print('Wrong chip/USB console/secondary console configurations rejected')
