#ifndef VEIL_NATIVE_SCALING_H
#define VEIL_NATIVE_SCALING_H

enum {
    OA_UPSCALE_NONE = 0,
    OA_UPSCALE_SGSR = 1,
    OA_UPSCALE_FSR1 = 2,
    OA_UPSCALE_SGSR2 = 3,
    OA_UPSCALE_NPU = 4,
};

__attribute__((visibility("hidden"))) void veil_display_resolutions(const int *sizes, int count, int width, int height);

__attribute__((visibility("hidden"))) int veil_dynamic_resolution_enabled(void);
__attribute__((visibility("hidden"))) int veil_resolution_heat_response_enabled(void);
__attribute__((visibility("hidden"))) int veil_cpu_performance_hints_enabled(void);
__attribute__((visibility("hidden"))) int veil_native_scaling_percent(const char *root);
__attribute__((visibility("hidden"))) int veil_upscaler_mode(const char *root);
__attribute__((visibility("hidden"))) int veil_upscaler_set_mode(int mode);
__attribute__((visibility("hidden"))) int veil_3d_scale_level(const char *root);
__attribute__((visibility("hidden"))) int veil_3d_scale_set_level(int level);
__attribute__((visibility("hidden"))) int veil_render_resolution(const char *root, int window_width, int window_height, int *width, int *height);
__attribute__((visibility("hidden"))) int veil_native_scaling_read(const char *section, const char *key, char *value);
__attribute__((visibility("hidden"))) int veil_native_scaling_write(const char *section, const char *key, const char *value);

#endif
