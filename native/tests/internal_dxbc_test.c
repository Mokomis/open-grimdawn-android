/* Translate all 6 Grim Dawn internal SM5 DXBC shaders through oa_dxbc_translate and emit .spv files. */
#include "oa_dxbc.h"
#include "ogd_internal_dxbc.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct {
    const char *name;
    const uint8_t *data;
    size_t size;
    int expect_pixel;
    int expect_depth;
} ShaderCase;

int main(int argc, char **argv)
{
    const char *out_dir = argc > 1 ? argv[1] : "build/android/internal-spv";
    const ShaderCase cases[] = {
        {"SimpleVertexShader",   k_dxbc_SimpleVertexShader,   sizeof(k_dxbc_SimpleVertexShader),   0, 0},
        {"SimplePixelShader",    k_dxbc_SimplePixelShader,    sizeof(k_dxbc_SimplePixelShader),    1, 0},
        {"InternalVertexShader", k_dxbc_InternalVertexShader, sizeof(k_dxbc_InternalVertexShader), 0, 0},
        {"TexturedPixelShader",  k_dxbc_TexturedPixelShader,  sizeof(k_dxbc_TexturedPixelShader),  1, 0},
        {"ColoredPixelShader",   k_dxbc_ColoredPixelShader,   sizeof(k_dxbc_ColoredPixelShader),   1, 0},
        {"DSResolvePixelShader", k_dxbc_DSResolvePixelShader, sizeof(k_dxbc_DSResolvePixelShader), 1, 1},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        oa_shader_info info;
        uint32_t *spirv = NULL;
        size_t words = 0;
        char err[256] = {0};
        if (!oa_dxbc_translate(cases[i].data, cases[i].size, &info, &spirv, &words, err, sizeof(err))) {
            fprintf(stderr, "FAIL %s: %s\n", cases[i].name, err);
            return 1;
        }
        if (info.is_pixel != cases[i].expect_pixel || info.writes_depth != cases[i].expect_depth) {
            fprintf(stderr, "FAIL %s: metadata mismatch (is_pixel=%u writes_depth=%u)\n",
                    cases[i].name, info.is_pixel, info.writes_depth);
            free(spirv);
            return 1;
        }
        char path[512];
        snprintf(path, sizeof(path), "%s/%s.spv", out_dir, cases[i].name);
        FILE *f = fopen(path, "wb");
        if (!f) {
            perror(path);
            free(spirv);
            return 1;
        }
        fwrite(spirv, sizeof(uint32_t), words, f);
        fclose(f);
        printf("internal_dxbc_test PASS %-22s -> %4zu SPIR-V words (cb_mask=%#x tex_mask=%#x depth=%u)\n",
               cases[i].name, words, info.cb_mask, info.texture_mask, info.writes_depth);
        free(spirv);
    }
    return 0;
}
