/*
 * The CoreS3's microSD card, FAT, mounted at /sdcard on first use. Paths are
 * relative to the card's root (stackchan_sd_path() checks them).
 *
 * The card shares the LCD's SPI bus, and GPIO35 is both the LCD's D/C line
 * and the card's MISO: every call stops the display (its LVGL lock), turns
 * GPIO35 into an input for the card, and gives it back to the LCD after.
 * Each call blocks for the card's I/O, so call them from a task of your own.
 * error, on failure, is a static string.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define STACKCHAN_SD_PATH_MAX 128
#define STACKCHAN_SD_NAME_MAX 64

typedef struct {
    char name[STACKCHAN_SD_NAME_MAX];
    bool dir;
    uint32_t size;
} stackchan_sd_entry_t;

/* Up to max entries of the directory at path; false and error if it can't. */
bool stackchan_sd_list(const char *path, stackchan_sd_entry_t *entries, int max, int *count, bool *more,
                       const char **error);

/* Up to len bytes from offset; *got is what came back, *size the file's size. */
bool stackchan_sd_read(const char *path, uint32_t offset, uint8_t *buf, size_t len, size_t *got, uint32_t *size,
                       const char **error);

/* Writes data, replacing the file or appending to it; creates the file and,
 * with make_dirs, its missing parent directories. *size is the size after. */
bool stackchan_sd_write(const char *path, const uint8_t *data, size_t len, bool append, bool make_dirs,
                        uint32_t *size, const char **error);

/* A file, or an empty directory. */
bool stackchan_sd_delete(const char *path, const char **error);

/* The card's capacity and free space, in bytes. */
bool stackchan_sd_space(uint64_t *total, uint64_t *free_bytes, const char **error);

#ifdef __cplusplus
}
#endif
