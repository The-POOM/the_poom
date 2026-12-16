// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

// Shared saved-Wi-Fi-profile store (see poom_wifi_profile_store.h). The logic
// here was factored out of menu_wifi_profiles.c verbatim so Connection Test can
// reuse it; the NVS layout is unchanged. Profiles the user chose to keep on the
// SD card live in a small text file there instead (see the header).

#include "poom_wifi_profile_store.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "poom_secrets_store.h"
#include "sd_card.h"

#define POOM_WIFI_PROFILE_COUNT_KEY "wifi_prof_n"

#define PROFILE_SD_DIR   "/sdcard/poom"
#define PROFILE_SD_TMP   PROFILE_SD_DIR "/wifi_profiles.tmp"
/* SD work runs on a short-lived helper task: callers include button callbacks
 * on the small sbus dispatcher stack, and mount + FATFS + stdio need more. */
#define PROFILE_SD_TASK_STACK (6144U)

/* On-flash NVS record: the original two fields only, so profiles saved by
 * older firmware stay compatible (the location byte is not stored in NVS). */
typedef struct
{
    char ssid[POOM_WIFI_PROFILE_SSID_CAP];
    char pass[POOM_WIFI_PROFILE_PASS_CAP];
} profile_nvs_rec_t;

/* True when the SD file was read (or the card had none) since the last load,
 * so rewriting it cannot drop profiles that were never loaded. */
static bool s_sd_synced = false;

static void profile_record_id_(char *out, size_t out_len, uint16_t slot)
{
    (void)snprintf(out, out_len, "wifiprof/%u", (unsigned)slot);
}

static int profile_find_(const poom_wifi_profile_t *arr, uint16_t count, const char *ssid)
{
    for (uint16_t i = 0U; i < count; i++)
    {
        if (strncmp(arr[i].ssid, ssid, POOM_WIFI_PROFILE_SSID_CAP) == 0)
        {
            return (int)i;
        }
    }
    return -1;
}

static uint8_t profile_loc_(uint8_t location)
{
    return (location == (uint8_t)POOM_WIFI_PROFILE_LOC_SD) ? (uint8_t)POOM_WIFI_PROFILE_LOC_SD
                                                           : (uint8_t)POOM_WIFI_PROFILE_LOC_INTERNAL;
}

/* ---- SD card file -------------------------------------------------------- */

static bool profile_sd_begin_(bool *mounted_here)
{
    *mounted_here = false;
    if (sd_card_is_mounted())
    {
        return true;
    }
    if (sd_card_mount_lean() != ESP_OK)
    {
        return false;
    }
    *mounted_here = true;
    return true;
}

static void profile_sd_end_(bool mounted_here)
{
    if (mounted_here)
    {
        (void)sd_card_unmount();
    }
}

/* Writes one field with \\, tab, CR and LF escaped so any SSID/password fits on a line. */
static bool profile_sd_put_field_(FILE *f, const char *s)
{
    for (; *s != '\0'; s++)
    {
        int r;
        switch (*s)
        {
            case '\\': r = fputs("\\\\", f); break;
            case '\t': r = fputs("\\t", f); break;
            case '\n': r = fputs("\\n", f); break;
            case '\r': r = fputs("\\r", f); break;
            default:   r = fputc(*s, f); break;
        }
        if (r < 0)
        {
            return false;
        }
    }
    return true;
}

/* Copies an escaped field into out until an unescaped tab or the end of the line. */
static const char *profile_sd_get_field_(const char *in, char *out, size_t out_len)
{
    size_t n = 0U;

    while ((*in != '\0') && (*in != '\t') && (*in != '\n') && (*in != '\r'))
    {
        char c = *in++;
        if ((c == '\\') && (*in != '\0') && (*in != '\n') && (*in != '\r'))
        {
            c = *in++;
            if (c == 't') { c = '\t'; }
            else if (c == 'n') { c = '\n'; }
            else if (c == 'r') { c = '\r'; }
        }
        if ((n + 1U) < out_len)
        {
            out[n++] = c;
        }
    }
    out[n] = '\0';
    return in;
}

/* Appends profiles from the SD file that are not already in arr. */
static esp_err_t profile_sd_read_(poom_wifi_profile_t *arr, uint16_t *count, uint16_t cap)
{
    bool mounted_here;
    char line[(2U * (POOM_WIFI_PROFILE_SSID_CAP + POOM_WIFI_PROFILE_PASS_CAP)) + 8U];
    FILE *f;

    if (!profile_sd_begin_(&mounted_here))
    {
        return ESP_ERR_NOT_FOUND;
    }

    f = fopen(POOM_WIFI_PROFILE_SD_FILE, "r");
    if (f == NULL)
    {
        f = fopen(PROFILE_SD_TMP, "r"); /* interrupted save: last full copy */
    }
    if (f != NULL)
    {
        while (fgets(line, sizeof(line), f) != NULL)
        {
            poom_wifi_profile_t prof;
            const char *p;

            if ((line[0] == '#') || (line[0] == '\n') || (line[0] == '\r') || (line[0] == '\0'))
            {
                continue;
            }
            (void)memset(&prof, 0, sizeof(prof));
            p = profile_sd_get_field_(line, prof.ssid, sizeof(prof.ssid));
            if (*p == '\t')
            {
                (void)profile_sd_get_field_(p + 1, prof.pass, sizeof(prof.pass));
            }
            if ((prof.ssid[0] == '\0') || (profile_find_(arr, *count, prof.ssid) >= 0) ||
                (*count >= cap))
            {
                continue;
            }
            prof.location = (uint8_t)POOM_WIFI_PROFILE_LOC_SD;
            arr[*count] = prof;
            (*count)++;
        }
        (void)fclose(f);
    }

    profile_sd_end_(mounted_here);
    return ESP_OK;
}

/* Rewrites the SD file with the SD-located entries of arr (removes it when none). */
static esp_err_t profile_sd_write_(const poom_wifi_profile_t *arr, uint16_t count)
{
    bool mounted_here;
    bool ok = true;
    uint16_t on_sd = 0U;
    struct stat st;
    FILE *f;

    if (!profile_sd_begin_(&mounted_here))
    {
        return ESP_ERR_NOT_FOUND;
    }

    for (uint16_t i = 0U; i < count; i++)
    {
        if (arr[i].location == (uint8_t)POOM_WIFI_PROFILE_LOC_SD)
        {
            on_sd++;
        }
    }

    if (on_sd == 0U)
    {
        (void)remove(POOM_WIFI_PROFILE_SD_FILE);
        (void)remove(PROFILE_SD_TMP);
        profile_sd_end_(mounted_here);
        return ESP_OK;
    }

    if (stat(PROFILE_SD_DIR, &st) != 0)
    {
        (void)mkdir(PROFILE_SD_DIR, 0775);
    }
    f = fopen(PROFILE_SD_TMP, "w");
    if (f == NULL)
    {
        ok = false;
    }
    else
    {
        ok = fputs("# POOM Wi-Fi profiles saved to the SD card.\n"
                   "# WARNING: the passwords below are plain text. Anyone with this card can read them.\n"
                   "# One network per line: SSID<TAB>password\n", f) >= 0;
        for (uint16_t i = 0U; ok && (i < count); i++)
        {
            if (arr[i].location != (uint8_t)POOM_WIFI_PROFILE_LOC_SD)
            {
                continue;
            }
            ok = profile_sd_put_field_(f, arr[i].ssid) && (fputc('\t', f) >= 0) &&
                 profile_sd_put_field_(f, arr[i].pass) && (fputc('\n', f) >= 0);
        }
        if (fclose(f) != 0)
        {
            ok = false;
        }
        if (ok)
        {
            /* FAT cannot rename over an existing file. */
            (void)remove(POOM_WIFI_PROFILE_SD_FILE);
            ok = (rename(PROFILE_SD_TMP, POOM_WIFI_PROFILE_SD_FILE) == 0);
        }
        else
        {
            (void)remove(PROFILE_SD_TMP);
        }
    }

    profile_sd_end_(mounted_here);
    return ok ? ESP_OK : ESP_FAIL;
}

typedef enum
{
    PROFILE_SD_OP_PROBE = 0,
    PROFILE_SD_OP_READ,
    PROFILE_SD_OP_WRITE,
} profile_sd_op_t;

typedef struct
{
    profile_sd_op_t op;
    poom_wifi_profile_t *arr;
    uint16_t *count;
    uint16_t cap;
    esp_err_t result;
    SemaphoreHandle_t done;
} profile_sd_job_t;

static void profile_sd_task_(void *arg)
{
    profile_sd_job_t *job = (profile_sd_job_t *)arg;
    bool mounted_here;

    switch (job->op)
    {
        case PROFILE_SD_OP_READ:
            job->result = profile_sd_read_(job->arr, job->count, job->cap);
            break;
        case PROFILE_SD_OP_WRITE:
            job->result = profile_sd_write_(job->arr, *job->count);
            break;
        case PROFILE_SD_OP_PROBE:
        default:
            job->result = profile_sd_begin_(&mounted_here) ? ESP_OK : ESP_ERR_NOT_FOUND;
            if (job->result == ESP_OK)
            {
                profile_sd_end_(mounted_here);
            }
            break;
    }

    (void)xSemaphoreGive(job->done);
    vTaskDelete(NULL);
}

/* Runs one SD operation on the helper task and waits for it. */
static esp_err_t profile_sd_run_(profile_sd_op_t op, poom_wifi_profile_t *arr,
                                 uint16_t *count, uint16_t cap)
{
    profile_sd_job_t job = {
        .op = op, .arr = arr, .count = count, .cap = cap, .result = ESP_FAIL, .done = NULL,
    };

    job.done = xSemaphoreCreateBinary();
    if (job.done == NULL)
    {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(profile_sd_task_, "wifi_prof_sd", PROFILE_SD_TASK_STACK, &job,
                    uxTaskPriorityGet(NULL), NULL) != pdPASS)
    {
        vSemaphoreDelete(job.done);
        return ESP_ERR_NO_MEM;
    }
    (void)xSemaphoreTake(job.done, portMAX_DELAY);
    vSemaphoreDelete(job.done);
    return job.result;
}

/* ---- persistence --------------------------------------------------------- */

/* Persist every live entry where it belongs: SD-located ones to the card file,
 * the rest to NVS. Stale NVS slots are dropped and the count is written last
 * so a torn write can never report more than it stored. If the SD write fails,
 * the SD-located entries are kept in NVS instead so nothing is lost. */
static esp_err_t profile_save_all_(poom_wifi_profile_t *arr, uint16_t *count, uint16_t cap)
{
    esp_err_t status;
    esp_err_t sd_status = ESP_OK;
    bool any_sd = false;
    uint16_t slot = 0U;
    char id[24];

    for (uint16_t i = 0U; i < *count; i++)
    {
        if (arr[i].location == (uint8_t)POOM_WIFI_PROFILE_LOC_SD)
        {
            any_sd = true;
            break;
        }
    }

    if (any_sd || s_sd_synced)
    {
        if (!s_sd_synced)
        {
            /* Card was missing at load: merge its file first so no profile on it is lost. */
            if (profile_sd_run_(PROFILE_SD_OP_READ, arr, count, cap) == ESP_OK)
            {
                s_sd_synced = true;
            }
        }
        sd_status = s_sd_synced ? profile_sd_run_(PROFILE_SD_OP_WRITE, arr, count, cap)
                                : ESP_ERR_NOT_FOUND;
        if ((sd_status != ESP_OK) && any_sd)
        {
            for (uint16_t i = 0U; i < *count; i++)
            {
                arr[i].location = (uint8_t)POOM_WIFI_PROFILE_LOC_INTERNAL;
            }
        }
    }

    (void)poom_secrets_init();

    for (uint16_t i = 0U; i < *count; i++)
    {
        profile_nvs_rec_t rec;

        if (arr[i].location == (uint8_t)POOM_WIFI_PROFILE_LOC_SD)
        {
            continue;
        }
        (void)memset(&rec, 0, sizeof(rec));
        (void)memcpy(rec.ssid, arr[i].ssid, sizeof(rec.ssid));
        (void)memcpy(rec.pass, arr[i].pass, sizeof(rec.pass));
        profile_record_id_(id, sizeof(id), slot);
        status = poom_secrets_set_record_blob(id, &rec, sizeof(rec));
        if (status != ESP_OK)
        {
            return status;
        }
        slot++;
    }

    for (uint16_t i = slot; i <= POOM_WIFI_PROFILE_MAX; i++)
    {
        profile_record_id_(id, sizeof(id), i);
        (void)poom_secrets_erase_record(id);
    }

    status = poom_secrets_set_u32(POOM_WIFI_PROFILE_COUNT_KEY, (uint32_t)slot);
    if (status != ESP_OK)
    {
        return status;
    }
    return ((sd_status != ESP_OK) && any_sd) ? ESP_ERR_INVALID_STATE : ESP_OK;
}

void poom_wifi_profile_store_load(poom_wifi_profile_t *arr, uint16_t cap,
                                  uint16_t *out_count)
{
    uint32_t count = 0U;
    uint16_t loaded = 0U;

    if ((arr == NULL) || (out_count == NULL) || (cap == 0U))
    {
        if (out_count != NULL)
        {
            *out_count = 0U;
        }
        return;
    }

    (void)poom_secrets_init();
    *out_count = 0U;

    if (poom_secrets_get_u32(POOM_WIFI_PROFILE_COUNT_KEY, &count) != ESP_OK)
    {
        count = 0U;
    }
    if (count > cap)
    {
        count = cap;
    }

    for (uint16_t i = 0U; i < (uint16_t)count; i++)
    {
        char id[24];
        profile_nvs_rec_t rec;
        size_t len = sizeof(rec);

        profile_record_id_(id, sizeof(id), i);
        (void)memset(&rec, 0, sizeof(rec));
        if (poom_secrets_get_record_blob(id, &rec, &len) == ESP_OK)
        {
            (void)memset(&arr[loaded], 0, sizeof(arr[loaded]));
            (void)memcpy(arr[loaded].ssid, rec.ssid, sizeof(rec.ssid));
            (void)memcpy(arr[loaded].pass, rec.pass, sizeof(rec.pass));
            arr[loaded].ssid[POOM_WIFI_PROFILE_SSID_CAP - 1U] = '\0';
            arr[loaded].pass[POOM_WIFI_PROFILE_PASS_CAP - 1U] = '\0';
            arr[loaded].location = (uint8_t)POOM_WIFI_PROFILE_LOC_INTERNAL;
            loaded++;
        }
    }

    s_sd_synced = (profile_sd_run_(PROFILE_SD_OP_READ, arr, &loaded, cap) == ESP_OK);

    *out_count = loaded;
}

esp_err_t poom_wifi_profile_store_add_or_update(poom_wifi_profile_t *arr,
                                                uint16_t *count, uint16_t cap,
                                                const char *ssid,
                                                const char *pass,
                                                uint8_t location)
{
    int found;

    if ((arr == NULL) || (count == NULL) || (ssid == NULL) || (cap == 0U))
    {
        return ESP_ERR_INVALID_ARG;
    }

    found = profile_find_(arr, *count, ssid);
    if (found < 0)
    {
        if (*count >= cap)
        {
            return ESP_ERR_NO_MEM;
        }
        found = (int)(*count);
        (*count)++;
    }

    (void)memset(&arr[found], 0, sizeof(arr[found]));
    (void)snprintf(arr[found].ssid, POOM_WIFI_PROFILE_SSID_CAP, "%.*s",
                   (int)(POOM_WIFI_PROFILE_SSID_CAP - 1U), ssid);
    (void)snprintf(arr[found].pass, POOM_WIFI_PROFILE_PASS_CAP, "%.*s",
                   (int)(POOM_WIFI_PROFILE_PASS_CAP - 1U),
                   (pass != NULL) ? pass : "");
    arr[found].location = profile_loc_(location);

    return profile_save_all_(arr, count, cap);
}

uint8_t poom_wifi_profile_store_location_of(const poom_wifi_profile_t *arr,
                                            uint16_t count, const char *ssid)
{
    int found;

    if ((arr == NULL) || (ssid == NULL))
    {
        return (uint8_t)POOM_WIFI_PROFILE_LOC_INTERNAL;
    }
    found = profile_find_(arr, count, ssid);
    return (found >= 0) ? profile_loc_(arr[found].location)
                        : (uint8_t)POOM_WIFI_PROFILE_LOC_INTERNAL;
}

esp_err_t poom_wifi_profile_store_set_location(poom_wifi_profile_t *arr,
                                               uint16_t *count, uint16_t cap,
                                               uint16_t slot, uint8_t location)
{
    if ((arr == NULL) || (count == NULL) || (slot >= *count))
    {
        return ESP_ERR_INVALID_ARG;
    }
    arr[slot].location = profile_loc_(location);
    return profile_save_all_(arr, count, cap);
}

bool poom_wifi_profile_store_sd_ready(void)
{
    return (profile_sd_run_(PROFILE_SD_OP_PROBE, NULL, NULL, 0U) == ESP_OK);
}

esp_err_t poom_wifi_profile_store_delete(poom_wifi_profile_t *arr,
                                         uint16_t *count, uint16_t slot)
{
    if ((arr == NULL) || (count == NULL) || (slot >= *count))
    {
        return ESP_ERR_INVALID_ARG;
    }

    for (uint16_t i = slot; (i + 1U) < *count; i++)
    {
        arr[i] = arr[i + 1U];
    }
    (*count)--;
    (void)memset(&arr[*count], 0, sizeof(arr[*count]));

    /* No room to merge new entries here, which is right: a delete only keeps
     * the SD file in step when it was read at load (see profile_save_all_). */
    return profile_save_all_(arr, count, *count);
}
