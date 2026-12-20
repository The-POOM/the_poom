// SPDX-License-Identifier: MIT
// Copyright (c) 2026 THE POOM

/**
 * @file menu_remote_order.h
 * @brief Display order, folders and favourites for Remote Suite remotes.
 *
 * The organisation lives in one small text file beside the remotes. Remote
 * files are never renamed or moved: a missing or damaged order file only
 * returns the list to alphabetical order.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define REMOTE_ORDER_MAX_REMOTES 256U
#define REMOTE_ORDER_MAX_FOLDERS 16U
#define REMOTE_ORDER_NAME_SIZE 21U
#define REMOTE_ORDER_TOP_LEVEL (-1)

typedef struct
{
    char* file;      /**< File name in the remote directory, including ".ir". */
    int8_t folder;   /**< Folder index, or REMOTE_ORDER_TOP_LEVEL. */
    bool favourite;
} remote_order_remote_t;

typedef struct
{
    bool folder;     /**< True for a folder, false for a remote. */
    uint16_t index;  /**< Index into folders or remotes. */
} remote_order_item_t;

typedef struct
{
    remote_order_remote_t* remotes;
    unsigned remote_count;
    char folders[REMOTE_ORDER_MAX_FOLDERS][REMOTE_ORDER_NAME_SIZE];
    unsigned folder_count;
    remote_order_item_t* items;  /**< Every folder and remote in display order. */
    unsigned item_count;
    uint16_t* favourites;        /**< Favourite remotes in display order. */
    unsigned favourite_count;
} remote_order_t;

/** Read the remotes in a directory and apply its order file.
 * @return false only when memory runs out; a missing directory is empty. */
bool remote_order_load(remote_order_t* order, const char* directory);

/** Release memory held by a loaded order. */
void remote_order_free(remote_order_t* order);

/** Write the order file. Remote files are not touched. */
bool remote_order_save(const remote_order_t* order, const char* directory);

/** Clean a folder name in place. @return false if nothing usable is left. */
bool remote_order_clean_name(char* name);

/** Find a folder by name, ignoring case. @return its index or -1. */
int remote_order_find_folder(const remote_order_t* order, const char* name);

/** Add a folder at the end of the top level.
 * @return its index, -1 when the folder limit is reached, -2 if the name is used. */
int remote_order_add_folder(remote_order_t* order, const char* name);

/** Rename a folder. @return false if the name is empty or used by another folder. */
bool remote_order_rename_folder(remote_order_t* order, unsigned folder, const char* name);

/** Delete a folder; its remotes move to the top level, in place. */
void remote_order_delete_folder(remote_order_t* order, unsigned folder);

/** Put a remote in a folder (or the top level) at the end of that list. */
void remote_order_move_to(remote_order_t* order, unsigned remote, int folder);

/** Add or remove a favourite; a new favourite goes last. */
void remote_order_set_favourite(remote_order_t* order, unsigned remote, bool favourite);

/** Swap two entries of the display order. */
void remote_order_swap_items(remote_order_t* order, unsigned a, unsigned b);

/** Swap two entries of the favourites order. */
void remote_order_swap_favourites(remote_order_t* order, unsigned a, unsigned b);
