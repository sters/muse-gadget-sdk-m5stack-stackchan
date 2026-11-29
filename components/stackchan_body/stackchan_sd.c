#include "stackchan_sd.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bsp/m5stack_core_s3.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "stackchan_proto.h"

static const char *TAG = "stackchan.sd";

#define ROOT BSP_SD_MOUNT_POINT

/* An LCD transfer queued before the display lock may still be on the bus. */
#define LCD_DRAIN_MS 10
#define DISPLAY_LOCK_MS 2000

static SemaphoreHandle_t s_lock;
static bool s_mounted;

static bool begin(const char **error)
{
    if (!s_lock) {
        static StaticSemaphore_t buf;
        s_lock = xSemaphoreCreateMutexStatic(&buf);
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!bsp_display_lock(DISPLAY_LOCK_MS)) {
        xSemaphoreGive(s_lock);
        *error = "the display is busy; try again";
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(LCD_DRAIN_MS));
    gpio_set_direction(BSP_SD_SPI_MISO, GPIO_MODE_INPUT);
    gpio_set_pull_mode(BSP_SD_SPI_MISO, GPIO_PULLUP_ONLY);
    if (!s_mounted) {
        esp_err_t err = bsp_sdcard_mount();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "mount: %s", esp_err_to_name(err));
            *error = "no SD card, or it isn't FAT formatted";
            return false;   /* end() still runs */
        }
        s_mounted = true;
        ESP_LOGI(TAG, "SD card mounted at %s", ROOT);
    }
    return true;
}

static void end(void)
{
    gpio_set_pull_mode(BSP_SD_SPI_MISO, GPIO_FLOATING);
    gpio_set_direction(BSP_SD_SPI_MISO, GPIO_MODE_OUTPUT);
    bsp_display_unlock();
    xSemaphoreGive(s_lock);
}

/* A card that was pulled out fails with EIO: unmount, so the next call mounts
 * whatever card is there then. */
static const char *io_error(int err, const char *fallback)
{
    if (err == EIO && s_mounted) {
        bsp_sdcard_unmount();
        s_mounted = false;
        return "SD card I/O error (was it removed?)";
    }
    return err == ENOENT ? "no such file or directory"
         : err == EEXIST ? "already exists"
         : err == ENOTDIR ? "a part of the path isn't a directory"
         : err == EISDIR ? "that's a directory"
         : err == ENOTEMPTY ? "the directory isn't empty"
         : err == ENOSPC ? "the SD card is full"
         : fallback;
}

static bool full_path(const char *rel, char *out, const char **error)
{
    if (!stackchan_sd_path(ROOT, rel, out, STACKCHAN_SD_PATH_MAX)) {
        *error = "invalid path: no \"..\", \".\" or backslashes, under 128 characters";
        return false;
    }
    return true;
}

bool stackchan_sd_list(const char *path, stackchan_sd_entry_t *entries, int max, int *count, bool *more,
                       const char **error)
{
    char full[STACKCHAN_SD_PATH_MAX];
    *count = 0;
    *more = false;
    if (!full_path(path, full, error)) {
        return false;
    }
    if (!begin(error)) {
        end();
        return false;
    }
    bool ok = false;
    DIR *dir = opendir(full);
    if (!dir) {
        *error = io_error(errno, "can't open the directory");
    } else {
        struct dirent *e;
        while ((e = readdir(dir))) {
            if (*count >= max) {
                *more = true;
                break;
            }
            stackchan_sd_entry_t *out = &entries[*count];
            if (strlen(e->d_name) >= sizeof(out->name)) {
                continue;
            }
            strcpy(out->name, e->d_name);
            out->dir = e->d_type == DT_DIR;
            out->size = 0;
            char child[STACKCHAN_SD_PATH_MAX + STACKCHAN_SD_NAME_MAX + 1];
            struct stat st;
            snprintf(child, sizeof(child), "%s/%s", full, e->d_name);
            if (!out->dir && stat(child, &st) == 0) {
                out->size = (uint32_t)st.st_size;
            }
            (*count)++;
        }
        closedir(dir);
        ok = true;
    }
    end();
    return ok;
}

bool stackchan_sd_read(const char *path, uint32_t offset, uint8_t *buf, size_t len, size_t *got, uint32_t *size,
                       const char **error)
{
    char full[STACKCHAN_SD_PATH_MAX];
    *got = 0;
    *size = 0;
    if (!full_path(path, full, error)) {
        return false;
    }
    if (!begin(error)) {
        end();
        return false;
    }
    bool ok = false;
    struct stat st;
    FILE *f = NULL;
    if (stat(full, &st) != 0) {
        *error = io_error(errno, "can't read the file");
    } else if (S_ISDIR(st.st_mode)) {
        *error = "that's a directory";
    } else if (!(f = fopen(full, "rb"))) {
        *error = io_error(errno, "can't open the file");
    } else {
        *size = (uint32_t)st.st_size;
        if (offset > *size) {
            *error = "offset is past the end of the file";
        } else if (offset == *size) {
            ok = true;   /* at the end: nothing more */
        } else if (fseek(f, (long)offset, SEEK_SET) != 0) {
            *error = io_error(errno, "can't read the file");
        } else {
            *got = fread(buf, 1, len, f);
            ok = !ferror(f);
            if (!ok) {
                *error = io_error(errno, "can't read the file");
            }
        }
        fclose(f);
    }
    end();
    return ok;
}

static bool make_parents(char *full)
{
    for (char *p = full + strlen(ROOT) + 1; (p = strchr(p, '/')); p++) {
        *p = '\0';
        bool fine = mkdir(full, 0775) == 0 || errno == EEXIST;
        *p = '/';
        if (!fine) {
            return false;
        }
    }
    return true;
}

bool stackchan_sd_write(const char *path, const uint8_t *data, size_t len, bool append, bool make_dirs,
                        uint32_t *size, const char **error)
{
    char full[STACKCHAN_SD_PATH_MAX];
    *size = 0;
    if (!full_path(path, full, error)) {
        return false;
    }
    if (strcmp(full, ROOT) == 0) {
        *error = "give a file path";
        return false;
    }
    if (!begin(error)) {
        end();
        return false;
    }
    bool ok = false;
    FILE *f = NULL;
    if (make_dirs && !make_parents(full)) {
        *error = io_error(errno, "can't create the directories");
    } else if (!(f = fopen(full, append ? "ab" : "wb"))) {
        *error = io_error(errno, "can't create the file");
    } else {
        size_t wrote = len ? fwrite(data, 1, len, f) : 0;
        int werr = errno;
        if (fclose(f) != 0 || wrote != len) {
            *error = io_error(werr ? werr : errno, "can't write the file");
        } else {
            struct stat st;
            *size = stat(full, &st) == 0 ? (uint32_t)st.st_size : (uint32_t)len;
            ok = true;
        }
    }
    end();
    return ok;
}

bool stackchan_sd_delete(const char *path, const char **error)
{
    char full[STACKCHAN_SD_PATH_MAX];
    if (!full_path(path, full, error)) {
        return false;
    }
    if (strcmp(full, ROOT) == 0) {
        *error = "can't delete the card's root";
        return false;
    }
    if (!begin(error)) {
        end();
        return false;
    }
    struct stat st;
    bool ok = false;
    if (stat(full, &st) != 0) {
        *error = io_error(errno, "can't delete it");
    } else if (S_ISDIR(st.st_mode) ? rmdir(full) != 0 : unlink(full) != 0) {
        *error = io_error(errno, "can't delete it");
    } else {
        ok = true;
    }
    end();
    return ok;
}

bool stackchan_sd_space(uint64_t *total, uint64_t *free_bytes, const char **error)
{
    *total = *free_bytes = 0;
    if (!begin(error)) {
        end();
        return false;
    }
    esp_err_t err = esp_vfs_fat_info(ROOT, total, free_bytes);
    if (err != ESP_OK) {
        *error = "can't read the card's size";
    }
    end();
    return err == ESP_OK;
}
