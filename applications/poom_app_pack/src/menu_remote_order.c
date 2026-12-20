// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

/** @file menu_remote_order.c
 * @brief Order file for Remote Suite: folders, favourites and display order.
 *
 * File format, one entry per line, tab separated, in display order:
 *   # POOM Remote Suite order v1
 *   folder<TAB>Living room
 *   remote<TAB>Living room<TAB>Sony_TV.ir
 *   remote<TAB><TAB>Daikin.ir
 *   fav<TAB>Daikin.ir
 * Remotes that the file does not name are added at the end in alphabetical
 * order, and names whose remote is gone are dropped on the next save.
 */
#include "menu_remote_order.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define ORDER_HEADER "# POOM Remote Suite order v1"
#define ORDER_FILE "order.txt"
#define ORDER_NEW "order.new"
#define ORDER_BACKUP "order.bak"
#define ORDER_LINE_SIZE 320U
#define ORDER_MAX_FILENAME 255U
#define ORDER_PATH_SIZE 300U

static int compare_files(const void* a, const void* b)
{
    return strcasecmp(((const remote_order_remote_t*)a)->file, ((const remote_order_remote_t*)b)->file);
}

static void order_path(char* path, const char* directory, const char* name)
{
    snprintf(path, ORDER_PATH_SIZE, "%s/%s", directory, name);
}

static bool file_exists(const char* path)
{
    struct stat info;
    return stat(path, &info) == 0;
}

bool remote_order_clean_name(char* name)
{
    char* out = name;
    for(const char* in = name; *in && out - name + 1 < (long)REMOTE_ORDER_NAME_SIZE; ++in)
    {
        const unsigned char c = (unsigned char)*in;
        if(c >= 32U && c != 127U) *out++ = (char)c;
    }
    *out = '\0';
    while(out > name && out[-1] == ' ') *--out = '\0';
    char* start = name;
    while(*start == ' ') ++start;
    if(start != name) memmove(name, start, strlen(start) + 1U);
    return *name != '\0';
}

int remote_order_find_folder(const remote_order_t* order, const char* name)
{
    for(unsigned i = 0; i < order->folder_count; ++i)
        if(strcasecmp(order->folders[i], name) == 0) return (int)i;
    return -1;
}

static int find_remote(const remote_order_t* order, const char* file)
{
    for(unsigned i = 0; i < order->remote_count; ++i)
        if(strcasecmp(order->remotes[i].file, file) == 0) return (int)i;
    return -1;
}

static bool list_remotes(remote_order_t* order, const char* directory)
{
    DIR* dir = opendir(directory);
    if(!dir) return true;
    struct dirent* entry;
    bool ok = true;
    while(order->remote_count < REMOTE_ORDER_MAX_REMOTES && (entry = readdir(dir)))
    {
        const size_t n = strlen(entry->d_name);
        if(entry->d_type == DT_DIR || n <= 3U || n > ORDER_MAX_FILENAME ||
           strcasecmp(entry->d_name + n - 3U, ".ir") != 0) continue;
        char* file = strdup(entry->d_name);
        if(!file)
        {
            ok = false;
            break;
        }
        order->remotes[order->remote_count++] = (remote_order_remote_t){.file = file, .folder = REMOTE_ORDER_TOP_LEVEL};
    }
    closedir(dir);
    qsort(order->remotes, order->remote_count, sizeof(*order->remotes), compare_files);
    return ok;
}

/** Split a line into up to three tab-separated fields. */
static unsigned split(char* line, char** fields)
{
    line[strcspn(line, "\r\n")] = '\0';
    unsigned count = 0;
    fields[count++] = line;
    for(char* p = line; *p && count < 3U; ++p)
    {
        if(*p != '\t') continue;
        *p = '\0';
        fields[count++] = p + 1;
    }
    return count;
}

static void apply_file(remote_order_t* order, FILE* file, bool* placed, char* line)
{
    /* Folders first, so a remote can name a folder listed after it. */
    char* fields[3];
    while(fgets(line, ORDER_LINE_SIZE, file))
    {
        if(split(line, fields) == 2U && strcmp(fields[0], "folder") == 0 &&
           order->folder_count < REMOTE_ORDER_MAX_FOLDERS && remote_order_clean_name(fields[1]) &&
           remote_order_find_folder(order, fields[1]) < 0)
            snprintf(order->folders[order->folder_count++], REMOTE_ORDER_NAME_SIZE, "%.*s",
                     (int)REMOTE_ORDER_NAME_SIZE - 1, fields[1]);
    }
    bool folder_listed[REMOTE_ORDER_MAX_FOLDERS] = {0};
    rewind(file);
    while(fgets(line, ORDER_LINE_SIZE, file))
    {
        const unsigned count = split(line, fields);
        if(count == 2U && strcmp(fields[0], "folder") == 0)
        {
            remote_order_clean_name(fields[1]);
            const int folder = remote_order_find_folder(order, fields[1]);
            if(folder < 0 || folder_listed[folder]) continue;
            folder_listed[folder] = true;
            order->items[order->item_count++] = (remote_order_item_t){.folder = true, .index = (uint16_t)folder};
        }
        else if(count == 3U && strcmp(fields[0], "remote") == 0)
        {
            const int remote = find_remote(order, fields[2]);
            if(remote < 0 || placed[remote]) continue;
            placed[remote] = true;
            remote_order_clean_name(fields[1]);
            order->remotes[remote].folder = (int8_t)(fields[1][0] ? remote_order_find_folder(order, fields[1]) : -1);
            order->items[order->item_count++] = (remote_order_item_t){.folder = false, .index = (uint16_t)remote};
        }
        else if(count == 2U && strcmp(fields[0], "fav") == 0)
        {
            const int remote = find_remote(order, fields[1]);
            if(remote >= 0 && !order->remotes[remote].favourite)
            {
                order->remotes[remote].favourite = true;
                order->favourites[order->favourite_count++] = (uint16_t)remote;
            }
        }
    }
}

bool remote_order_load(remote_order_t* order, const char* directory)
{
    memset(order, 0, sizeof(*order));
    order->remotes = calloc(REMOTE_ORDER_MAX_REMOTES, sizeof(*order->remotes));
    order->items = calloc(REMOTE_ORDER_MAX_REMOTES + REMOTE_ORDER_MAX_FOLDERS, sizeof(*order->items));
    order->favourites = calloc(REMOTE_ORDER_MAX_REMOTES, sizeof(*order->favourites));
    bool* placed = calloc(REMOTE_ORDER_MAX_REMOTES, sizeof(*placed));
    char* line = malloc(ORDER_LINE_SIZE);
    bool ok = order->remotes && order->items && order->favourites && placed && line &&
              list_remotes(order, directory);
    if(ok)
    {
        char path[ORDER_PATH_SIZE];
        order_path(path, directory, ORDER_FILE);
        if(!file_exists(path)) order_path(path, directory, ORDER_BACKUP);
        FILE* file = fopen(path, "rb");
        if(file)
        {
            if(fgets(line, ORDER_LINE_SIZE, file) && strncmp(line, ORDER_HEADER, sizeof(ORDER_HEADER) - 1U) == 0)
                apply_file(order, file, placed, line);
            fclose(file);
        }
        for(unsigned i = 0; i < order->remote_count; ++i)
            if(!placed[i])
                order->items[order->item_count++] = (remote_order_item_t){.folder = false, .index = (uint16_t)i};
        for(unsigned i = 0; i < order->folder_count; ++i)
        {
            bool listed = false;
            for(unsigned j = 0; j < order->item_count && !listed; ++j)
                listed = order->items[j].folder && order->items[j].index == i;
            if(!listed) order->items[order->item_count++] = (remote_order_item_t){.folder = true, .index = (uint16_t)i};
        }
    }
    free(line);
    free(placed);
    if(!ok) remote_order_free(order);
    return ok;
}

void remote_order_free(remote_order_t* order)
{
    if(order->remotes)
        for(unsigned i = 0; i < order->remote_count; ++i) free(order->remotes[i].file);
    free(order->remotes);
    free(order->items);
    free(order->favourites);
    memset(order, 0, sizeof(*order));
}

bool remote_order_save(const remote_order_t* order, const char* directory)
{
    char path[ORDER_PATH_SIZE];
    char staged[ORDER_PATH_SIZE];
    char backup[ORDER_PATH_SIZE];
    order_path(path, directory, ORDER_FILE);
    order_path(staged, directory, ORDER_NEW);
    order_path(backup, directory, ORDER_BACKUP);

    FILE* out = fopen(staged, "wb");
    if(!out) return false;
    bool ok = fputs(ORDER_HEADER "\n", out) >= 0;
    for(unsigned i = 0; ok && i < order->item_count; ++i)
    {
        const remote_order_item_t* item = &order->items[i];
        if(item->folder)
            ok = fprintf(out, "folder\t%s\n", order->folders[item->index]) > 0;
        else
        {
            const remote_order_remote_t* remote = &order->remotes[item->index];
            ok = fprintf(out, "remote\t%s\t%s\n",
                         remote->folder >= 0 ? order->folders[remote->folder] : "", remote->file) > 0;
        }
    }
    for(unsigned i = 0; ok && i < order->favourite_count; ++i)
        ok = fprintf(out, "fav\t%s\n", order->remotes[order->favourites[i]].file) > 0;
    if(fclose(out) != 0) ok = false;
    if(!ok)
    {
        unlink(staged);
        return false;
    }

    /* FAT cannot rename onto an existing file: keep a backup until the new
     * file is in place, and fall back to it on the next load. */
    unlink(backup);
    if(file_exists(path) && rename(path, backup) != 0)
    {
        unlink(staged);
        return false;
    }
    if(rename(staged, path) != 0)
    {
        rename(backup, path);
        unlink(staged);
        return false;
    }
    unlink(backup);
    return true;
}

int remote_order_add_folder(remote_order_t* order, const char* name)
{
    if(remote_order_find_folder(order, name) >= 0) return -2;
    if(order->folder_count >= REMOTE_ORDER_MAX_FOLDERS) return -1;
    const unsigned folder = order->folder_count++;
    snprintf(order->folders[folder], REMOTE_ORDER_NAME_SIZE, "%s", name);
    order->items[order->item_count++] = (remote_order_item_t){.folder = true, .index = (uint16_t)folder};
    return (int)folder;
}

bool remote_order_rename_folder(remote_order_t* order, unsigned folder, const char* name)
{
    const int existing = remote_order_find_folder(order, name);
    if(folder >= order->folder_count || !*name || (existing >= 0 && existing != (int)folder)) return false;
    snprintf(order->folders[folder], REMOTE_ORDER_NAME_SIZE, "%s", name);
    return true;
}

void remote_order_delete_folder(remote_order_t* order, unsigned folder)
{
    if(folder >= order->folder_count) return;
    for(unsigned i = 0; i < order->remote_count; ++i)
    {
        if(order->remotes[i].folder == (int)folder) order->remotes[i].folder = REMOTE_ORDER_TOP_LEVEL;
        else if(order->remotes[i].folder > (int)folder) --order->remotes[i].folder;
    }
    unsigned out = 0;
    for(unsigned i = 0; i < order->item_count; ++i)
    {
        remote_order_item_t item = order->items[i];
        if(item.folder && item.index == folder) continue;
        if(item.folder && item.index > folder) --item.index;
        order->items[out++] = item;
    }
    order->item_count = out;
    memmove(order->folders[folder], order->folders[folder + 1U],
            (order->folder_count - folder - 1U) * REMOTE_ORDER_NAME_SIZE);
    --order->folder_count;
}

void remote_order_move_to(remote_order_t* order, unsigned remote, int folder)
{
    if(remote >= order->remote_count || folder >= (int)order->folder_count) return;
    order->remotes[remote].folder = (int8_t)(folder < 0 ? REMOTE_ORDER_TOP_LEVEL : folder);
    for(unsigned i = 0; i < order->item_count; ++i)
    {
        if(order->items[i].folder || order->items[i].index != remote) continue;
        const remote_order_item_t item = order->items[i];
        memmove(&order->items[i], &order->items[i + 1U], (order->item_count - i - 1U) * sizeof(item));
        order->items[order->item_count - 1U] = item;
        break;
    }
}

void remote_order_set_favourite(remote_order_t* order, unsigned remote, bool favourite)
{
    if(remote >= order->remote_count || order->remotes[remote].favourite == favourite) return;
    order->remotes[remote].favourite = favourite;
    if(favourite)
    {
        order->favourites[order->favourite_count++] = (uint16_t)remote;
        return;
    }
    for(unsigned i = 0; i < order->favourite_count; ++i)
    {
        if(order->favourites[i] != remote) continue;
        memmove(&order->favourites[i], &order->favourites[i + 1U],
                (order->favourite_count - i - 1U) * sizeof(*order->favourites));
        --order->favourite_count;
        break;
    }
}

void remote_order_swap_items(remote_order_t* order, unsigned a, unsigned b)
{
    if(a >= order->item_count || b >= order->item_count) return;
    const remote_order_item_t item = order->items[a];
    order->items[a] = order->items[b];
    order->items[b] = item;
}

void remote_order_swap_favourites(remote_order_t* order, unsigned a, unsigned b)
{
    if(a >= order->favourite_count || b >= order->favourite_count) return;
    const uint16_t remote = order->favourites[a];
    order->favourites[a] = order->favourites[b];
    order->favourites[b] = remote;
}
