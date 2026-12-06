#!/usr/bin/env python3
"""Exercise the production Stamp-S3Bat probe and its cleanup without hardware."""
from pathlib import Path
import os,subprocess,tempfile
ROOT=Path(__file__).resolve().parents[1]
SHIM=r'''
#pragma once
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL 1
#define ESP_ERR_INVALID_RESPONSE 2
#define I2C_NUM_0 0
#define GPIO_NUM_48 48
#define GPIO_NUM_47 47
#define I2C_CLK_SRC_DEFAULT 0
#define I2C_ADDR_BIT_LEN_7 7
#define ESP_LOGI(tag,...) ((void)(tag))
typedef void *i2c_master_bus_handle_t;
typedef void *i2c_master_dev_handle_t;
typedef struct {int i2c_port,sda_io_num,scl_io_num,clk_source,glitch_ignore_cnt;struct {bool enable_internal_pullup;}flags;} i2c_master_bus_config_t;
typedef struct {int dev_addr_length,device_address,scl_speed_hz;} i2c_device_config_t;
esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t*,i2c_master_bus_handle_t*);
esp_err_t i2c_master_probe(i2c_master_bus_handle_t,unsigned,int);
esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t,const i2c_device_config_t*,i2c_master_dev_handle_t*);
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t,const void*,size_t,void*,size_t,int);
esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t);
esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t);
'''
HARNESS=r'''
#include "shim.h"
#include "stamp_s3bat.h"
#include <stdio.h>
#include <stdlib.h>
static int scenario,created,probed,added,read_count,removed,deleted;
esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *c,i2c_master_bus_handle_t *out){
 assert(c->i2c_port==0&&c->sda_io_num==48&&c->scl_io_num==47&&c->flags.enable_internal_pullup);
 created++;if(scenario==1)return ESP_FAIL;*out=(void*)1;return ESP_OK;
}
esp_err_t i2c_master_probe(i2c_master_bus_handle_t b,unsigned addr,int timeout){assert(b==(void*)1&&addr==0x6e&&timeout==100);probed++;return scenario==2?ESP_FAIL:ESP_OK;}
esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t b,const i2c_device_config_t *c,i2c_master_dev_handle_t *out){
 assert(b==(void*)1&&c->device_address==0x6e&&c->scl_speed_hz==100000&&c->dev_addr_length==7);
 added++;if(scenario==3)return ESP_FAIL;*out=(void*)2;return ESP_OK;
}
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t d,const void *tx,size_t n,void *rx,size_t len,int timeout){
 // Reject a data write or out-of-range read: only register pointer0 plus7read bytes.
 assert(d==(void*)2&&n==1&&*(const uint8_t*)tx==0&&len==7&&timeout==100);read_count++;
 if(scenario==4)return ESP_FAIL;
 const uint8_t values[]={0x50,0x20,5,6,4,0,0x17};for(size_t i=0;i<len;i++)((uint8_t*)rx)[i]=values[i];
 if(scenario==5)((uint8_t*)rx)[1]=0xff;return ESP_OK;
}
esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t d){assert(d==(void*)2);removed++;return scenario==6?ESP_FAIL:ESP_OK;}
esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t b){assert(b==(void*)1);deleted++;return scenario==7?ESP_FAIL:ESP_OK;}
int main(int argc,char **argv){assert(argc==2);scenario=atoi(argv[1]);esp_err_t result=stamp_s3bat_init();
 assert(result==(scenario==0?ESP_OK:scenario==5?ESP_ERR_INVALID_RESPONSE:ESP_FAIL));
 assert(created==1&&probed==(scenario==1?0:1));
 assert(added==((scenario==1||scenario==2)?0:1));
 assert(read_count==((scenario>=1&&scenario<=3)?0:1));
 assert(removed==((scenario>=1&&scenario<=3)?0:1));
 assert(deleted==(scenario==1?0:1));
 printf("Stamp-S3Bat case%d passed (read-only, bounded, resources released)\n",scenario);
}
'''
with tempfile.TemporaryDirectory(prefix='focus-stamp-s3bat-') as directory:
 temp=Path(directory);(temp/'shim.h').write_text(SHIM)
 for name in ['esp_err.h','esp_log.h','driver/i2c_master.h']:
  p=temp/name;p.parent.mkdir(parents=True,exist_ok=True);p.write_text('#include "shim.h"\n')
 (temp/'sdkconfig.h').write_text('#define CONFIG_IDF_TARGET_ESP32S3 1\n#define CONFIG_KANDAO_BOARD_STAMP_S3BAT 1\n')
 (temp/'main.c').write_text(HARNESS)
 command=[os.environ.get('CC','cc'),'-std=gnu11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-g','-I',str(temp),'-I',str(ROOT/'main'),str(ROOT/'main/stamp_s3bat.c'),str(temp/'main.c'),'-o',str(temp/'test')]
 subprocess.run(command,check=True)
 for case in range(8):subprocess.run([str(temp/'test'),str(case)],check=True)
 (temp/'sdkconfig.h').write_text('#define CONFIG_IDF_TARGET_ESP32P4 1\n#define CONFIG_KANDAO_BOARD_STAMP_S3BAT 1\n')
 wrong=subprocess.run(command,capture_output=True,text=True);assert wrong.returncode and 'only be enabled' in wrong.stderr
 print('Wrong-target compile rejected; no PMIC probe is compiled on P4/S31/genericS3.')
