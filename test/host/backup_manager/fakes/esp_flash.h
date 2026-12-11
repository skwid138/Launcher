#pragma once
#include "esp_partition.h"
esp_err_t esp_flash_read(void *chip, void *buf, uint32_t addr, uint32_t len);
esp_err_t esp_flash_write(void *chip, const void *buf, uint32_t addr, uint32_t len);
esp_err_t esp_flash_erase_region(void *chip, uint32_t addr, uint32_t len);
