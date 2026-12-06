// Primary references: M5Stack S015 schematic and M5PM1 datasheet, regs0x00..06.
// Board-to-camera 5V output is unverified; Focus uses an external5V/1A supply.
#include "sdkconfig.h"
#include "stamp_s3bat.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include <stdint.h>

#if !defined(CONFIG_IDF_TARGET_ESP32S3) || !defined(CONFIG_KANDAO_BOARD_STAMP_S3BAT)
#error "Stamp-S3Bat board code must only be enabled for its ESP32-S3 preset"
#endif
static const char *TAG="stamp_s3bat";

esp_err_t stamp_s3bat_init(void)
{
    i2c_master_bus_handle_t bus=NULL;
    i2c_master_dev_handle_t dev=NULL;
    const i2c_master_bus_config_t bus_config={
        .i2c_port=I2C_NUM_0,.sda_io_num=GPIO_NUM_48,.scl_io_num=GPIO_NUM_47,
        .clk_source=I2C_CLK_SRC_DEFAULT,.glitch_ignore_cnt=7,
        .flags.enable_internal_pullup=true,
    };
    esp_err_t result=i2c_new_master_bus(&bus_config,&bus);
    if(result!=ESP_OK)return result;
    result=i2c_master_probe(bus,0x6e,100);
    if(result==ESP_OK) {
        const i2c_device_config_t config={.dev_addr_length=I2C_ADDR_BIT_LEN_7,.device_address=0x6e,.scl_speed_hz=100000};
        result=i2c_master_bus_add_device(bus,&config,&dev);
    }
    if(result==ESP_OK) {
        // One register-address byte, then a seven-byte READ; no register writes.
        const uint8_t start=0;
        uint8_t identity[7]={0};
        result=i2c_master_transmit_receive(dev,&start,1,identity,sizeof(identity),100);
        if(result==ESP_OK) {
            if(identity[0]!=0x50 || identity[1]!=0x20)result=ESP_ERR_INVALID_RESPONSE;
            else ESP_LOGI(TAG,"M5PM1 HW%u SW%u boot power-source=0x%02x config=0x%02x; external USB power",
                          identity[2],identity[3],identity[4],identity[6]);
        }
    }
    if(dev) {
        esp_err_t cleanup=i2c_master_bus_rm_device(dev);
        if(result==ESP_OK)result=cleanup;
    }
    esp_err_t cleanup=i2c_del_master_bus(bus);
    if(result==ESP_OK)result=cleanup;
    return result;
}
