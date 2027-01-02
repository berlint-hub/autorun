/* Copyright 2027 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * The settings' small files, written to the card behind the program's back.
 *
 * The menu is worked by the thread that shows the game's picture, and a change
 * is a new file, the old one's removal and a new name, for the changes' list
 * and for the settings' file both: 50 ms and more of the card's time on the
 * console, in which the game stood still. So a text that is to be written is
 * kept here, and the runtime's own thread (carafeSettingsTick) writes it when
 * nothing has come after it for a moment. Until the card has it, whoever reads
 * the file through here gets the kept text.
 *
 * Before that thread's first step and after its last there is nobody to write
 * later, and each write goes straight to the card as it always did.
 */
#ifndef WINE_NX_CARAFE_STORE_H
#define WINE_NX_CARAFE_STORE_H

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define STORE_FILES 8
#define STORE_PATH 768
#define STORE_QUIET 3       /* steps of the thread without a change, before it is written */
#define STORE_LATEST 20     /* and after so many it is, whatever comes */
#define STORE_TRIES 3

typedef struct {
    char path[STORE_PATH];  /* "" where nothing is kept */
    char* text;             /* NULL to have no such file */
    unsigned int change;    /* grows by every one: whether what was written is still the newest */
    int quiet, age, failed;
} StoreFile;

static StoreFile g_store[STORE_FILES];
static bool g_store_behind;
/* The first is held for the table alone and never while the card works, the
 * second by who writes what the table has; taken in the order card, table. */
static pthread_mutex_t g_store_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_store_card = PTHREAD_MUTEX_INITIALIZER;

static char* storeCardRead(const char* path, size_t limit) {
    FILE* file = fopen(path, "rb");
    if (file == NULL) {
        return NULL;
    }
    char* text = malloc(limit + 1);
    if (text == NULL) {
        fclose(file);
        return NULL;
    }
    size_t got = fread(text, 1, limit, file);
    bool failed = ferror(file) != 0;
    fclose(file);
    if (failed) {
        free(text);
        return NULL;
    }
    text[got] = '\0';
    return text;
}

static bool storeCardWrite(const char* path, const char* text) {
    if (text == NULL) {
        struct stat st;
        remove(path);
        return stat(path, &st) != 0;
    }
    ensureParentDir(path);
    char temp[STORE_PATH + 8];
    snprintf(temp, sizeof(temp), "%s.new", path);
    FILE* file = fopen(temp, "wb");
    if (file == NULL) {
        return false;
    }
    size_t length = strlen(text);
    bool ok = fwrite(text, 1, length, file) == length;
    ok = fclose(file) == 0 && ok;
    if (!ok) {
        remove(temp);
        return false;
    }
    remove(path);
    return rename(temp, path) == 0;
}

static StoreFile* storeFind(const char* path) {
    for (int i = 0; i < STORE_FILES; i++) {
        if (strcmp(g_store[i].path, path) == 0) {
            return &g_store[i];
        }
    }
    return NULL;
}

static void storeForget(StoreFile* kept) {
    free(kept->text);
    kept->text = NULL;
    kept->path[0] = '\0';
}

/* Whether the file is kept here, and then its text, NULL for one that is to
 * go. The caller frees it. */
static bool storeKept(const char* path, char** text, bool* there) {
    pthread_mutex_lock(&g_store_lock);
    StoreFile* kept = storeFind(path);
    if (kept != NULL) {
        *there = kept->text != NULL;
        if (text != NULL) {
            *text = kept->text != NULL ? strdup(kept->text) : NULL;
        }
    }
    pthread_mutex_unlock(&g_store_lock);
    return kept != NULL;
}

static char* storeRead(const char* path, size_t limit) {
    char* text = NULL;
    bool there;
    return storeKept(path, &text, &there) ? text : storeCardRead(path, limit);
}

static bool storeExists(const char* path) {
    struct stat st;
    bool there;
    return storeKept(path, NULL, &there) ? there : stat(path, &st) == 0;
}

static int storeFlush(bool all);

/* NULL for no such file. */
static bool storeWrite(const char* path, const char* text) {
    if (path[0] == '\0' || strlen(path) >= STORE_PATH) {
        return false;
    }
    char* copy = text != NULL ? strdup(text) : NULL;
    pthread_mutex_lock(&g_store_lock);
    bool behind = g_store_behind;
    StoreFile* kept = storeFind(path);
    if (text != NULL && copy == NULL) {
        /* No memory for it: it goes to the card itself, with nothing older after it. */
        if (kept != NULL) {
            storeForget(kept);
            kept = NULL;
        }
    } else {
        if (kept == NULL && behind && (kept = storeFind("")) != NULL) {
            snprintf(kept->path, sizeof(kept->path), "%s", path);
            kept->age = 0;
        }
        if (kept != NULL) {
            free(kept->text);
            kept->text = copy;
            kept->change++;
            kept->quiet = 0;
            kept->failed = 0;
            copy = NULL;
        }
    }
    pthread_mutex_unlock(&g_store_lock);
    free(copy);
    if (kept != NULL) {
        return behind || storeFlush(true) == 0;
    }
    pthread_mutex_lock(&g_store_card);
    bool ok = storeCardWrite(path, text);
    pthread_mutex_unlock(&g_store_card);
    return ok;
}

/* Writes what is kept: what has been left alone for a while, or all of it.
 * Returns how many files the card would not take. */
static int storeFlush(bool all) {
    int lost = 0;
    pthread_mutex_lock(&g_store_card);
    for (int i = 0; i < STORE_FILES; i++) {
        StoreFile* kept = &g_store[i];
        char path[STORE_PATH];
        char* text = NULL;
        pthread_mutex_lock(&g_store_lock);
        bool due = kept->path[0] != '\0';
        if (due && !all) {
            kept->quiet++;
            kept->age++;
            due = kept->quiet >= STORE_QUIET || kept->age >= STORE_LATEST;
        }
        unsigned int change = kept->change;
        bool gone = kept->text == NULL;
        if (due) {
            memcpy(path, kept->path, sizeof(path));
            if (!gone && (text = strdup(kept->text)) == NULL) {
                due = false;
            }
        }
        pthread_mutex_unlock(&g_store_lock);
        if (!due) {
            continue;
        }
        bool ok = storeCardWrite(path, text);
        free(text);
        /* Kept until here, as the card has no whole file while it is written. */
        pthread_mutex_lock(&g_store_lock);
        if (kept->change == change) {
            if (ok || ++kept->failed >= STORE_TRIES) {
                lost += !ok;
                storeForget(kept);
            }
        }
        kept->age = 0;
        pthread_mutex_unlock(&g_store_lock);
    }
    pthread_mutex_unlock(&g_store_card);
    return lost;
}

/* Whether anything waits for the card. */
static bool storeKeeps(void) {
    bool keeps = false;
    pthread_mutex_lock(&g_store_lock);
    for (int i = 0; i < STORE_FILES; i++) {
        keeps |= g_store[i].path[0] != '\0';
    }
    pthread_mutex_unlock(&g_store_lock);
    return keeps;
}

/* Whether there is somebody who writes later. */
static void storeBehind(bool behind) {
    pthread_mutex_lock(&g_store_lock);
    g_store_behind = behind;
    pthread_mutex_unlock(&g_store_lock);
}

#endif
