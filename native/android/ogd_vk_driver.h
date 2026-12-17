#ifndef OGD_VK_DRIVER_H
#define OGD_VK_DRIVER_H

#ifdef __cplusplus
extern "C" {
#endif

void *ogd_open_vulkan_library(void);
const char *ogd_vk_driver_label(void);
const char *ogd_vk_driver_status(void);
void ogd_vk_driver_set_reported(const char *driver_name, const char *driver_info);
const char *ogd_vk_driver_reported(void);

#ifdef __cplusplus
}
#endif

#endif
