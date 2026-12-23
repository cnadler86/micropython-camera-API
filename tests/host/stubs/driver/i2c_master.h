#pragma once
#define ESP_IDF_VERSION_VAL(major, minor, patch) ((major << 16) | (minor << 8) | (patch))
#define ESP_IDF_VERSION ESP_IDF_VERSION_VAL(5, 5, 4)
#define GPIO_IS_VALID_GPIO(pin) ((pin) >= 0 && (pin) <= 48)
typedef int gpio_num_t;
typedef void *i2c_master_bus_handle_t;
typedef void *i2c_master_dev_handle_t;
