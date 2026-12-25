// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

// Shared saved-Wi-Fi-profile store (see poom_wifi_profile_store.h). The logic
// here was factored out of menu_wifi_profiles.c verbatim so Connection Test can
// reuse it; the NVS layout is unchanged. Profiles the user chose to keep on the
// SD card live in a small text file there instead (see the header).

#include "poom_wifi_profile_store.h"

#include <errno.h>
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

static bool profile_sd_is_data_line_(const char *line)
{
    return !((line[0] == '#') || (line[0] == '\n') || (line[0] == '\r') || (line[0] == '\0'));
}

/* Writes one profile as an SSID<TAB>password line. */
static bool profile_sd_put_line_(FILE *f, const poom_wifi_profile_t *prof)
{
    return profile_sd_put_field_(f, prof->ssid) && (fputc('\t', f) >= 0) &&
           profile_sd_put_field_(f, prof->pass) && (fputc('\n', f) >= 0);
}

/* Appends profiles from the SD file that are not already in arr. A card with
 * no file is fine (ESP_OK, nothing added); any other open or read error is
 * reported as ESP_FAIL. Profiles that do not fit in arr stay on the card: the
 * file is never rewritten from arr (see profile_sd_apply_). */
static esp_err_t profile_sd_read_(poom_wifi_profile_t *arr, uint16_t *count, uint16_t cap)
{
    bool mounted_here;
    bool line_start = true;
    esp_err_t status = ESP_OK;
    char line[(2U * (POOM_WIFI_PROFILE_SSID_CAP + POOM_WIFI_PROFILE_PASS_CAP)) + 8U];
    FILE *f;

    if (!profile_sd_begin_(&mounted_here))
    {
        return ESP_ERR_NOT_FOUND;
    }

    f = fopen(POOM_WIFI_PROFILE_SD_FILE, "r");
    if ((f == NULL) && (errno == ENOENT))
    {
        f = fopen(PROFILE_SD_TMP, "r"); /* interrupted save: last full copy */
        if ((f == NULL) && (errno != ENOENT))
        {
            status = ESP_FAIL;
        }
    }
    else if (f == NULL)
    {
        status = ESP_FAIL;
    }

    if (f != NULL)
    {
        while (fgets(line, sizeof(line), f) != NULL)
        {
            const bool starts_line = line_start;
            poom_wifi_profile_t prof;
            const char *p;

            line_start = (strchr(line, '\n') != NULL);
            if (!starts_line || !profile_sd_is_data_line_(line))
            {
                continue; /* comment, blank line or the rest of an over-long line */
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
        if (ferror(f) != 0)
        {
            status = ESP_FAIL;
        }
        (void)fclose(f);
    }

    profile_sd_end_(mounted_here);
    return status;
}

/* Edits the SD file in place: the line for put->ssid is replaced (or added
 * when missing) and every line for drop is removed. All other lines are copied
 * unchanged, so profiles that were never loaded (no room, or the card was
 * missing at load) are never lost. The new file is written to a temporary
 * copy first; any open, read or write error leaves the old file as it was. */
static esp_err_t profile_sd_apply_(const poom_wifi_profile_t *put, const char *drop)
{
    bool mounted_here;
    bool ok = true;
    bool put_done = (put == NULL);
    bool line_start = true;
    bool keep_line = true;
    uint16_t kept = 0U;
    char line[(2U * (POOM_WIFI_PROFILE_SSID_CAP + POOM_WIFI_PROFILE_PASS_CAP)) + 8U];
    char ssid[POOM_WIFI_PROFILE_SSID_CAP];
    struct stat st;
    FILE *src = NULL;
    FILE *dst = NULL;

    if (!profile_sd_begin_(&mounted_here))
    {
        return ESP_ERR_NOT_FOUND;
    }

    /* An interrupted save can leave only the temporary copy: make it the file
     * again first, so the copy edited below is always the newest one. */
    if (stat(POOM_WIFI_PROFILE_SD_FILE, &st) != 0)
    {
        if (errno != ENOENT)
        {
            ok = false;
        }
        else if (stat(PROFILE_SD_TMP, &st) == 0)
        {
            ok = (rename(PROFILE_SD_TMP, POOM_WIFI_PROFILE_SD_FILE) == 0);
        }
        else if (errno != ENOENT)
        {
            ok = false;
        }
    }
    if (ok)
    {
        src = fopen(POOM_WIFI_PROFILE_SD_FILE, "r");
        if ((src == NULL) && (errno != ENOENT))
        {
            ok = false; /* the file is there but cannot be read: change nothing */
        }
    }
    if (ok && (src == NULL) && (stat(PROFILE_SD_DIR, &st) != 0))
    {
        (void)mkdir(PROFILE_SD_DIR, 0775);
    }
    if (ok)
    {
        dst = fopen(PROFILE_SD_TMP, "w");
        ok = (dst != NULL);
    }
    if (ok && (src == NULL))
    {
        ok = fputs("# POOM Wi-Fi profiles saved to the SD card.\n"
                   "# WARNING: the passwords below are plain text. Anyone with this card can read them.\n"
                   "# One network per line: SSID<TAB>password\n", dst) >= 0;
    }

    if (ok && (src != NULL))
    {
        while (ok && (fgets(line, sizeof(line), src) != NULL))
        {
            if (line_start)
            {
                keep_line = true;
                if (profile_sd_is_data_line_(line))
                {
                    (void)profile_sd_get_field_(line, ssid, sizeof(ssid));
                    if ((drop != NULL) && (strncmp(ssid, drop, sizeof(ssid)) == 0))
                    {
                        keep_line = false;
                    }
                    else if ((put != NULL) && (strncmp(ssid, put->ssid, sizeof(ssid)) == 0))
                    {
                        keep_line = false; /* replaced by the new line, once */
                        if (!put_done)
                        {
                            ok = profile_sd_put_line_(dst, put);
                            put_done = true;
                            kept++;
                        }
                    }
                    else
                    {
                        kept++;
                    }
                }
            }
            line_start = (strchr(line, '\n') != NULL);
            if (ok && keep_line)
            {
                ok = (fputs(line, dst) >= 0);
            }
        }
        if (ferror(src) != 0)
        {
            ok = false;
        }
        if (ok && !line_start && keep_line)
        {
            ok = (fputc('\n', dst) >= 0); /* last line had no line end */
        }
    }
    if (ok && !put_done)
    {
        ok = profile_sd_put_line_(dst, put);
        kept++;
    }

    if (src != NULL)
    {
        (void)fclose(src);
    }
    if ((dst != NULL) && (fclose(dst) != 0))
    {
        ok = false;
    }

    if (!ok)
    {
        if (dst != NULL)
        {
            (void)remove(PROFILE_SD_TMP);
        }
    }
    else if (kept == 0U)
    {
        /* No profile left on the card: remove the file. */
        (void)remove(POOM_WIFI_PROFILE_SD_FILE);
        (void)remove(PROFILE_SD_TMP);
    }
    else
    {
        /* FAT cannot rename over an existing file. */
        (void)remove(POOM_WIFI_PROFILE_SD_FILE);
        ok = (rename(PROFILE_SD_TMP, POOM_WIFI_PROFILE_SD_FILE) == 0);
    }

    profile_sd_end_(mounted_here);
    return ok ? ESP_OK : ESP_FAIL;
}

typedef enum
{
    PROFILE_SD_OP_PROBE = 0,
    PROFILE_SD_OP_READ,
    PROFILE_SD_OP_APPLY,
} profile_sd_op_t;

typedef struct
{
    profile_sd_op_t op;
    poom_wifi_profile_t *arr;
    uint16_t *count;
    uint16_t cap;
    const poom_wifi_profile_t *put;
    const char *drop;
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
        case PROFILE_SD_OP_APPLY:
            job->result = profile_sd_apply_(job->put, job->drop);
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
static esp_err_t profile_sd_run_(profile_sd_job_t *job)
{
    job->result = ESP_FAIL;
    job->done = xSemaphoreCreateBinary();
    if (job->done == NULL)
    {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(profile_sd_task_, "wifi_prof_sd", PROFILE_SD_TASK_STACK, job,
                    uxTaskPriorityGet(NULL), NULL) != pdPASS)
    {
        vSemaphoreDelete(job->done);
        return ESP_ERR_NO_MEM;
    }
    (void)xSemaphoreTake(job->done, portMAX_DELAY);
    vSemaphoreDelete(job->done);
    return job->result;
}

/* Puts one profile on the card and/or removes one SSID from it. */
static esp_err_t profile_sd_edit_(const poom_wifi_profile_t *put, const char *drop)
{
    profile_sd_job_t job = {
        .op = PROFILE_SD_OP_APPLY, .arr = NULL, .count = NULL, .cap = 0U,
        .put = put, .drop = drop, .result = ESP_FAIL, .done = NULL,
    };

    return profile_sd_run_(&job);
}

/* ---- persistence --------------------------------------------------------- */

/* Rewrites the internal-memory (NVS) profiles from arr; SD-located entries
 * are skipped. Stale slots are dropped and the count is written last so a
 * torn write can never report more than it stored. */
static esp_err_t profile_save_nvs_(const poom_wifi_profile_t *arr, uint16_t count)
{
    esp_err_t status;
    uint16_t slot = 0U;
    char id[24];

    (void)poom_secrets_init();

    for (uint16_t i = 0U; i < count; i++)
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

    return poom_secrets_set_u32(POOM_WIFI_PROFILE_COUNT_KEY, (uint32_t)slot);
}

void poom_wifi_profile_store_load(poom_wifi_profile_t *arr, uint16_t cap,
                                  uint16_t *out_count)
{
    uint32_t count = 0U;
    uint16_t loaded = 0U;
    profile_sd_job_t job;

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

    /* A missing or unreadable card only hides its profiles: nothing on it is
     * changed until the user saves, moves or deletes one of them. */
    job = (profile_sd_job_t){
        .op = PROFILE_SD_OP_READ, .arr = arr, .count = &loaded, .cap = cap,
        .put = NULL, .drop = NULL, .result = ESP_FAIL, .done = NULL,
    };
    (void)profile_sd_run_(&job);

    *out_count = loaded;
}

esp_err_t poom_wifi_profile_store_add_or_update(poom_wifi_profile_t *arr,
                                                uint16_t *count, uint16_t cap,
                                                const char *ssid,
                                                const char *pass,
                                                uint8_t location)
{
    poom_wifi_profile_t prev;
    esp_err_t status;
    bool is_new;
    int found;

    if ((arr == NULL) || (count == NULL) || (ssid == NULL) || (cap == 0U))
    {
        return ESP_ERR_INVALID_ARG;
    }

    found = profile_find_(arr, *count, ssid);
    is_new = (found < 0);
    if (is_new)
    {
        if (*count >= cap)
        {
            return ESP_ERR_NO_MEM;
        }
        found = (int)(*count);
        (*count)++;
    }
    prev = arr[found];

    (void)memset(&arr[found], 0, sizeof(arr[found]));
    (void)snprintf(arr[found].ssid, POOM_WIFI_PROFILE_SSID_CAP, "%.*s",
                   (int)(POOM_WIFI_PROFILE_SSID_CAP - 1U), ssid);
    (void)snprintf(arr[found].pass, POOM_WIFI_PROFILE_PASS_CAP, "%.*s",
                   (int)(POOM_WIFI_PROFILE_PASS_CAP - 1U),
                   (pass != NULL) ? pass : "");
    arr[found].location = profile_loc_(location);

    /* Write where the profile is going first; only then remove the copy it
     * had in the other place, so a failed write never leaves it in neither. */
    if (arr[found].location == (uint8_t)POOM_WIFI_PROFILE_LOC_SD)
    {
        if (profile_sd_edit_(&arr[found], NULL) != ESP_OK)
        {
            /* Card write failed: keep this profile in internal memory instead. */
            arr[found].location = (uint8_t)POOM_WIFI_PROFILE_LOC_INTERNAL;
            status = profile_save_nvs_(arr, *count);
            if (status != ESP_OK)
            {
                if (is_new)
                {
                    (*count)--;
                    (void)memset(&arr[found], 0, sizeof(arr[found]));
                }
                else
                {
                    arr[found] = prev;
                }
                return status;
            }
            return ESP_ERR_INVALID_STATE;
        }
        if (!is_new && (prev.location != (uint8_t)POOM_WIFI_PROFILE_LOC_SD))
        {
            return profile_save_nvs_(arr, *count); /* drop the internal copy */
        }
        return ESP_OK;
    }

    status = profile_save_nvs_(arr, *count);
    if (status != ESP_OK)
    {
        if (is_new)
        {
            (*count)--;
            (void)memset(&arr[found], 0, sizeof(arr[found]));
        }
        else
        {
            arr[found] = prev;
        }
        return status;
    }
    if (!is_new && (prev.location == (uint8_t)POOM_WIFI_PROFILE_LOC_SD))
    {
        /* If this fails the card keeps an old copy; internal memory wins at load. */
        (void)profile_sd_edit_(NULL, prev.ssid);
    }
    return ESP_OK;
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
    poom_wifi_profile_t prev;
    esp_err_t status;

    (void)cap;
    if ((arr == NULL) || (count == NULL) || (slot >= *count))
    {
        return ESP_ERR_INVALID_ARG;
    }
    if (profile_loc_(arr[slot].location) == profile_loc_(location))
    {
        return ESP_OK;
    }
    prev = arr[slot];
    arr[slot].location = profile_loc_(location);

    if (arr[slot].location == (uint8_t)POOM_WIFI_PROFILE_LOC_SD)
    {
        /* Copy to the card first; the internal copy is removed only after. */
        if (profile_sd_edit_(&arr[slot], NULL) != ESP_OK)
        {
            arr[slot] = prev; /* still in internal memory, unchanged */
            return ESP_ERR_INVALID_STATE;
        }
        status = profile_save_nvs_(arr, *count);
        if (status != ESP_OK)
        {
            /* The internal copy may still be there (it wins at load). */
            arr[slot] = prev;
        }
        return status;
    }

    /* Copy to internal memory first; the card copy is removed only after. */
    status = profile_save_nvs_(arr, *count);
    if (status != ESP_OK)
    {
        arr[slot] = prev; /* still on the card, unchanged */
        return status;
    }
    /* If this fails the card keeps an old copy; internal memory wins at load. */
    (void)profile_sd_edit_(NULL, prev.ssid);
    return ESP_OK;
}

bool poom_wifi_profile_store_sd_ready(void)
{
    profile_sd_job_t job = {
        .op = PROFILE_SD_OP_PROBE, .arr = NULL, .count = NULL, .cap = 0U,
        .put = NULL, .drop = NULL, .result = ESP_FAIL, .done = NULL,
    };

    return (profile_sd_run_(&job) == ESP_OK);
}

esp_err_t poom_wifi_profile_store_delete(poom_wifi_profile_t *arr,
                                         uint16_t *count, uint16_t slot)
{
    poom_wifi_profile_t prev;
    esp_err_t status;

    if ((arr == NULL) || (count == NULL) || (slot >= *count))
    {
        return ESP_ERR_INVALID_ARG;
    }

    prev = arr[slot];
    for (uint16_t i = slot; (i + 1U) < *count; i++)
    {
        arr[i] = arr[i + 1U];
    }
    (*count)--;
    (void)memset(&arr[*count], 0, sizeof(arr[*count]));

    status = (prev.location == (uint8_t)POOM_WIFI_PROFILE_LOC_SD)
                 ? profile_sd_edit_(NULL, prev.ssid)
                 : profile_save_nvs_(arr, *count);
    if (status != ESP_OK)
    {
        /* Not deleted: put it back where it was in the list. */
        for (uint16_t i = *count; i > slot; i--)
        {
            arr[i] = arr[i - 1U];
        }
        arr[slot] = prev;
        (*count)++;
    }
    return status;
}
