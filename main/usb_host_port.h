#pragma once
#include "sdkconfig.h"
#include "esp_intr_alloc.h"
#include "usb/usb_host.h"

#if CONFIG_KANDAO_P4_USBC_FS
#if !CONFIG_IDF_TARGET_ESP32P4 || !CONFIG_ESP_CONSOLE_UART_DEFAULT || !CONFIG_ESP_CONSOLE_SECONDARY_NONE
#error "P4 USB-C Host requires ESP32-P4 and UART-only console"
#endif
#include "driver/gpio.h"
#include "hal/usb_wrap_ll.h"
#include "soc/usb_wrap_struct.h"
#endif

static inline const char *kandao_usb_host_port(void)
{
#if CONFIG_KANDAO_P4_USBC_FS
    return "p4-usbc-fs-gpio24-25";
#elif CONFIG_IDF_TARGET_ESP32P4
    return "p4-hs-dedicated";
#elif CONFIG_IDF_TARGET_ESP32S3
    return "s3-fs-gpio19-20";
#else
    return "otg-default";
#endif
}

static inline esp_err_t kandao_usb_host_install(void)
{
    usb_host_config_t cfg={.skip_phy_setup=false,.intr_flags=ESP_INTR_FLAG_LOWMED};
#if CONFIG_KANDAO_P4_USBC_FS
    // IDF6.1 P4 controller0=HS/UTMI; controller1=FS/internal PHY.
    cfg.peripheral_map=1U<<1;
    esp_err_t e=gpio_set_drive_capability(GPIO_NUM_24,GPIO_DRIVE_CAP_3);
    if(e!=ESP_OK)return e;
    e=gpio_set_drive_capability(GPIO_NUM_25,GPIO_DRIVE_CAP_3);
    if(e!=ESP_OK)return e;
    // Volatile software routing: OTG->PHY0(24/25), Serial/JTAG->PHY1(26/27).
    // This does not program eFuse. UART37/38 remains available for logs.
    usb_wrap_ll_phy_select(&USB_WRAP,0);
    e=usb_host_install(&cfg);
    if(e!=ESP_OK)usb_wrap_ll_phy_select(&USB_WRAP,1);
    return e;
#else
    return usb_host_install(&cfg);
#endif
}
