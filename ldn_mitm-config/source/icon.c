#include "icon.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <jpeglib.h>

#define MAX_FILE_SIZE 0x80000
#define MAX_DIMENSION 1024

typedef struct {
    struct jpeg_error_mgr base;
    jmp_buf jump;
} JpegError;

typedef struct {
    ConsoleRenderer base;
    Framebuffer fb;
} ConsoleRendererLayout;

static u16 *s_pixels;
static int s_size;

static void onJpegError(j_common_ptr info) {
    longjmp(((JpegError *)info->err)->jump, 1);
}

static u8 *readIcon(const char *path, size_t *out_size) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return NULL;
    }
    u8 *data = NULL;
    NroHeader header;
    NroAssetHeader assets;
    if (fseek(file, sizeof(NroStart), SEEK_SET) == 0 && fread(&header, sizeof(header), 1, file) == 1 &&
        header.magic == NROHEADER_MAGIC && fseek(file, header.size, SEEK_SET) == 0 &&
        fread(&assets, sizeof(assets), 1, file) == 1 && assets.magic == NROASSETHEADER_MAGIC &&
        assets.icon.size > 0 && assets.icon.size <= MAX_FILE_SIZE &&
        fseek(file, header.size + assets.icon.offset, SEEK_SET) == 0) {
        data = (u8 *)malloc(assets.icon.size);
        if (data != NULL && fread(data, 1, assets.icon.size, file) != assets.icon.size) {
            free(data);
            data = NULL;
        }
        *out_size = assets.icon.size;
    }
    fclose(file);
    return data;
}

static u8 *decodeJpeg(const u8 *data, size_t size, int *out_width, int *out_height) {
    struct jpeg_decompress_struct info;
    JpegError error;
    u8 *volatile pixels = NULL;

    info.err = jpeg_std_error(&error.base);
    error.base.error_exit = onJpegError;
    if (setjmp(error.jump)) {
        jpeg_destroy_decompress(&info);
        free(pixels);
        return NULL;
    }
    jpeg_create_decompress(&info);
    jpeg_mem_src(&info, (unsigned char *)data, size);
    jpeg_read_header(&info, TRUE);
    info.out_color_space = JCS_RGB;
    if (info.image_width > MAX_DIMENSION || info.image_height > MAX_DIMENSION) {
        jpeg_destroy_decompress(&info);
        return NULL;
    }
    jpeg_start_decompress(&info);
    pixels = (u8 *)malloc((size_t)info.output_width * info.output_height * 3);
    if (pixels == NULL) {
        jpeg_destroy_decompress(&info);
        return NULL;
    }
    while (info.output_scanline < info.output_height) {
        JSAMPROW row = pixels + (size_t)info.output_scanline * info.output_width * 3;
        jpeg_read_scanlines(&info, &row, 1);
    }
    *out_width = info.output_width;
    *out_height = info.output_height;
    jpeg_finish_decompress(&info);
    jpeg_destroy_decompress(&info);
    return pixels;
}

static int overlap(int source, int target, int length, int size) {
    const int start = source * size > target * length ? source * size : target * length;
    const int end = (source + 1) * size < (target + 1) * length ? (source + 1) * size : (target + 1) * length;
    return end - start;
}

static u16 *scaleImage(const u8 *source, int width, int height, int size) {
    u16 *pixels = (u16 *)malloc((size_t)size * size * sizeof(u16));
    if (pixels == NULL) {
        return NULL;
    }
    const u32 total = (u32)width * (u32)height;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            u32 sums[3] = {0, 0, 0};
            for (int sy = y * height / size; sy * size < (y + 1) * height; ++sy) {
                const u32 row_weight = overlap(sy, y, height, size);
                for (int sx = x * width / size; sx * size < (x + 1) * width; ++sx) {
                    const u32 weight = row_weight * overlap(sx, x, width, size);
                    const u8 *pixel = source + ((size_t)sy * width + sx) * 3;
                    for (int channel = 0; channel < 3; ++channel) {
                        sums[channel] += pixel[channel] * weight;
                    }
                }
            }
            for (int channel = 0; channel < 3; ++channel) {
                sums[channel] = (sums[channel] + total / 2) / total;
            }
            pixels[y * size + x] = RGB565_FROM_RGB8(sums[0], sums[1], sums[2]);
        }
    }
    return pixels;
}

void iconLoad(const char *nro_path, int size) {
    size_t data_size = 0;
    u8 *data = readIcon(nro_path, &data_size);
    if (data == NULL) {
        return;
    }
    int width = 0;
    int height = 0;
    u8 *image = decodeJpeg(data, data_size, &width, &height);
    free(data);
    if (image == NULL) {
        return;
    }
    s_pixels = scaleImage(image, width, height, size);
    s_size = size;
    free(image);
}

bool iconIsLoaded(void) {
    return s_pixels != NULL;
}

void iconDraw(PrintConsole *console, int x, int y) {
    if (s_pixels == NULL || console == NULL || !console->consoleInitialised) {
        return;
    }
    Framebuffer *fb = &((ConsoleRendererLayout *)console->renderer)->fb;
    if (fb->buf_linear == NULL) {
        return;
    }
    for (int row = 0; row < s_size; ++row) {
        u16 *line = (u16 *)((u8 *)fb->buf_linear + (size_t)(y + row) * fb->stride);
        for (int column = 0; column < s_size; ++column) {
            line[x + column] = s_pixels[row * s_size + column];
        }
    }
}
