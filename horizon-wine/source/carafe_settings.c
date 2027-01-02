#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <switch.h>

#include "carafe_overlay.h"
#include "carafe_registry.h"
#include "carafe_settings.h"
#include "fex_options.h"
#include "input_profile.h"
#include "launcher_settings.h"

#define MENU_FILE "/carafe/menu.txt"
#define MENU_LIMIT (1024 * 1024)
#define CHANGES_DIR "sdmc:/switch/wine/carafe"
#define RUNTIME_ROOT "sdmc:/switch/wine"
#define ARGV_SIZE 2048
#define PATH_SIZE 768
#define FILE_LIMIT (64 * 1024)
#define KEY_SIZE 64
#define MAX_CHANGES 512
#define MAX_SECTIONS 8
#define MAX_SETTINGS 320
#define MAX_GROUPS 32
#define MAX_PAGES 12
#define MAX_ROWS 96
#define MAX_PRESETS 8
#define MAX_SETS 32
#define MAX_SUGGESTS 48
#define MAX_KEYS 192
#define MAX_PADS 32
#define MAX_VALUES 24
#define FIELDS 16
#define TRIAL_SECONDS 300

typedef struct {
    CarafeFile file;
    char key[KEY_SIZE];
    char value[CARAFE_VALUE_SIZE];
} Change;

typedef struct {
    char when[2][96];
} PendingWhen;

const char* const carafe_source_names[CARAFE_SOURCES] = {
    "A", "B", "X", "Y", "L", "R", "ZL", "ZR", "PLUS", "MINUS", "STICKL", "STICKR",
    "UP", "DOWN", "LEFT", "RIGHT", "LUP", "LDOWN", "LLEFT", "LRIGHT", "RUP", "RDOWN", "RLEFT", "RRIGHT",
};

static const char* const FILE_NAMES[CarafeFileCount] = { "program", "keys", "box64" };
static const char* const FILE_SUFFIXES[CarafeFileCount] = { ".wine-nx.txt", ".keys.txt", ".box64.txt" };

extern struct input_profile wine_nx_input_profile;
extern int wine_nx_swkbd_auto_enabled;
extern void wine_nx_input_profile_set(const struct input_profile* profile) __attribute__((weak));
extern void wine_nx_graphics_configure(int frame_limit, int vsync) __attribute__((weak));
extern void wine_nx_audio_profile_choose(const char* value) __attribute__((weak));
/* Low latency (low_latency.c): read at each OpenGL frame. */
extern int wine_nx_low_latency __attribute__((weak));
/* Automatic refresh rate (saltynx.c): read ten times a second. */
extern int wine_nx_auto_refresh __attribute__((weak));
/* Frame generation (framegen.c) for every program, and OpenGL's own for when
 * its frames cannot go there (winnx_opengl.c): read at each frame. */
extern void wine_nx_gl_framegen_configure(int mode) __attribute__((weak));
extern void wine_nx_framegen_configure(int mode) __attribute__((weak));
extern void wine_nx_framegen_blur_configure(int strength) __attribute__((weak));
extern void wine_nx_framegen_depth_configure(int on) __attribute__((weak));
extern void wine_nx_framegen_depth_adjust(int what, int value) __attribute__((weak));
extern void wine_nx_scanlines_configure(int strength, int coarse) __attribute__((weak));
extern void wine_nx_film_grain_configure(int strength) __attribute__((weak));
extern void wine_nx_vignette_configure(int strength) __attribute__((weak));
extern void wine_nx_round_corners_configure(int size) __attribute__((weak));
/* Ambient occlusion (runtime.c), read at each frame, and whether the game began with it. */
extern int wine_nx_ambient_occlusion __attribute__((weak));
extern int wine_nx_ambient_occlusion_view __attribute__((weak));
extern int wine_nx_ambient_occlusion_began __attribute__((weak));
extern int wine_nx_bloom __attribute__((weak));    /* likewise: 0 off to 3 strong */
extern int wine_nx_clarity __attribute__((weak));
extern int wine_nx_bump_mapping __attribute__((weak));    /* likewise */
extern int wine_nx_trails __attribute__((weak));
extern int wine_nx_sharpness_by_depth __attribute__((weak));
extern int wine_nx_sharpness_by_depth_began __attribute__((weak));
extern void wine_nx_sharpness_configure(float sharpness) __attribute__((weak));
extern void wine_nx_gl_sharpness_configure(float sharpness) __attribute__((weak));
extern int wine_nx_distance_fog __attribute__((weak));
extern int wine_nx_distance_fog_began __attribute__((weak));
extern int wine_nx_gl_no_finish __attribute__((weak));    /* read at each glFinish */
extern int wine_nx_framegen_active(void) __attribute__((weak));
extern unsigned int wine_nx_vk_presents __attribute__((weak));
extern void wine_nx_request_quit(const char* why) __attribute__((weak));

static bool g_controls_due; /* the next step writes what is kept and then has the game follow it */
static pthread_mutex_t g_tick_lock = PTHREAD_MUTEX_INITIALIZER;
static Change g_changes[MAX_CHANGES];
static int g_change_count;
static bool g_changes_loaded;
static char* g_start_changes;
static bool g_restart;
static bool g_trial_active;
static u64 g_start_tick;
static bool g_trial_done;
static bool g_trial_tick_cleared;
static char* g_effective[CarafeFileCount];
static char* g_snapshot_disk[CarafeFileCount];
static int g_swkbd_auto_fallback = 1;

static void note(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

static void note(const char* fmt, ...) {
    char line[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    carafeOverlayLog(line);
}

static void ensureParentDir(const char* path) {
    char buf[PATH_SIZE];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(buf)) {
        return;
    }
    memcpy(buf, path, len + 1);
    char* slash = strrchr(buf, '/');
    if (slash == NULL) {
        return;
    }
    *slash = '\0';
    for (char* p = buf; *p != '\0'; p++) {
        if (*p == '/' && p != buf && p[-1] != ':') {
            *p = '\0';
            mkdir(buf, 0777);
            *p = '/';
        }
    }
    mkdir(buf, 0777);
}

#include "carafe_store.h"

static bool programFilePath(const char* name, char* out, size_t size) {
    char dir[PATH_SIZE];
    if (carafeOverlayProgramDir != NULL && carafeOverlayProgramDir(dir, sizeof(dir))) {
        int written = snprintf(out, size, "%s/%s", dir, name);
        return written > 0 && (size_t)written < size;
    }
    u64 program_id = 0;
    svcGetInfo(&program_id, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0);
    mkdir("sdmc:/switch", 0777);
    mkdir("sdmc:/switch/wine", 0777);
    mkdir(CHANGES_DIR, 0777);
    snprintf(dir, sizeof(dir), "%s/%016lx", CHANGES_DIR, program_id);
    mkdir(dir, 0777);
    int written = snprintf(out, size, "%s/%s", dir, name);
    return written > 0 && (size_t)written < size;
}

static CarafeLanguage languageOf(SetLanguage set) {
    switch (set) {
    case SetLanguage_RU:
        return CarafeLanguageRu;
    case SetLanguage_ZHCN:
    case SetLanguage_ZHHANS:
        return CarafeLanguageZhHans;
    case SetLanguage_JA:
        return CarafeLanguageJa;
    case SetLanguage_KO:
        return CarafeLanguageKo;
    case SetLanguage_ZHTW:
    case SetLanguage_ZHHANT:
        return CarafeLanguageZhHant;
    case SetLanguage_FR:
        return CarafeLanguageFr;
    case SetLanguage_FRCA:
        return CarafeLanguageFrCa;
    case SetLanguage_DE:
        return CarafeLanguageDe;
    case SetLanguage_IT:
        return CarafeLanguageIt;
    case SetLanguage_ES:
        return CarafeLanguageEs;
    case SetLanguage_ES419:
        return CarafeLanguageEs419;
    case SetLanguage_NL:
        return CarafeLanguageNl;
    case SetLanguage_PT:
        return CarafeLanguagePt;
    case SetLanguage_PTBR:
        return CarafeLanguagePtBr;
    default:
        return CarafeLanguageEn;
    }
}

CarafeLanguage carafeLanguage(void) {
    static int language = -1;
    if (language >= 0) {
        return (CarafeLanguage)language;
    }
    language = CarafeLanguageEn;
    if (R_FAILED(setInitialize())) {
        return (CarafeLanguage)language;
    }
    u64 code = 0;
    SetLanguage set = SetLanguage_ENUS;
    if (R_SUCCEEDED(setGetSystemLanguage(&code)) && R_SUCCEEDED(setMakeLanguage(code, &set))) {
        language = languageOf(set);
    }
    setExit();
    return (CarafeLanguage)language;
}

const char* carafeWindowsLocale(void) {
    static const char* const locales[CarafeLanguageCount] = {
        [CarafeLanguageRu] = "ru-RU",
        [CarafeLanguageEn] = "en-US",
        [CarafeLanguageZhHans] = "zh-CN",
        [CarafeLanguageJa] = "ja-JP",
        [CarafeLanguageKo] = "ko-KR",
        [CarafeLanguageZhHant] = "zh-TW",
        [CarafeLanguageFr] = "fr-FR",
        [CarafeLanguageFrCa] = "fr-CA",
        [CarafeLanguageDe] = "de-DE",
        [CarafeLanguageIt] = "it-IT",
        [CarafeLanguageEs] = "es-ES",
        [CarafeLanguageEs419] = "es-MX",
        [CarafeLanguageNl] = "nl-NL",
        [CarafeLanguagePt] = "pt-PT",
        [CarafeLanguagePtBr] = "pt-BR",
    };
    return locales[carafeLanguage()];
}

int carafePluralForm(int count) {
    switch (carafeLanguage()) {
    case CarafeLanguageRu:
        return count % 10 == 1 && count % 100 != 11 ? 0
            : count % 10 >= 2 && count % 10 <= 4 && (count % 100 < 12 || count % 100 > 14) ? 1
                                                                                           : 2;
    case CarafeLanguageJa:
    case CarafeLanguageKo:
    case CarafeLanguageZhHans:
    case CarafeLanguageZhHant:
        return 0;
    case CarafeLanguageFr:
    case CarafeLanguageFrCa:
    case CarafeLanguagePtBr:
        return count == 0 || count == 1 ? 0 : 1;
    default:
        return count == 1 ? 0 : 1;
    }
}

const char* carafeText(const char* const texts[CARAFE_TEXTS]) {
    return texts[0][0] != '\0' ? texts[0] : texts[1];
}

bool carafeGameArgv(char* out, size_t size) {
    if (carafeOverlayProgramTarget != NULL && carafeOverlayProgramTarget(out, size)) {
        char quoted[ARGV_SIZE];
        int written = snprintf(quoted, sizeof(quoted), "\"%s\"", out);
        if (written > 0 && (size_t)written < size) {
            snprintf(out, size, "%s", quoted);
            return true;
        }
    }
    if (!carafeOverlayReadRomfsText("/carafe/argv", out, size)) {
        return false;
    }
    out[strcspn(out, "\r\n")] = '\0';
    return out[0] != '\0';
}

static bool gameTarget(char* out, size_t size) {
    if (carafeOverlayProgramTarget != NULL && carafeOverlayProgramTarget(out, size)) {
        return true;
    }
    char argv[ARGV_SIZE];
    if (!carafeGameArgv(argv, sizeof(argv))) {
        return false;
    }
    char* open = strchr(argv, '"');
    char* close = open != NULL ? strchr(open + 1, '"') : NULL;
    if (close == NULL || (size_t)(close - open - 1) >= size) {
        return false;
    }
    snprintf(out, size, "%.*s", (int)(close - open - 1), open + 1);
    return true;
}

static bool filePath(CarafeFile file, char* out, size_t size) {
    char target[PATH_SIZE];
    if (!gameTarget(target, sizeof(target))) {
        return false;
    }
    if (target[0] != '\0' && target[1] == ':') {
        return false;
    }
    if (file == CarafeFileProgram) {
        return launcher_program_settings_path(RUNTIME_ROOT, target, out, size) != 0;
    }
    if (file == CarafeFileKeys && launcher_settings_on_usb(target)) {
        return launcher_program_settings_path(RUNTIME_ROOT, target, out, size) != 0;
    }
    size_t length = strlen(target);
    if (length < 4 || strcasecmp(target + length - 4, ".exe") != 0) {
        return false;
    }
    int written = snprintf(out, size, "%.*s%s", (int)(length - 4), target, FILE_SUFFIXES[file]);
    return written > 0 && (size_t)written < size;
}

/* These go by what the card is still to get (carafe_store.h). */
static char* readWhole(const char* path, size_t limit) {
    return storeRead(path, limit);
}

static bool writeWhole(const char* path, const char* text) {
    return storeWrite(path, text);
}

static void removeWhole(const char* path) {
    storeWrite(path, NULL);
}

/* The text of a settings file about to be written again with a change in it.
 * False where there is a file and it could not be read (the game has left no
 * memory, the card had an error): written then, it would hold nothing but the
 * change. */
static bool readForChange(const char* path, char** text) {
    *text = readWhole(path, FILE_LIMIT);
    if (*text == NULL && storeExists(path)) {
        note("[CARAFE] settings: %s could not be read, left as it is", path);
        return false;
    }
    return true;
}

static char* romfsText(CarafeFile file) {
    char path[PATH_SIZE];
    if (!filePath(file, path, sizeof(path)) || strncmp(path, "sdmc:", 5) != 0) {
        return NULL;
    }
    size_t size = 0;
    char* data = carafeOverlayReadRomfsFile(path + 5, FILE_LIMIT, &size);
    if (data == NULL) {
        return NULL;
    }
    char* text = realloc(data, size + 1);
    if (text == NULL) {
        free(data);
        return NULL;
    }
    text[size] = '\0';
    return text;
}

static bool lineKey(const char* line, size_t length, const char* key, const char** value, size_t* value_length) {
    size_t p = 0;
    size_t key_length = strlen(key);
    while (p < length && (line[p] == ' ' || line[p] == '\t')) {
        p++;
    }
    if (length - p < key_length || strncasecmp(line + p, key, key_length) != 0) {
        return false;
    }
    p += key_length;
    while (p < length && (line[p] == ' ' || line[p] == '\t')) {
        p++;
    }
    if (p >= length || line[p] != '=') {
        return false;
    }
    p++;
    while (p < length && (line[p] == ' ' || line[p] == '\t')) {
        p++;
    }
    size_t end = length;
    while (end > p && (line[end - 1] == ' ' || line[end - 1] == '\t' || line[end - 1] == '\r')) {
        end--;
    }
    *value = line + p;
    *value_length = end - p;
    return true;
}

static bool textValue(const char* text, const char* key, char* out, size_t size) {
    if (text == NULL) {
        return false;
    }
    const char* line = text;
    while (*line != '\0') {
        const char* end = strchr(line, '\n');
        size_t length = end != NULL ? (size_t)(end - line) : strlen(line);
        const char* value = NULL;
        size_t value_length = 0;
        if (lineKey(line, length, key, &value, &value_length)) {
            snprintf(out, size, "%.*s", (int)value_length, value);
            return true;
        }
        if (end == NULL) {
            break;
        }
        line = end + 1;
    }
    return false;
}

static char* textSet(const char* text, const char* key, const char* value) {
    size_t length = text != NULL ? strlen(text) : 0;
    size_t room = length + strlen(key) + (value != NULL ? strlen(value) : 0) + 8;
    char* out = malloc(room);
    if (out == NULL) {
        return NULL;
    }
    size_t used = 0;
    bool placed = false;
    const char* line = text != NULL ? text : "";
    while (*line != '\0') {
        const char* end = strchr(line, '\n');
        size_t line_length = end != NULL ? (size_t)(end - line) : strlen(line);
        const char* found = NULL;
        size_t found_length = 0;
        if (lineKey(line, line_length, key, &found, &found_length)) {
            if (value != NULL && !placed) {
                used += (size_t)snprintf(out + used, room - used, "%s=%s\n", key, value);
            }
            placed = true;
        } else {
            memcpy(out + used, line, line_length);
            used += line_length;
            out[used++] = '\n';
        }
        if (end == NULL) {
            break;
        }
        line = end + 1;
    }
    if (!placed && value != NULL) {
        used += (size_t)snprintf(out + used, room - used, "%s=%s\n", key, value);
    }
    out[used] = '\0';
    return out;
}

static bool fileFromName(const char* name, CarafeFile* file) {
    for (int i = 0; i < CarafeFileCount; i++) {
        if (strcmp(name, FILE_NAMES[i]) == 0) {
            *file = (CarafeFile)i;
            return true;
        }
    }
    return false;
}

static int parseChangesText(const char* text, Change* out, int max_changes) {
    int count = 0;
    if (text == NULL || strncmp(text, "carafe-changes\t1", 16) != 0) {
        return 0;
    }
    const char* line = strchr(text, '\n');
    while (line != NULL && *++line != '\0' && count < max_changes) {
        const char* end = strchr(line, '\n');
        size_t length = end != NULL ? (size_t)(end - line) : strlen(line);
        char copy[KEY_SIZE + CARAFE_VALUE_SIZE + 16];
        snprintf(copy, sizeof(copy), "%.*s", (int)(length < sizeof(copy) ? length : sizeof(copy) - 1), line);
        copy[strcspn(copy, "\r")] = '\0';
        char* key = strchr(copy, '\t');
        char* value = key != NULL ? strchr(key + 1, '\t') : NULL;
        CarafeFile file;
        if (value != NULL) {
            *key++ = '\0';
            *value++ = '\0';
            if (fileFromName(copy, &file) && key[0] != '\0') {
                Change* change = &out[count++];
                change->file = file;
                snprintf(change->key, sizeof(change->key), "%s", key);
                snprintf(change->value, sizeof(change->value), "%s", value);
            }
        }
        line = end;
    }
    return count;
}

static void parseChanges(const char* text) {
    g_change_count = parseChangesText(text, g_changes, MAX_CHANGES);
}

static void loadChanges(void) {
    if (__atomic_load_n(&g_changes_loaded, __ATOMIC_ACQUIRE)) {
        return;
    }
    char path[PATH_SIZE];
    if (programFilePath("changes.txt", path, sizeof(path))) {
        char* text = readWhole(path, FILE_LIMIT);
        parseChanges(text);
        free(text);
    }
    __atomic_store_n(&g_changes_loaded, true, __ATOMIC_RELEASE);
}

static Change* findChange(CarafeFile file, const char* key) {
    for (int i = 0; i < g_change_count; i++) {
        if (g_changes[i].file == file && strcasecmp(g_changes[i].key, key) == 0) {
            return &g_changes[i];
        }
    }
    return NULL;
}

static void removeChange(CarafeFile file, const char* key) {
    for (int i = 0; i < g_change_count; i++) {
        if (g_changes[i].file == file && strcasecmp(g_changes[i].key, key) == 0) {
            if (i + 1 < g_change_count) {
                memmove(&g_changes[i], &g_changes[i + 1], (size_t)(g_change_count - i - 1) * sizeof(Change));
            }
            g_change_count--;
            return;
        }
    }
}

static bool recordChange(CarafeFile file, const char* key, const char* value) {
    Change* change = findChange(file, key);
    if (change == NULL) {
        if (g_change_count >= MAX_CHANGES) {
            return false;
        }
        change = &g_changes[g_change_count++];
        change->file = file;
        snprintf(change->key, sizeof(change->key), "%s", key);
    }
    snprintf(change->value, sizeof(change->value), "%s", value);
    return true;
}

static char* changesTextOf(const Change* changes, int count) {
    size_t room = 32 + (size_t)count * (KEY_SIZE + CARAFE_VALUE_SIZE + 16);
    char* text = malloc(room);
    if (text == NULL) {
        return NULL;
    }
    size_t used = (size_t)snprintf(text, room, "carafe-changes\t1\n");
    for (int i = 0; i < count; i++) {
        used += (size_t)snprintf(text + used, room - used, "%s\t%s\t%s\n", FILE_NAMES[changes[i].file],
            changes[i].key, changes[i].value);
    }
    return text;
}

bool carafeSaveChanges(void) {
    char path[PATH_SIZE];
    if (!programFilePath("changes.txt", path, sizeof(path))) {
        return false;
    }
    if (g_change_count == 0) {
        removeWhole(path);
        return true;
    }
    char* text = changesTextOf(g_changes, g_change_count);
    bool ok = text != NULL && writeWhole(path, text);
    free(text);
    return ok;
}

bool carafeReadChangesText(char* out, size_t size) {
    char path[PATH_SIZE];
    if (!programFilePath("changes.txt", path, sizeof(path))) {
        return false;
    }
    char* text = readWhole(path, FILE_LIMIT);
    if (text == NULL) {
        return false;
    }
    snprintf(out, size, "%s", text);
    free(text);
    return true;
}

bool carafeWriteChangesText(const char* text) {
    char path[PATH_SIZE];
    if (!programFilePath("changes.txt", path, sizeof(path))) {
        return false;
    }
    __atomic_store_n(&g_changes_loaded, false, __ATOMIC_RELEASE);
    if (text == NULL || text[0] == '\0') {
        removeWhole(path);
        return true;
    }
    return writeWhole(path, text);
}

bool carafeChangesExist(void) {
    char path[PATH_SIZE];
    if (!programFilePath("changes.txt", path, sizeof(path))) {
        return false;
    }
    return storeExists(path);
}

static char* mergedText(CarafeFile file, const char* base) {
    char* text = strdup(base != NULL ? base : "");
    for (int i = 0; text != NULL && i < g_change_count; i++) {
        if (g_changes[i].file != file) {
            continue;
        }
        char* next = textSet(text, g_changes[i].key, strcmp(g_changes[i].value, "-") == 0 ? NULL : g_changes[i].value);
        free(text);
        text = next;
    }
    return text;
}

/* Write a single key=value directly into a program's disk file, preserving unrelated Launcher keys. */
static bool applyOneKeyToDisk(CarafeFile file, const char* key, const char* value) {
    char path[PATH_SIZE];
    if (!filePath(file, path, sizeof(path))) {
        return false;
    }
    char* disk;
    if (!readForChange(path, &disk)) {
        return false;
    }
    const char* val = (value == NULL || strcmp(value, "-") == 0) ? NULL : value;
    char* updated = textSet(disk, key, val);
    free(disk);
    if (updated == NULL) {
        return false;
    }
    bool ok = true;
    if (updated[0] == '\0') {
        removeWhole(path);
    } else {
        ok = writeWhole(path, updated);
    }
    free(updated);
    /* If a keys.txt setting was previously overridden inside .wine-nx.txt by Launcher, clear that duplicate so keys.txt wins cleanly. */
    if (file == CarafeFileKeys) {
        char prog_path[PATH_SIZE];
        if (filePath(CarafeFileProgram, prog_path, sizeof(prog_path)) && strcmp(prog_path, path) != 0) {
            char* prog = readWhole(prog_path, FILE_LIMIT);
            if (prog != NULL) {
                char dummy[CARAFE_VALUE_SIZE];
                if (textValue(prog, key, dummy, sizeof(dummy))) {
                    char* trimmed = textSet(prog, key, NULL);
                    if (trimmed != NULL) {
                        if (trimmed[0] == '\0') {
                            removeWhole(prog_path);
                        } else {
                            writeWhole(prog_path, trimmed);
                        }
                        free(trimmed);
                    }
                }
                free(prog);
            }
        }
    }
    return ok;
}

static void applyPendingArrayToDisk(void) {
    for (int f = 0; f < CarafeFileCount; f++) {
        bool touched = false;
        for (int i = 0; i < g_change_count; i++) {
            if (g_changes[i].file == (CarafeFile)f) {
                touched = true;
                break;
            }
        }
        if (!touched) {
            continue;
        }
        char path[PATH_SIZE];
        if (!filePath((CarafeFile)f, path, sizeof(path))) {
            continue;
        }
        char* base;
        if (!readForChange(path, &base)) {
            continue;
        }
        char* merged = mergedText((CarafeFile)f, base);
        free(base);
        if (merged != NULL) {
            if (merged[0] == '\0') {
                removeWhole(path);
            } else {
                writeWhole(path, merged);
            }
            free(merged);
        }
        if ((CarafeFile)f == CarafeFileKeys) {
            char prog_path[PATH_SIZE];
            if (filePath(CarafeFileProgram, prog_path, sizeof(prog_path)) && strcmp(prog_path, path) != 0) {
                char* prog = readWhole(prog_path, FILE_LIMIT);
                if (prog != NULL) {
                    bool prog_changed = false;
                    for (int i = 0; i < g_change_count; i++) {
                        if (g_changes[i].file != CarafeFileKeys) {
                            continue;
                        }
                        char dummy[CARAFE_VALUE_SIZE];
                        if (textValue(prog, g_changes[i].key, dummy, sizeof(dummy))) {
                            char* trimmed = textSet(prog, g_changes[i].key, NULL);
                            if (trimmed != NULL) {
                                free(prog);
                                prog = trimmed;
                                prog_changed = true;
                            }
                        }
                    }
                    if (prog_changed) {
                        if (prog[0] == '\0') {
                            removeWhole(prog_path);
                        } else {
                            writeWhole(prog_path, prog);
                        }
                    }
                    free(prog);
                }
            }
        }
    }
}

static void volatilePath(const char* name, char* out, size_t size) {
    programFilePath(name, out, size);
}

static char* programText(void) {
    char path[PATH_SIZE];
    if (!filePath(CarafeFileProgram, path, sizeof(path))) {
        return NULL;
    }
    char* text = readWhole(path, FILE_LIMIT);
    return text != NULL ? text : romfsText(CarafeFileProgram);
}

/* The runtime has read the program's settings together with the shared ones
 * (runtime.c); the file is only asked where there is no such runtime. */
int wine_nx_program_profiling(void) __attribute__((weak));
int wine_nx_program_orchestrating(void) __attribute__((weak));

bool carafeMeasuring(void) {
    if (wine_nx_program_profiling) {
        return wine_nx_program_profiling() > 0;
    }
    char* text = programText();
    char value[16] = "";
    bool profiling = textValue(text, "profile", value, sizeof(value)) && strcmp(value, "1") == 0;
    free(text);
    return profiling;
}

bool carafeOrchestrating(void) {
    if (wine_nx_program_orchestrating) {
        return wine_nx_program_orchestrating() > 0;
    }
    char* text = programText();
    char value[16] = "";
    bool on = !textValue(text, "orchestrator", value, sizeof(value)) || strcmp(value, "0") != 0;
    free(text);
    return on;
}

static void applyEnvironmentFromProgram(void) {
    setenv("NVK_SWITCH_CPU_WRITE_MEM_UNCACHED", "0", 1);
    char* text = programText();
    if (text == NULL) {
        unsetenv("CARAFE_LARGE_GUEST_PAGES");
        return;
    }
    char value[16] = "";
    if (textValue(text, "large-pages", value, sizeof(value)) && strcmp(value, "1") == 0) {
        setenv("CARAFE_LARGE_GUEST_PAGES", "1", 1);
        note("[CARAFE] settings: large views of the game's memory start on 2 MB");
    } else {
        unsetenv("CARAFE_LARGE_GUEST_PAGES");
    }
    free(text);
}

void carafeSettingsSyncProgram(void) {
    pthread_mutex_lock(&g_tick_lock);
    g_start_tick = armGetSystemTick();
    g_swkbd_auto_fallback = __atomic_load_n(&wine_nx_swkbd_auto_enabled, __ATOMIC_RELAXED);
    __atomic_store_n(&g_changes_loaded, false, __ATOMIC_RELEASE);
    g_change_count = 0;
    g_restart = false;
    g_trial_done = false;
    __atomic_store_n(&g_trial_tick_cleared, false, __ATOMIC_RELEASE);
    free(g_start_changes);
    g_start_changes = NULL;
    for (int f = 0; f < CarafeFileCount; f++) {
        free(g_snapshot_disk[f]);
        g_snapshot_disk[f] = NULL;
    }

    char changes_path[PATH_SIZE];
    if (programFilePath("changes.txt", changes_path, sizeof(changes_path))) {
        g_start_changes = readWhole(changes_path, FILE_LIMIT);
        parseChanges(g_start_changes);
    }

    char trial[PATH_SIZE];
    volatilePath("trial.txt", trial, sizeof(trial));
    g_trial_active = storeExists(trial);
    __atomic_store_n(&g_changes_loaded, true, __ATOMIC_RELEASE);

    if (g_change_count > 0) {
        applyPendingArrayToDisk();
        g_change_count = 0;
        removeWhole(changes_path);
        note("[CARAFE] settings: pending changes written to program configuration%s",
            g_trial_active ? ", trial run" : "");
    }

    /* Capture initial disk texts so Trial rollback / Undo knows exact prior values even without changes.txt. */
    for (int f = 0; f < CarafeFileCount; f++) {
        char p[PATH_SIZE];
        if (filePath((CarafeFile)f, p, sizeof(p))) {
            g_snapshot_disk[f] = readWhole(p, FILE_LIMIT);
        }
    }

    applyEnvironmentFromProgram();
    pthread_mutex_unlock(&g_tick_lock);
}

void carafeSettingsPrepareError(void) {
    pthread_mutex_lock(&g_tick_lock);
    g_start_tick = armGetSystemTick();
    g_swkbd_auto_fallback = __atomic_load_n(&wine_nx_swkbd_auto_enabled, __ATOMIC_RELAXED);
    __atomic_store_n(&g_changes_loaded, false, __ATOMIC_RELEASE);
    g_change_count = 0;
    g_restart = false;
    g_trial_done = false;
    __atomic_store_n(&g_trial_tick_cleared, false, __ATOMIC_RELEASE);
    free(g_start_changes);
    g_start_changes = NULL;
    for (int f = 0; f < CarafeFileCount; f++) {
        free(g_snapshot_disk[f]);
        g_snapshot_disk[f] = NULL;
    }

    char trial[PATH_SIZE];
    volatilePath("trial.txt", trial, sizeof(trial));
    g_trial_active = storeExists(trial);

    /* Capture disk texts without applying or deleting changes.txt so deferred
     * changes stay visible and become part of any trial restart. */
    for (int f = 0; f < CarafeFileCount; f++) {
        char p[PATH_SIZE];
        if (filePath((CarafeFile)f, p, sizeof(p))) {
            g_snapshot_disk[f] = readWhole(p, FILE_LIMIT);
        }
    }
    pthread_mutex_unlock(&g_tick_lock);
}

bool carafeOptionsSummary(char* out, size_t size) {
    char* text = programText();
    if (text == NULL || size == 0) {
        free(text);
        return false;
    }
    size_t used = 0;
    out[0] = '\0';
    for (const char* line = text; *line != '\0' && used + 1 < size;) {
        const char* end = strchr(line, '\n');
        size_t length = end != NULL ? (size_t)(end - line) : strlen(line);
        const char* start = line;
        while (start < line + length && (*start == ' ' || *start == '\t')) {
            start++;
        }
        const char* equals = memchr(start, '=', (size_t)(line + length - start));
        if (equals != NULL &&
            (strncmp(start, "FEX_", 4) == 0 || strncmp(start, "d3d9.", 5) == 0 || strncmp(start, "dxvk.", 5) == 0)) {
            const char* key_end = equals;
            while (key_end > start && (key_end[-1] == ' ' || key_end[-1] == '\t')) {
                key_end--;
            }
            const char* value = equals + 1;
            const char* value_end = line + length;
            while (value < value_end && (*value == ' ' || *value == '\t')) {
                value++;
            }
            while (value_end > value && (value_end[-1] == ' ' || value_end[-1] == '\t' || value_end[-1] == '\r')) {
                value_end--;
            }
            used += (size_t)snprintf(out + used, size - used, "%s%.*s=%.*s", used > 0 ? " " : "",
                (int)(key_end - start), start, (int)(value_end - value), value);
            if (used >= size) {
                used = size - 1;
            }
        }
        line = end != NULL ? end + 1 : line + length;
    }
    free(text);
    return true;
}

static char* mergeTextLayers(const char* base, const char* over) {
    if (base == NULL) {
        return over != NULL ? strdup(over) : NULL;
    }
    if (over == NULL) {
        return strdup(base);
    }
    size_t blen = strlen(base);
    size_t olen = strlen(over);
    char* out = malloc(blen + olen + 4);
    if (out == NULL) {
        return NULL;
    }
    memcpy(out, base, blen);
    size_t used = blen;
    if (used > 0 && out[used - 1] != '\n') {
        out[used++] = '\n';
    }
    memcpy(out + used, over, olen);
    used += olen;
    out[used] = '\0';
    /* Replay keys from over cleanly via textSet so textValue() reads the winning value. */
    char* res = strdup(base);
    const char* line = over;
    while (res != NULL && *line != '\0') {
        const char* end = strchr(line, '\n');
        size_t len = end != NULL ? (size_t)(end - line) : strlen(line);
        const char* eq = memchr(line, '=', len);
        if (eq != NULL) {
            const char* ks = line;
            while (ks < eq && (*ks == ' ' || *ks == '\t')) ks++;
            const char* ke = eq;
            while (ke > ks && (ke[-1] == ' ' || ke[-1] == '\t')) ke--;
            const char* vs = eq + 1;
            const char* ve = line + len;
            while (vs < ve && (*vs == ' ' || *vs == '\t')) vs++;
            while (ve > vs && (ve[-1] == ' ' || ve[-1] == '\t' || ve[-1] == '\r')) ve--;
            if (ke > ks && (size_t)(ke - ks) < KEY_SIZE && (size_t)(ve - vs) < CARAFE_VALUE_SIZE) {
                char k[KEY_SIZE];
                char v[CARAFE_VALUE_SIZE];
                snprintf(k, sizeof(k), "%.*s", (int)(ke - ks), ks);
                snprintf(v, sizeof(v), "%.*s", (int)(ve - vs), vs);
                char* next = textSet(res, k, v);
                free(res);
                res = next;
            }
        }
        line = end != NULL ? end + 1 : line + len;
    }
    free(out);
    return res;
}

static char* effectiveText(CarafeFile file) {
    char path[PATH_SIZE] = "";
    bool has_path = filePath(file, path, sizeof(path));
    if (file == CarafeFileKeys) {
        char* legacy_keys = readWhole(RUNTIME_ROOT "/keys.txt", FILE_LIMIT);
        char* global_keys = readWhole(RUNTIME_ROOT "/config/keys.txt", FILE_LIMIT);
        char* merged = mergeTextLayers(legacy_keys, global_keys);
        free(legacy_keys);
        free(global_keys);
        if (has_path) {
            char* keys_file = readWhole(path, FILE_LIMIT);
            char* next = mergeTextLayers(merged, keys_file);
            free(merged);
            free(keys_file);
            merged = next;
        }
        char prog_path[PATH_SIZE] = "";
        if (filePath(CarafeFileProgram, prog_path, sizeof(prog_path))
            && (!has_path || strcmp(prog_path, path) != 0)) {
            char* prog = readWhole(prog_path, FILE_LIMIT);
            if (prog != NULL) {
                char* next = mergeTextLayers(merged, prog);
                free(merged);
                merged = next;
                free(prog);
            }
        }
        if (merged != NULL && merged[0] == '\0') {
            free(merged);
            merged = romfsText(file);
        }
        return merged;
    }
    if (!has_path) {
        return NULL;
    }
    return readWhole(path, FILE_LIMIT);
}

static char* nextField(char** cursor) {
    char* start = *cursor;
    if (start == NULL) {
        return NULL;
    }
    char* tab = strchr(start, '\t');
    if (tab != NULL) {
        *tab = '\0';
        *cursor = tab + 1;
    } else {
        *cursor = NULL;
    }
    return start;
}

static uint32_t apiMask(const char* text) {
    static const char* const NAMES[] = { "d3d8", "d3d9", "d3d10", "d3d11", "d3d12" };
    if (text == NULL || strcmp(text, "-") == 0) {
        return 0;
    }
    uint32_t mask = 0;
    for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) {
        const char* at = text;
        size_t length = strlen(NAMES[i]);
        while ((at = strstr(at, NAMES[i])) != NULL) {
            if ((at == text || at[-1] == ',') && (at[length] == '\0' || at[length] == ',')) {
                mask |= 1u << i;
            }
            at += length;
        }
    }
    return mask;
}

static CarafeFailure failureFromName(const char* name) {
    if (strcmp(name, "crash") == 0) {
        return CarafeKindCrash;
    }
    if (strcmp(name, "memory") == 0) {
        return CarafeKindMemory;
    }
    if (strcmp(name, "threads") == 0) {
        return CarafeKindThreads;
    }
    return CarafeKindNone;
}

int carafeCatalogFind(const CarafeCatalog* catalog, const char* id) {
    for (int i = 0; i < catalog->setting_count; i++) {
        if (strcmp(catalog->settings[i].id, id) == 0) {
            return i;
        }
    }
    return -1;
}

int carafeCatalogFindKey(const CarafeCatalog* catalog, CarafeFile file, const char* key) {
    for (int i = 0; i < catalog->setting_count; i++) {
        if (catalog->settings[i].file == file && strcasecmp(catalog->settings[i].key, key) == 0) {
            return i;
        }
    }
    return -1;
}

/* "setting=0,2": which one, or -1, and a bit for each of its values. What follows is in *after. */
static int parseWhenOne(const CarafeCatalog* catalog, const char* body, uint32_t* values, const char** after) {
    *values = 0;
    *after = body + strlen(body);
    const char* equals = strchr(body, '=');
    if (equals == NULL) {
        return -1;
    }
    char id[KEY_SIZE];
    snprintf(id, sizeof(id), "%.*s", (int)(equals - body), body);
    const char* at = equals + 1;
    while (*at != '\0') {
        char* end = NULL;
        long index = strtol(at, &end, 10);
        if (end == at) {
            break;
        }
        if (index >= 0 && index < 32) {
            *values |= 1u << index;
        }
        at = *end == ',' ? end + 1 : end;
    }
    *after = at;
    return carafeCatalogFind(catalog, id);
}

static void parseWhen(const CarafeCatalog* catalog, const char* text, CarafeWhen* when) {
    when->kind = CarafeWhenAlways;
    when->setting = when->or_setting = -1;
    when->values = when->or_values = 0;
    if (text == NULL || strcmp(text, "-") == 0) {
        return;
    }
    CarafeWhenKind kind = strncmp(text, "show:", 5) == 0 ? CarafeWhenShow : strncmp(text, "on:", 3) == 0 ? CarafeWhenOn
                                                                                                           : CarafeWhenAlways;
    if (kind == CarafeWhenAlways) {
        return;
    }
    const char* after = NULL;
    uint32_t values = 0;
    int setting = parseWhenOne(catalog, strchr(text, ':') + 1, &values, &after);
    if (setting < 0) {
        return;
    }
    when->kind = kind;
    when->setting = setting;
    when->values = values;
    if (*after == '|') {
        when->or_setting = parseWhenOne(catalog, after + 1, &when->or_values, &after);
    }
}

static const char* normalizeAliasValue(const CarafeSetting* setting, const char* text) {
    if (text == NULL || text[0] == '\0') {
        return "-";
    }
    const char* key = setting->key;
    if (strcasecmp(key, "button-layout") == 0) {
        if (strcasecmp(text, "xbox") == 0 || strcasecmp(text, "abxy") == 0) {
            return "0";
        }
        if (strcasecmp(text, "switch") == 0 || strcasecmp(text, "nintendo") == 0 || strcasecmp(text, "bayx") == 0) {
            return "1";
        }
    } else if (strcasecmp(key, "upscaling") == 0) {
        if (strcasecmp(text, "off") == 0 || strcasecmp(text, "none") == 0 || strcmp(text, "0") == 0) {
            return "-";
        }
        if (strcmp(text, "1") == 0) {
            return "fsr";
        }
        if (strcmp(text, "2") == 0) {
            return "integer";
        }
    } else if (strcasecmp(key, "upscaling-sharpness") == 0 && strcmp(text, "40%") == 0) {
        return "-";
    } else if ((strcasecmp(key, "vsync") == 0 || strcasecmp(key, "four-cores") == 0
                   || strcasecmp(key, "lsfg-performance") == 0 || strcasecmp(key, "low-latency") == 0)
        && (strcmp(text, "1") == 0 || strcasecmp(text, "on") == 0)) {
        return "-";
    } else if ((strcasecmp(key, "lsfg") == 0 || strcasecmp(key, "gl-framegen") == 0
                   || strcasecmp(key, "auto-refresh") == 0 || strcasecmp(key, "scanlines") == 0
                   || strcasecmp(key, "gl-no-finish") == 0
                   || strcasecmp(key, "motion-blur") == 0 || strcasecmp(key, "framegen-depth") == 0
                   || strcasecmp(key, "ambient-occlusion") == 0 || strcasecmp(key, "film-grain") == 0
                   || strcasecmp(key, "vignette") == 0 || strcasecmp(key, "rounded-corners") == 0
                   || strcasecmp(key, "bloom") == 0 || strcasecmp(key, "clarity") == 0
                   || strcasecmp(key, "bump-mapping") == 0
                   || strcasecmp(key, "trails") == 0 || strcasecmp(key, "sharpness-by-depth") == 0 || strcasecmp(key, "distance-fog") == 0
                   || strcasecmp(key, "lazy-file-views") == 0
                   || strcasecmp(key, "large-pages") == 0 || strcasecmp(key, "dxvk-hud") == 0)
        && (strcmp(text, "0") == 0 || strcasecmp(text, "off") == 0)) {
        return "-";
    } else if (strcasecmp(key, "lsfg-flow") == 0 && strcmp(text, "0.25") == 0) {
        return "-";
    } else if (strcasecmp(key, "d3d") == 0 && strcasecmp(text, "dxvk") == 0) {
        return "-";
    } else if (strcasecmp(key, "dxvk-source") == 0 && strcasecmp(text, "official") == 0) {
        return "-";
    } else if (strcasecmp(key, "cpu") == 0 && strcasecmp(text, "fex") == 0) {
        return "-";
    } else if (strcasecmp(key, "sync") == 0 && strcasecmp(text, "standard") == 0) {
        return "-";
    } else if (strcasecmp(key, "frame-limit") == 0 && strcmp(text, "0") == 0) {
        return "-";
    } else if (strncasecmp(key, "FEX_", 4) == 0) {
        for (size_t i = 0; i < NX_FEX_OPTION_COUNT; i++) {
            if (strcasecmp(nx_fex_options[i].name, key) == 0) {
                const char* def = nx_fex_options[i].values[nx_fex_options[i].default_choice];
                if (def != NULL && strcasecmp(text, def) == 0) {
                    return "-";
                }
                break;
            }
        }
    }
    return NULL;
}

static int valueIndex(const CarafeSetting* setting, const char* text, bool present) {
    for (int i = 0; i < setting->value_count; i++) {
        const char* value = setting->values[i].text;
        if (!present ? strcmp(value, "-") == 0 : strcasecmp(value, text) == 0) {
            return i;
        }
    }
    if (present) {
        const char* alias = normalizeAliasValue(setting, text);
        if (alias != NULL) {
            for (int i = 0; i < setting->value_count; i++) {
                if (strcasecmp(setting->values[i].text, alias) == 0) {
                    return i;
                }
            }
        }
    }
    if (!present || (text != NULL && text[0] == '\0')) {
        return setting->default_index >= 0 && setting->default_index < setting->value_count ? setting->default_index : 0;
    }
    return -1;
}

static void settingValue(const CarafeCatalog* catalog, CarafeSetting* setting, const char* const* texts, bool start) {
    char value[CARAFE_VALUE_SIZE] = "";
    bool present = textValue(texts[setting->file], setting->key, value, sizeof(value));
    if (!start) {
        Change* change = findChange(setting->file, setting->key);
        if (change != NULL) {
            present = strcmp(change->value, "-") != 0;
            snprintf(value, sizeof(value), "%s", present ? change->value : "");
        }
    }
    (void)catalog;
    int index = valueIndex(setting, value, present);
    if (start) {
        setting->start = index;
        snprintf(setting->start_text, sizeof(setting->start_text), "%s", value);
    } else {
        setting->current = index;
        snprintf(setting->current_text, sizeof(setting->current_text), "%s", value);
    }
}

static void chordText(const CarafeChord* chord, char* out, size_t size) {
    if (chord->count <= 0) {
        snprintf(out, size, "none");
        return;
    }
    size_t used = 0;
    out[0] = '\0';
    for (int i = 0; i < chord->count && i < CARAFE_CHORD_MAX && used < size; i++) {
        used += (size_t)snprintf(out + used, size - used, "%s0x%x", i ? "+" : "", chord->code[i]);
    }
}

static void copyBindingToChord(const struct input_binding* binding, CarafeChord* chord) {
    int count = (int)binding->count;
    if (count > CARAFE_CHORD_MAX) {
        count = CARAFE_CHORD_MAX;
    }
    chord->count = count;
    for (int i = 0; i < count; i++) {
        chord->code[i] = binding->code[i];
    }
}

static void applyTextToProfile(struct input_profile* p, const char* text) {
    if (text == NULL || text[0] == '\0') {
        return;
    }
    char name[KEY_SIZE];
    char value[CARAFE_VALUE_SIZE];

    for (unsigned int i = 0; i < INPUT_SOURCE_COUNT; i++) {
        if (textValue(text, input_sources[i].name, value, sizeof(value))) {
            struct input_binding parsed;
            if (!input_binding_parse(&parsed, value, 0)) {
                continue;
            }
            if (i >= 16 && i < 20) {
                if (!parsed.count) {
                    p->left_inherit |= 1u << (i - 16);
                } else {
                    p->left_inherit &= ~(1u << (i - 16));
                }
            }
            if ((i == 0 || i == 1) && !parsed.count) {
                parsed = (struct input_binding){ { INPUT_MOUSE_LEFT + i }, 1 };
            }
            p->keys[i] = parsed;
        }
    }
    for (unsigned int i = 0; i < INPUT_SOURCE_COUNT; i++) {
        snprintf(name, sizeof(name), "pad.%s", input_sources[i].name);
        if (textValue(text, name, value, sizeof(value))
            && input_binding_parse(&p->pad[i], value, 1) && i < 4) {
            p->pad_custom |= 1u << i;
        }
        snprintf(name, sizeof(name), "key.%s", input_sources[i].name);
        if (textValue(text, name, value, sizeof(value))
            && input_binding_parse(&p->keys[i], value, 0) && i >= 16 && i < 20) {
            p->left_inherit &= ~(1u << (i - 16));
        }
    }
    for (unsigned int i = 0; i < 4; i++) {
        if (p->left_inherit & (1u << i)) {
            p->keys[16 + i] = p->keys[12 + i];
        }
    }
    /* The shortcuts, as input_profile_apply reads them: a slot the layer has
     * replaces the one before it, "none" empties it. */
    for (unsigned int i = 0; i < INPUT_SHORTCUT_MAX; i++) {
        snprintf(name, sizeof(name), "shortcut.%u", i + 1);
        if (!textValue(text, name, value, sizeof(value))) {
            continue;
        }
        if (!strcasecmp(value, "none")) {
            memset(&p->shortcuts[i], 0, sizeof(p->shortcuts[i]));
        } else {
            input_shortcut_parse(&p->shortcuts[i], value);
        }
    }
    for (unsigned int i = 0; i < INPUT_HOTBAR_SLOTS; i++) {
        snprintf(name, sizeof(name), "hotbar.%u", i + 1);
        if (textValue(text, name, value, sizeof(value))) {
            input_hotbar_parse(&p->hotbar_slots[i], value);
        }
    }
    if (textValue(text, "button-layout", value, sizeof(value))) {
        if (!strcasecmp(value, "switch") || !strcasecmp(value, "nintendo") || !strcasecmp(value, "bayx")) {
            p->face_layout = 1;
        } else if (!strcasecmp(value, "xbox") || !strcasecmp(value, "abxy")) {
            p->face_layout = 0;
        } else {
            char* end = NULL;
            long n = strtol(value, &end, 10);
            if (end != value && *end == '\0' && (n == 0 || n == 1)) {
                p->face_layout = (int)n;
            }
        }
    }
    for (unsigned int i = 0; i < 4; i++) {
        if (p->pad_custom & (1u << i)) {
            continue;
        }
        p->pad[i] = (struct input_binding){
            { p->face_layout ? (uint16_t)((i ^ 1) + 1) : (uint16_t)(i + 1) }, 1
        };
    }
}

static void stripPendingRemovalsFromLayer(char** layer) {
    if (*layer == NULL) {
        return;
    }
    for (int i = 0; i < g_change_count; i++) {
        if (g_changes[i].file != CarafeFileKeys || strcmp(g_changes[i].value, "-") != 0) {
            continue;
        }
        char* next = textSet(*layer, g_changes[i].key, NULL);
        if (next != NULL) {
            free(*layer);
            *layer = next;
        }
    }
}

static void loadInputProfileLayers(struct input_profile* p, const char* fallback_keys, bool apply_pending) {
    input_profile_defaults(p, g_swkbd_auto_fallback);
    static const char* const GLOBAL_FILES[] = {
        RUNTIME_ROOT "/keys.txt",
        RUNTIME_ROOT "/config/keys.txt",
    };
    bool any_layer = false;
    for (size_t i = 0; i < sizeof(GLOBAL_FILES) / sizeof(GLOBAL_FILES[0]); i++) {
        char* layer = readWhole(GLOBAL_FILES[i], FILE_LIMIT);
        if (layer != NULL) {
            applyTextToProfile(p, layer);
            free(layer);
            any_layer = true;
        }
    }
    char keys_path[PATH_SIZE] = "";
    bool has_keys_path = filePath(CarafeFileKeys, keys_path, sizeof(keys_path));
    if (has_keys_path) {
        char* layer = readWhole(keys_path, FILE_LIMIT);
        if (layer != NULL) {
            if (apply_pending) {
                stripPendingRemovalsFromLayer(&layer);
            }
            applyTextToProfile(p, layer);
            free(layer);
            any_layer = true;
        }
    }
    char prog_path[PATH_SIZE] = "";
    bool has_prog_path = filePath(CarafeFileProgram, prog_path, sizeof(prog_path));
    if (has_prog_path && strcmp(prog_path, keys_path) != 0) {
        char* layer = readWhole(prog_path, FILE_LIMIT);
        if (layer != NULL) {
            if (apply_pending) {
                stripPendingRemovalsFromLayer(&layer);
            }
            applyTextToProfile(p, layer);
            free(layer);
            any_layer = true;
        }
    }
    if ((!any_layer || (!has_keys_path && !has_prog_path)) && fallback_keys != NULL) {
        applyTextToProfile(p, fallback_keys);
    }
    if (apply_pending) {
        char* pending_text = NULL;
        for (int i = 0; i < g_change_count; i++) {
            if (g_changes[i].file != CarafeFileKeys || strcmp(g_changes[i].value, "-") == 0) {
                continue;
            }
            char* next = textSet(pending_text, g_changes[i].key, g_changes[i].value);
            if (next != NULL) {
                free(pending_text);
                pending_text = next;
            }
        }
        if (pending_text != NULL) {
            applyTextToProfile(p, pending_text);
            free(pending_text);
        }
    }
}

static void loadBindings(CarafeCatalog* catalog, const char* keys) {
    struct input_profile* base = calloc(1, sizeof(*base));
    struct input_profile* current = calloc(1, sizeof(*current));
    if (base == NULL || current == NULL) {
        free(base);
        free(current);
        return;
    }
    loadInputProfileLayers(base, keys, false);
    bool has_pending = false;
    for (int i = 0; i < g_change_count; i++) {
        if (g_changes[i].file == CarafeFileKeys) {
            has_pending = true;
            break;
        }
    }
    if (has_pending) {
        loadInputProfileLayers(current, keys, true);
    } else {
        *current = *base;
    }
    for (int i = 0; i < CARAFE_SOURCES; i++) {
        copyBindingToChord(&base->pad[i], &catalog->pad_start[i]);
        copyBindingToChord(&current->pad[i], &catalog->pad_current[i]);
        copyBindingToChord(&base->keys[i], &catalog->key_start[i]);
        copyBindingToChord(&current->keys[i], &catalog->key_current[i]);
    }
    for (int i = 0; i < CARAFE_SHORTCUTS; i++) {
        catalog->shortcuts[i].buttons = current->shortcuts[i].buttons;
        catalog->shortcuts[i].double_tap = current->shortcuts[i].double_tap != 0;
        copyBindingToChord(&current->shortcuts[i].keys, &catalog->shortcuts[i].keys);
    }
    for (int i = 0; i < CARAFE_HOTBAR_SLOTS; i++) {
        copyBindingToChord(&current->hotbar_slots[i].keys, &catalog->hotbar[i].keys);
        memcpy(catalog->hotbar[i].name, current->hotbar_slots[i].name, sizeof(catalog->hotbar[i].name));
    }
    free(base);
    free(current);
}

static void* grow(void* array, int count, size_t size, int capacity) {
    if (count >= capacity) {
        return NULL;
    }
    return (char*)array + (size_t)count * size;
}

static CarafeRow* addRow(CarafeRow* rows, int* count, CarafeRowKind kind, int index) {
    CarafeRow* row = grow(rows, *count, sizeof(CarafeRow), MAX_ROWS);
    if (row != NULL) {
        row->kind = kind;
        row->index = index;
        (*count)++;
    }
    return row;
}

static void texts(char** cursor, const char** out) {
    CarafeLanguage own = carafeLanguage();
    out[0] = "";
    out[1] = "";
    for (int i = 0; i < CarafeLanguageCount; i++) {
        const char* field = nextField(cursor);
        if (field == NULL) {
            field = "";
        }
        if (i == (int)own) {
            out[0] = field;
        }
        if (i == CarafeLanguageEn) {
            out[1] = field;
        }
    }
}

static bool languagesMatch(char* line) {
    static const char* const CODES[CarafeLanguageCount] = {
        "ru", "en", "zh-Hans", "ja", "ko", "zh-Hant", "fr", "fr-CA", "de", "it", "es", "es-419", "nl", "pt", "pt-BR",
    };
    char* cursor = line;
    const char* kind = nextField(&cursor);
    if (kind == NULL || strcmp(kind, "languages") != 0) {
        return false;
    }
    for (int i = 0; i < CarafeLanguageCount; i++) {
        const char* code = nextField(&cursor);
        if (code == NULL || strcmp(code, CODES[i]) != 0) {
            return false;
        }
    }
    return cursor == NULL;
}

static bool parseCatalog(CarafeCatalog* catalog, PendingWhen* pending, char** group_when) {
    char* line = catalog->text;
    char* end = strchr(line, '\n');
    if (end == NULL || strncmp(line, "carafe-menu\t2", 13) != 0 || (line[13] != '\n' && line[13] != '\r')) {
        note("[CARAFE] settings menu: %s is not version 2", MENU_FILE);
        return false;
    }
    line = end + 1;
    end = strchr(line, '\n');
    if (end == NULL) {
        return false;
    }
    *end = '\0';
    line[strcspn(line, "\r")] = '\0';
    if (!languagesMatch(line)) {
        note("[CARAFE] settings menu: %s lists other languages", MENU_FILE);
        return false;
    }
    int section = -1;
    int group = -1;
    int last_setting = -1;
    int last_preset = -1;
    line = end + 1;
    while (*line != '\0') {
        end = strchr(line, '\n');
        if (end != NULL) {
            *end = '\0';
        }
        line[strcspn(line, "\r")] = '\0';
        char* cursor = line;
        char* kind = nextField(&cursor);
        if (kind == NULL) {
        } else if (strcmp(kind, "api") == 0) {
            catalog->api |= apiMask(nextField(&cursor));
        } else if (strcmp(kind, "section") == 0 && catalog->section_count < MAX_SECTIONS) {
            CarafeSection* s = &catalog->sections[catalog->section_count];
            s->id = nextField(&cursor);
            texts(&cursor,s->name);
            s->rows = calloc(MAX_ROWS, sizeof(CarafeRow));
            s->presets = calloc(MAX_PRESETS, sizeof(CarafePreset));
            if (s->id == NULL || s->rows == NULL || s->presets == NULL) {
                return false;
            }
            section = catalog->section_count++;
            group = -1;
            last_preset = -1;
        } else if (strcmp(kind, "group") == 0 && section >= 0 && catalog->group_count < MAX_GROUPS) {
            CarafeGroup* g = &catalog->groups[catalog->group_count];
            g->id = nextField(&cursor);
            group_when[catalog->group_count] = nextField(&cursor);
            texts(&cursor,g->name);
            g->pages = calloc(MAX_PAGES, sizeof(CarafePage));
            if (g->id == NULL || g->pages == NULL) {
                return false;
            }
            group = catalog->group_count++;
            addRow(catalog->sections[section].rows, &catalog->sections[section].row_count, CarafeRowGroup, group);
        } else if (strcmp(kind, "page") == 0 && group >= 0) {
            CarafeGroup* g = &catalog->groups[group];
            if (g->page_count < MAX_PAGES) {
                CarafePage* p = &g->pages[g->page_count++];
                p->id = nextField(&cursor);
                texts(&cursor,p->name);
                p->rows = calloc(MAX_ROWS, sizeof(CarafeRow));
                if (p->rows == NULL) {
                    return false;
                }
            }
        } else if (strcmp(kind, "end") == 0) {
            group = -1;
        } else if (strcmp(kind, "setting") == 0 && section >= 0 && catalog->setting_count < MAX_SETTINGS) {
            CarafeSetting* s = &catalog->settings[catalog->setting_count];
            s->id = nextField(&cursor);
            const char* file = nextField(&cursor);
            s->key = nextField(&cursor);
            const char* apply = nextField(&cursor);
            const char* index = nextField(&cursor);
            const char* when = nextField(&cursor);
            const char* api = nextField(&cursor);
            texts(&cursor,s->name);
            texts(&cursor,s->hint);
            if (s->id == NULL || file == NULL || s->key == NULL || !fileFromName(file, &s->file)) {
                last_setting = -1;
                goto next;
            }
            s->now = apply != NULL && strcmp(apply, "now") == 0;
            s->default_index = index != NULL ? atoi(index) : 0;
            s->api = apiMask(api);
            s->values = calloc(MAX_VALUES, sizeof(CarafeValue));
            if (s->values == NULL) {
                return false;
            }
            snprintf(pending[catalog->setting_count].when[0], sizeof(pending[0].when[0]), "%s", when != NULL ? when : "-");
            last_setting = catalog->setting_count++;
            if (group >= 0) {
                CarafeGroup* g = &catalog->groups[group];
                if (g->page_count == 0) {
                    g->pages[0].id = g->id;
                    memcpy(g->pages[0].name, g->name, sizeof(g->name));
                    g->pages[0].rows = calloc(MAX_ROWS, sizeof(CarafeRow));
                    if (g->pages[0].rows == NULL) {
                        return false;
                    }
                    g->page_count = 1;
                }
                CarafePage* p = &g->pages[g->page_count - 1];
                addRow(p->rows, &p->row_count, CarafeRowSetting, last_setting);
            } else {
                addRow(catalog->sections[section].rows, &catalog->sections[section].row_count, CarafeRowSetting,
                    last_setting);
            }
        } else if (strcmp(kind, "value") == 0 && last_setting >= 0) {
            CarafeSetting* s = &catalog->settings[last_setting];
            if (s->value_count < MAX_VALUES) {
                CarafeValue* v = &s->values[s->value_count++];
                const char* text = nextField(&cursor);
                v->text = text != NULL ? text : "-";
                texts(&cursor,v->label);
            }
        } else if (strcmp(kind, "preset") == 0 && section >= 0) {
            CarafeSection* s = &catalog->sections[section];
            if (s->preset_count < MAX_PRESETS) {
                CarafePreset* p = &s->presets[s->preset_count];
                p->id = nextField(&cursor);
                texts(&cursor,p->name);
                texts(&cursor,p->hint);
                p->sets = calloc(MAX_SETS, sizeof(CarafeSet));
                if (p->sets == NULL) {
                    return false;
                }
                last_preset = s->preset_count++;
            }
        } else if (strcmp(kind, "set") == 0 && section >= 0 && last_preset >= 0) {
            CarafePreset* p = &catalog->sections[section].presets[last_preset];
            const char* id = nextField(&cursor);
            const char* value = nextField(&cursor);
            int setting = id != NULL ? carafeCatalogFind(catalog, id) : -1;
            if (setting >= 0 && value != NULL && p->set_count < MAX_SETS) {
                p->sets[p->set_count].setting = setting;
                p->sets[p->set_count].value = atoi(value);
                p->set_count++;
            }
        } else if (strcmp(kind, "suggest") == 0 && catalog->suggest_count < MAX_SUGGESTS) {
            const char* which = nextField(&cursor);
            const char* id = nextField(&cursor);
            const char* value = nextField(&cursor);
            int setting = id != NULL ? carafeCatalogFind(catalog, id) : -1;
            if (which != NULL && setting >= 0 && value != NULL) {
                CarafeSuggest* s = &catalog->suggests[catalog->suggest_count++];
                s->kind = failureFromName(which);
                s->setting = setting;
                s->value = atoi(value);
                texts(&cursor,s->why);
            }
        } else if ((strcmp(kind, "key") == 0 && catalog->key_count < MAX_KEYS)
            || (strcmp(kind, "pad") == 0 && catalog->pad_count < MAX_PADS)) {
            bool pad = kind[0] == 'p';
            CarafeKey* k = pad ? &catalog->pads[catalog->pad_count++] : &catalog->keys[catalog->key_count++];
            const char* code = nextField(&cursor);
            k->code = code != NULL ? (unsigned int)strtoul(code, NULL, 0) : 0;
            texts(&cursor,k->label);
        }
    next:
        if (end == NULL) {
            break;
        }
        line = end + 1;
    }
    return catalog->section_count > 0;
}

CarafeCatalog* carafeCatalogLoad(void) {
    size_t size = 0;
    char* data = carafeOverlayReadRomfsFile(MENU_FILE, MENU_LIMIT, &size);
    if (data == NULL) {
        note("[CARAFE] settings menu: no %s in this package", MENU_FILE);
        return NULL;
    }
    CarafeCatalog* catalog = calloc(1, sizeof(CarafeCatalog));
    PendingWhen* pending = calloc(MAX_SETTINGS, sizeof(PendingWhen));
    char** group_when = calloc(MAX_GROUPS, sizeof(char*));
    char* text = realloc(data, size + 1);
    if (catalog == NULL || pending == NULL || group_when == NULL || text == NULL) {
        free(catalog);
        free(pending);
        free(group_when);
        free(text != NULL ? text : data);
        return NULL;
    }
    text[size] = '\0';
    catalog->text = text;
    catalog->sections = calloc(MAX_SECTIONS, sizeof(CarafeSection));
    catalog->settings = calloc(MAX_SETTINGS, sizeof(CarafeSetting));
    catalog->groups = calloc(MAX_GROUPS, sizeof(CarafeGroup));
    catalog->suggests = calloc(MAX_SUGGESTS, sizeof(CarafeSuggest));
    catalog->keys = calloc(MAX_KEYS, sizeof(CarafeKey));
    catalog->pads = calloc(MAX_PADS, sizeof(CarafeKey));
    bool parsed = catalog->sections != NULL && catalog->settings != NULL && catalog->groups != NULL
        && catalog->suggests != NULL && catalog->keys != NULL && catalog->pads != NULL
        && parseCatalog(catalog, pending, group_when);
    if (parsed) {
        for (int i = 0; i < catalog->setting_count; i++) {
            parseWhen(catalog, pending[i].when[0], &catalog->settings[i].when);
        }
        for (int i = 0; i < catalog->group_count; i++) {
            parseWhen(catalog, group_when[i], &catalog->groups[i].when);
        }
    }
    free(pending);
    free(group_when);
    if (!parsed) {
        note("[CARAFE] settings menu: %s is not understood", MENU_FILE);
        carafeCatalogFree(catalog);
        return NULL;
    }
    loadChanges();
    for (int f = 0; f < CarafeFileCount; f++) {
        free(g_effective[f]);
        g_effective[f] = effectiveText((CarafeFile)f);
        if (g_effective[f] == NULL) {
            g_effective[f] = romfsText((CarafeFile)f);
        }
    }
    char* package[CarafeFileCount];
    for (int f = 0; f < CarafeFileCount; f++) {
        if (f == CarafeFileKeys) {
            char* legacy = readWhole(RUNTIME_ROOT "/keys.txt", FILE_LIMIT);
            char* global = readWhole(RUNTIME_ROOT "/config/keys.txt", FILE_LIMIT);
            package[f] = mergeTextLayers(legacy, global);
            free(legacy);
            free(global);
            if (package[f] == NULL) {
                package[f] = romfsText((CarafeFile)f);
            }
        } else {
            package[f] = romfsText((CarafeFile)f);
        }
    }
    for (int i = 0; i < catalog->setting_count; i++) {
        CarafeSetting* setting = &catalog->settings[i];
        char value[CARAFE_VALUE_SIZE] = "";
        bool present = textValue(package[setting->file], setting->key, value, sizeof(value));
        setting->base = valueIndex(setting, value, present);
        settingValue(catalog, setting, (const char* const*)g_effective, true);
        settingValue(catalog, setting, (const char* const*)g_effective, false);
    }
    for (int f = 0; f < CarafeFileCount; f++) {
        free(package[f]);
    }
    loadBindings(catalog, g_effective[CarafeFileKeys]);
    note("[CARAFE] settings menu: %d sections, %d settings, %d changes on the console", catalog->section_count,
        catalog->setting_count, g_change_count);
    return catalog;
}

void carafeCatalogFree(CarafeCatalog* catalog) {
    if (catalog == NULL) {
        return;
    }
    for (int i = 0; catalog->sections != NULL && i < catalog->section_count; i++) {
        for (int p = 0; p < catalog->sections[i].preset_count; p++) {
            free(catalog->sections[i].presets[p].sets);
        }
        free(catalog->sections[i].rows);
        free(catalog->sections[i].presets);
    }
    for (int i = 0; catalog->groups != NULL && i < catalog->group_count; i++) {
        for (int p = 0; p < catalog->groups[i].page_count; p++) {
            free(catalog->groups[i].pages[p].rows);
        }
        free(catalog->groups[i].pages);
    }
    for (int i = 0; catalog->settings != NULL && i < catalog->setting_count; i++) {
        free(catalog->settings[i].values);
    }
    free(catalog->sections);
    free(catalog->settings);
    free(catalog->groups);
    free(catalog->suggests);
    free(catalog->keys);
    free(catalog->pads);
    free(catalog->text);
    free(catalog);
    for (int f = 0; f < CarafeFileCount; f++) {
        free(g_effective[f]);
        g_effective[f] = NULL;
    }
}

static bool settingAmong(const CarafeCatalog* catalog, int setting, uint32_t values) {
    int value = setting < 0 ? -1 : catalog->settings[setting].current;
    return value >= 0 && value < 32 && (values & (1u << value)) != 0;
}

bool carafeWhenHolds(const CarafeCatalog* catalog, const CarafeWhen* when, CarafeWhenKind kind) {
    if (when->kind != kind || when->setting < 0) {
        return true;
    }
    return settingAmong(catalog, when->setting, when->values) || settingAmong(catalog, when->or_setting, when->or_values);
}

bool carafeSettingVisible(const CarafeCatalog* catalog, const CarafeSetting* setting) {
    if (catalog->api != 0 && setting->api != 0 && (catalog->api & setting->api) == 0) {
        return false;
    }
    return carafeWhenHolds(catalog, &setting->when, CarafeWhenShow);
}

const char* carafeValueLabel(const CarafeSetting* setting) {
    if (setting->current >= 0 && setting->current < setting->value_count) {
        return carafeText(setting->values[setting->current].label);
    }
    return setting->current_text;
}

/* The running game's controls as the settings' files on the card have them. */
static void controlsFollow(void) {
    char path[PATH_SIZE];
    char target[PATH_SIZE];
    if (!gameTarget(target, sizeof(target))) {
        return;
    }
    struct input_profile* profile = calloc(1, sizeof(*profile));
    struct launcher_kv* kv = calloc(1, sizeof(*kv));
    bool windows_target = target[0] != '\0' && target[1] == ':';
    bool loaded = false;
    if (profile != NULL && kv != NULL) {
        loaded = windows_target
            ? input_profile_global(RUNTIME_ROOT, g_swkbd_auto_fallback, profile, kv, path, sizeof(path))
            : input_profile_program(RUNTIME_ROOT, target, g_swkbd_auto_fallback, profile, kv, path, sizeof(path));
    }
    if (loaded) {
        if (wine_nx_input_profile_set != NULL) {
            wine_nx_input_profile_set(profile);
        } else {
            wine_nx_input_profile = *profile;
        }
        __atomic_store_n(&wine_nx_swkbd_auto_enabled, profile->keyboard_auto, __ATOMIC_RELEASE);
        note("[CARAFE] settings menu: controls changed while the game runs");
    }
    free(kv);
    free(profile);
}

static void applyKeysLive(CarafeCatalog* catalog) {
    char* pending = mergedText(CarafeFileKeys, g_effective[CarafeFileKeys]);
    char path[PATH_SIZE];
    bool writable = filePath(CarafeFileKeys, path, sizeof(path));
    if (writable) {
        for (int i = 0; i < g_change_count; i++) {
            if (g_changes[i].file == CarafeFileKeys) {
                applyOneKeyToDisk(CarafeFileKeys, g_changes[i].key, g_changes[i].value);
            }
        }
    }
    for (int i = g_change_count - 1; i >= 0; i--) {
        if (g_changes[i].file == CarafeFileKeys) {
            if (i + 1 < g_change_count) {
                memmove(&g_changes[i], &g_changes[i + 1], (size_t)(g_change_count - i - 1) * sizeof(Change));
            }
            g_change_count--;
        }
    }
    carafeSaveChanges();
    free(g_effective[CarafeFileKeys]);
    g_effective[CarafeFileKeys] = writable ? effectiveText(CarafeFileKeys) : pending;
    if (writable || g_effective[CarafeFileKeys] != pending) {
        free(pending);
    }
    if (g_effective[CarafeFileKeys] == NULL) {
        g_effective[CarafeFileKeys] = romfsText(CarafeFileKeys);
    }
    if (catalog != NULL) {
        loadBindings(catalog, g_effective[CarafeFileKeys]);
    }

    /* They are read from the card, which has the change when what is kept for
     * it is written. */
    if (storeKeeps()) {
        __atomic_store_n(&g_controls_due, true, __ATOMIC_RELEASE);
    } else {
        controlsFollow();
    }
}

/* Ambient occlusion and distance fog need the game's world followed from its
 * start, frame generation, motion blur and sharpening by depth a Vulkan or
 * Direct3D game's device made for them. */
bool carafeSettingNeedsStart(const CarafeSetting* setting) {
    if (setting->file != CarafeFileProgram) {
        return false;
    }
    if (strcasecmp(setting->key, "ambient-occlusion") == 0) {
        return &wine_nx_ambient_occlusion_began != NULL && !wine_nx_ambient_occlusion_began;
    }
    if (strcasecmp(setting->key, "distance-fog") == 0) {
        return &wine_nx_distance_fog_began != NULL && !wine_nx_distance_fog_began;
    }
    if (strcasecmp(setting->key, "sharpness-by-depth") == 0) {
        return &wine_nx_vk_presents != NULL && __atomic_load_n(&wine_nx_vk_presents, __ATOMIC_RELAXED)
            && &wine_nx_sharpness_by_depth_began != NULL && !wine_nx_sharpness_by_depth_began;
    }
    if (strcasecmp(setting->key, "gl-framegen") == 0 || strcasecmp(setting->key, "motion-blur") == 0) {
        return &wine_nx_vk_presents != NULL && __atomic_load_n(&wine_nx_vk_presents, __ATOMIC_RELAXED)
            && !(wine_nx_framegen_active != NULL && wine_nx_framegen_active());
    }
    return false;
}

/* Turned on where it needs a new start: such a change waits like that of a
 * setting no running game follows, and the menu says so. Off needs none. */
static bool settingLater(const CarafeSetting* setting) {
    const char* val = setting->current_text;
    return setting->now && val[0] != '\0' && strcmp(val, "0") != 0 && strcasecmp(val, "off") != 0
        && carafeSettingNeedsStart(setting);
}

/* What the runtime can follow while the game runs is told of the setting's
 * value; false for a setting nothing here follows. */
static bool followLive(const CarafeCatalog* catalog, const CarafeSetting* setting) {
    const char* val = setting->current_text[0] == '\0' ? "-" : setting->current_text;
    if (settingLater(setting)) {
        note("[CARAFE] settings menu: %s=%s, for this game from its next start", setting->key, val);
        return false;
    }
    if (strcasecmp(setting->key, "frame-limit") == 0) {
        if (wine_nx_graphics_configure != NULL) {
            int vsync = 1;
            int index = carafeCatalogFindKey(catalog, CarafeFileProgram, "vsync");
            if (index >= 0) {
                const CarafeSetting* v = &catalog->settings[index];
                vsync = !(v->start >= 0 && strcmp(v->values[v->start].text, "0") == 0);
            }
            int limit = strcmp(setting->current_text, "") == 0 ? 0 : atoi(setting->current_text);
            wine_nx_graphics_configure(limit, vsync);
            note("[CARAFE] settings menu: frame limit %d while the game runs", limit);
        }
    } else if (strcasecmp(setting->key, "audio-profile") == 0) {
        /* Heard at once (runtime.c, audio_unix.c); "-" is the launcher's. */
        if (wine_nx_audio_profile_choose != NULL) {
            wine_nx_audio_profile_choose(val);
        }
        note("[CARAFE] settings menu: audio profile %s while the game runs", val);
    } else if (strcasecmp(setting->key, "low-latency") == 0) {
        /* The next OpenGL frame follows it; "-" is on. wined3d's and DXVK's
         * queue of frames is set as the game starts. */
        int on = strcmp(val, "0") != 0;
        if (&wine_nx_low_latency != NULL) {
            __atomic_store_n(&wine_nx_low_latency, on, __ATOMIC_RELAXED);
        }
        note("[CARAFE] settings menu: low latency %s while the game runs", on ? "on" : "off");
    } else if (strcasecmp(setting->key, "gl-no-finish") == 0) {
        int on = strcmp(val, "1") == 0;
        if (&wine_nx_gl_no_finish != NULL) {
            __atomic_store_n(&wine_nx_gl_no_finish, on, __ATOMIC_RELAXED);
        }
        note("[CARAFE] settings menu: an OpenGL game %s while it runs", on ? "does not wait for the GPU" : "may wait for the GPU");
    } else if (strcasecmp(setting->key, "auto-refresh") == 0) {
        /* The bridge follows it within a tenth of a second; "-" is off. */
        int on = strcmp(val, "1") == 0;
        if (&wine_nx_auto_refresh != NULL) {
            __atomic_store_n(&wine_nx_auto_refresh, on, __ATOMIC_RELAXED);
        }
        note("[CARAFE] settings menu: automatic refresh rate %s while the game runs", on ? "on" : "off");
    } else if (strcasecmp(setting->key, "scanlines") == 0 || strcasecmp(setting->key, "scanline-spacing") == 0) {
        /* The next frame of the screen follows both; "-" is off and fine. */
        static const char* const strengths[] = {"-", "light", "medium", "strong"};
        int strength = 0, coarse = 0;
        for (int i = 0; i < catalog->setting_count; i++) {
            const CarafeSetting* other = &catalog->settings[i];
            if (strcasecmp(other->key, "scanlines") == 0) {
                for (int k = 1; k < 4; k++) {
                    if (strcasecmp(other->current_text, strengths[k]) == 0) {
                        strength = k;
                    }
                }
            } else if (strcasecmp(other->key, "scanline-spacing") == 0) {
                coarse = strcasecmp(other->current_text, "coarse") == 0;
            }
        }
        if (wine_nx_scanlines_configure != NULL) {
            wine_nx_scanlines_configure(strength, coarse);
        }
        note("[CARAFE] settings menu: scanlines %s%s while the game runs", strength ? strengths[strength] : "off",
             coarse && strength ? ", coarse," : "");
    } else if (strcasecmp(setting->key, "film-grain") == 0) {
        /* The next picture of the screen follows it; "-" is off. */
        int strength = strcasecmp(val, "light") == 0 ? 1 : strcasecmp(val, "medium") == 0 ? 2
            : strcasecmp(val, "strong") == 0 ? 3 : 0;
        if (wine_nx_film_grain_configure != NULL) {
            wine_nx_film_grain_configure(strength);
        }
        note("[CARAFE] settings menu: film grain %s while the game runs", strength ? val : "off");
    } else if (strcasecmp(setting->key, "vignette") == 0) {
        int strength = strcasecmp(val, "light") == 0 ? 1 : strcasecmp(val, "medium") == 0 ? 2
            : strcasecmp(val, "strong") == 0 ? 3 : 0;
        if (wine_nx_vignette_configure != NULL) {
            wine_nx_vignette_configure(strength);
        }
        note("[CARAFE] settings menu: vignette %s while the game runs", strength ? val : "off");
    } else if (strcasecmp(setting->key, "rounded-corners") == 0) {
        int size = strcasecmp(val, "small") == 0 ? 1 : strcasecmp(val, "medium") == 0 ? 2
            : strcasecmp(val, "large") == 0 ? 3 : 0;
        if (wine_nx_round_corners_configure != NULL) {
            wine_nx_round_corners_configure(size);
        }
        note("[CARAFE] settings menu: rounded corners %s while the game runs", size ? val : "off");
    } else if (strcasecmp(setting->key, "bloom") == 0) {
        /* The game's next frame has it. */
        int mode = strcasecmp(val, "light") == 0 ? 1 : strcasecmp(val, "medium") == 0 ? 2
            : strcasecmp(val, "strong") == 0 ? 3 : 0;
        if (&wine_nx_bloom != NULL) {
            __atomic_store_n(&wine_nx_bloom, mode, __ATOMIC_RELAXED);
        }
        note("[CARAFE] settings menu: bloom %s while the game runs", mode ? val : "off");
    } else if (strcasecmp(setting->key, "clarity") == 0 || strcasecmp(setting->key, "trails") == 0
               || strcasecmp(setting->key, "bump-mapping") == 0) {
        int* to = strcasecmp(setting->key, "clarity") == 0 ? &wine_nx_clarity
            : strcasecmp(setting->key, "trails") == 0 ? &wine_nx_trails : &wine_nx_bump_mapping;
        int mode = strcasecmp(val, "light") == 0 ? 1 : strcasecmp(val, "medium") == 0 ? 2
            : strcasecmp(val, "strong") == 0 ? 3 : 0;
        if (to != NULL) {
            __atomic_store_n(to, mode, __ATOMIC_RELAXED);
        }
        note("[CARAFE] settings menu: %s %s while the game runs", setting->key, mode ? val : "off");
    } else if (strcasecmp(setting->key, "upscaling-sharpness") == 0) {
        /* Of FSR in a game that has it, by its next frame; "-" is the 40% of a file without it. */
        int percent = strcmp(val, "-") == 0 ? 40 : atoi(val);
        percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
        if (wine_nx_sharpness_configure != NULL) {
            wine_nx_sharpness_configure(percent / 100.0f);
        }
        if (wine_nx_gl_sharpness_configure != NULL) {
            wine_nx_gl_sharpness_configure(percent / 100.0f);
        }
        note("[CARAFE] settings menu: FSR's sharpness %d%% while the game runs", percent);
    } else if (strcasecmp(setting->key, "sharpness-by-depth") == 0) {
        int on = strcmp(val, "1") == 0;
        if (&wine_nx_sharpness_by_depth != NULL) {
            __atomic_store_n(&wine_nx_sharpness_by_depth, on, __ATOMIC_RELAXED);
        }
        note("[CARAFE] settings menu: FSR's sharpening %s while the game runs", on ? "fades with distance" : "is for all alike");
    } else if (strcasecmp(setting->key, "distance-fog") == 0) {
        /* The game's next frame has it. */
        int mode = strcasecmp(val, "light") == 0 ? 1 : strcasecmp(val, "medium") == 0 ? 2
            : strcasecmp(val, "strong") == 0 ? 3 : 0;
        if (&wine_nx_distance_fog != NULL) {
            __atomic_store_n(&wine_nx_distance_fog, mode, __ATOMIC_RELAXED);
        }
        note("[CARAFE] settings menu: distance fog %s while the game runs", mode ? val : "off");
    } else if (strcasecmp(setting->key, "motion-blur") == 0) {
        /* The next picture of the screen follows it, without frame generation too. */
        int strength = strcasecmp(val, "light") == 0 ? 1 : strcasecmp(val, "medium") == 0 ? 2
            : strcasecmp(val, "strong") == 0 ? 3 : 0;
        if (wine_nx_framegen_blur_configure != NULL) {
            wine_nx_framegen_blur_configure(strength);
        }
        note("[CARAFE] settings menu: motion blur %s while the game runs", strength ? val : "off");
    } else if (strcasecmp(setting->key, "framegen-depth") == 0) {
        /* The game's next frame follows it, if its buffers have been watched from its start. */
        int on = strcmp(val, "1") == 0;
        if (wine_nx_framegen_depth_configure != NULL) {
            wine_nx_framegen_depth_configure(on);
        }
        note("[CARAFE] settings menu: the game's depth buffer %s while the game runs", on ? "in use" : "not in use");
    } else if (strncasecmp(setting->key, "framegen-depth-", 15) == 0) {
        /* What is said of the buffer by hand: the game's next frame follows it. */
        for (int i = 0; i < FRAMEGEN_DEPTH_KEYS; i++) {
            if (strcasecmp(setting->key, framegen_depth_keys[i].key) == 0) {
                if (wine_nx_framegen_depth_adjust != NULL) {
                    wine_nx_framegen_depth_adjust(i, framegen_depth_keys[i].choices[framegen_depth_choice(i, val)].value);
                }
                note("[CARAFE] settings menu: %s %s while the game runs", framegen_depth_keys[i].key, val);
            }
        }
    } else if (strcasecmp(setting->key, "ambient-occlusion") == 0) {
        /* The game's next frame has it. */
        int mode = strcasecmp(val, "low") == 0 ? 1 : strcasecmp(val, "medium") == 0 ? 2
            : strcasecmp(val, "high") == 0 ? 3 : strcasecmp(val, "ultra") == 0 ? 4 : 0;
        if (&wine_nx_ambient_occlusion != NULL) {
            __atomic_store_n(&wine_nx_ambient_occlusion, mode, __ATOMIC_RELAXED);
        }
        note("[CARAFE] settings menu: ambient occlusion %s while the game runs", mode ? val : "off");
    } else if (strcasecmp(setting->key, "ambient-occlusion-view") == 0) {
        int view = strcasecmp(val, "shade") == 0 ? 1 : strcasecmp(val, "distance") == 0 ? 2 : 0;
        if (&wine_nx_ambient_occlusion_view != NULL) {
            __atomic_store_n(&wine_nx_ambient_occlusion_view, view, __ATOMIC_RELAXED);
        }
        note("[CARAFE] settings menu: ambient occlusion shows %s", view ? val : "the picture");
    } else if (strcasecmp(setting->key, "gl-framegen") == 0) {
        /* The next frame of the screen follows it; "-" is off, "1" locked. */
        int mode = strcmp(val, "1") == 0 ? 1 : strcasecmp(val, "adaptive") == 0 ? 2 : 0;
        if (wine_nx_gl_framegen_configure != NULL) {
            wine_nx_gl_framegen_configure(mode);
        }
        if (wine_nx_framegen_configure != NULL) {
            wine_nx_framegen_configure(mode);
        }
        note("[CARAFE] settings menu: frame generation %s while the game runs",
             mode == 2 ? "adaptive" : mode ? "locked" : "off");
    } else {
        return false;
    }
    return true;
}

static void applyLive(CarafeCatalog* catalog, const CarafeSetting* setting) {
    if (setting->file == CarafeFileKeys) {
        applyKeysLive(catalog);
    } else if (followLive(catalog, setting)) {
        applyOneKeyToDisk(setting->file, setting->key, setting->current_text[0] == '\0' ? "-" : setting->current_text);
        removeChange(setting->file, setting->key);
        carafeSaveChanges();
    }
}

bool carafeSettingSet(CarafeCatalog* catalog, int index, int value) {
    if (index < 0 || index >= catalog->setting_count) {
        return false;
    }
    CarafeSetting* setting = &catalog->settings[index];
    if (value < 0 || value >= setting->value_count) {
        return false;
    }
    const char* text = setting->values[value].text;
    if (!recordChange(setting->file, setting->key, text)) {
        return false;
    }
    setting->current = value;
    snprintf(setting->current_text, sizeof(setting->current_text), "%s", strcmp(text, "-") == 0 ? "" : text);
    carafeSaveChanges();
    if (setting->now) {
        applyLive(catalog, setting);
    }
    return true;
}

bool carafeSettingPending(const CarafeSetting* setting) {
    return (!setting->now || settingLater(setting)) && (setting->current != setting->start
        || (setting->current < 0 && strcmp(setting->current_text, setting->start_text) != 0));
}

int carafePendingCount(const CarafeCatalog* catalog) {
    int count = 0;
    for (int i = 0; i < catalog->setting_count; i++) {
        count += carafeSettingPending(&catalog->settings[i]);
    }
    return count;
}

int carafePresetCurrent(const CarafeCatalog* catalog, const CarafeSection* section) {
    for (int p = 0; p < section->preset_count; p++) {
        const CarafePreset* preset = &section->presets[p];
        bool all = true;
        for (int i = 0; i < preset->set_count && all; i++) {
            all = catalog->settings[preset->sets[i].setting].current == preset->sets[i].value;
        }
        if (all) {
            for (int r = 0; r < section->row_count && all; r++) {
                const CarafeRow* row = &section->rows[r];
                if (row->kind != CarafeRowSetting) {
                    continue;
                }
                const CarafeSetting* s = &catalog->settings[row->index];
                bool listed = false;
                for (int i = 0; i < preset->set_count; i++) {
                    listed |= preset->sets[i].setting == row->index;
                }
                bool counted = false;
                for (int q = 0; q < section->preset_count && !counted; q++) {
                    for (int i = 0; i < section->presets[q].set_count; i++) {
                        counted |= section->presets[q].sets[i].setting == row->index;
                    }
                }
                if (counted && !listed) {
                    all = s->current == (s->default_index >= 0 ? s->default_index : 0);
                }
            }
        }
        if (all) {
            return p;
        }
    }
    return -1;
}

bool carafePresetApply(CarafeCatalog* catalog, const CarafePreset* preset) {
    bool ok = true;
    const CarafeSection* section = NULL;
    for (int s = 0; s < catalog->section_count && section == NULL; s++) {
        for (int p = 0; p < catalog->sections[s].preset_count; p++) {
            if (&catalog->sections[s].presets[p] == preset) {
                section = &catalog->sections[s];
                break;
            }
        }
    }
    if (section != NULL) {
        for (int q = 0; q < section->preset_count; q++) {
            const CarafePreset* other = &section->presets[q];
            for (int i = 0; i < other->set_count; i++) {
                int setting = other->sets[i].setting;
                bool listed = false;
                for (int j = 0; j < preset->set_count; j++) {
                    if (preset->sets[j].setting == setting) {
                        listed = true;
                        break;
                    }
                }
                if (!listed) {
                    const CarafeSetting* st = &catalog->settings[setting];
                    int def = st->default_index >= 0 && st->default_index < st->value_count ? st->default_index : 0;
                    ok &= carafeSettingSet(catalog, setting, def);
                }
            }
        }
    }
    for (int i = 0; i < preset->set_count; i++) {
        ok &= carafeSettingSet(catalog, preset->sets[i].setting, preset->sets[i].value);
    }
    return ok;
}

bool carafeBindingSet(CarafeCatalog* catalog, bool pad, int source, const CarafeChord* chord) {
    if (catalog == NULL || source < 0 || source >= CARAFE_SOURCES) {
        return false;
    }
    char key[KEY_SIZE];
    char value[CARAFE_VALUE_SIZE];
    snprintf(key, sizeof(key), "%s.%s", pad ? "pad" : "key", carafe_source_names[source]);
    if (chord == NULL) {
        snprintf(value, sizeof(value), "-");
    } else {
        chordText(chord, value, sizeof(value));
    }
    if (!recordChange(CarafeFileKeys, key, value)) {
        return false;
    }
    carafeSaveChanges();
    applyKeysLive(catalog);
    return true;
}

_Static_assert(CARAFE_SHORTCUTS == INPUT_SHORTCUT_MAX, "a slot of the menu for every shortcut");
_Static_assert(CARAFE_CHORD_MAX == INPUT_CHORD_MAX, "a shortcut's keys fit a chord");

int carafeShortcutChoices(CarafeShortcut* out, int max) {
    /* D-pad up, down, left and right (input_sources). */
    static const int DOUBLES[INPUT_SHORTCUT_DOUBLE_CHOICES] = { 12, 13, 14, 15 };
    int count = 0;
    for (int i = 0; i < INPUT_SHORTCUT_CHOICES && count < max; i++) {
        out[count++] = (CarafeShortcut){ input_shortcut_choices[i], false, { { 0 }, 0 } };
    }
    for (int i = 0; i < INPUT_SHORTCUT_DOUBLE_CHOICES && count < max; i++) {
        out[count++] = (CarafeShortcut){ input_sources[DOUBLES[i]].button, true, { { 0 }, 0 } };
    }
    return count;
}

void carafeShortcutButtonsLabel(const CarafeShortcut* shortcut, char* out, size_t size) {
    /* - and + first, as a shortcut starts with them. */
    static const struct {
        uint64_t button;
        const char* glyph;
    } GLYPHS[] = {
        { 1ull << 11, "−" }, { 1ull << 10, "+" }, { 1ull << 0, "A" }, { 1ull << 1, "B" }, { 1ull << 2, "X" },
        { 1ull << 3, "Y" }, { 1ull << 6, "L" }, { 1ull << 7, "R" }, { 1ull << 8, "ZL" }, { 1ull << 9, "ZR" },
        { 1ull << 4, "LS" }, { 1ull << 5, "RS" }, { 1ull << 13, "↑" }, { 1ull << 15, "↓" }, { 1ull << 12, "←" },
        { 1ull << 14, "→" },
    };
    size_t used = 0;
    out[0] = '\0';
    for (size_t i = 0; i < sizeof(GLYPHS) / sizeof(GLYPHS[0]) && used < size; i++) {
        if (!(shortcut->buttons & GLYPHS[i].button)) {
            continue;
        }
        if (shortcut->double_tap) {
            used += (size_t)snprintf(out + used, size - used, "%s %s", GLYPHS[i].glyph, GLYPHS[i].glyph);
        } else {
            used += (size_t)snprintf(out + used, size - used, "%s%s", used ? " · " : "", GLYPHS[i].glyph);
        }
    }
}

bool carafeShortcutSet(CarafeCatalog* catalog, int slot, const CarafeShortcut* shortcut) {
    if (catalog == NULL || slot < 0 || slot >= CARAFE_SHORTCUTS) {
        return false;
    }
    char key[KEY_SIZE];
    char value[CARAFE_VALUE_SIZE];
    snprintf(key, sizeof(key), "shortcut.%d", slot + 1);
    /* "none" empties the slot here even where the controls every game uses
     * have one in it (input_profile_apply). */
    snprintf(value, sizeof(value), "none");
    if (shortcut != NULL && shortcut->buttons && shortcut->keys.count > 0) {
        struct input_shortcut in = { .buttons = shortcut->buttons, .double_tap = shortcut->double_tap };
        struct launcher_kv* kv = calloc(1, sizeof(*kv));
        int count = shortcut->keys.count > INPUT_CHORD_MAX ? INPUT_CHORD_MAX : shortcut->keys.count;
        bool saved;
        for (int i = 0; i < count; i++) {
            in.keys.code[i] = shortcut->keys.code[i];
        }
        in.keys.count = (unsigned int)count;
        saved = kv != NULL && input_shortcut_save(kv, (unsigned int)slot, &in) &&
            launcher_kv_get(kv, key, value, sizeof(value)) != NULL;
        free(kv);
        if (!saved) {
            return false;
        }
    }
    if (!recordChange(CarafeFileKeys, key, value)) {
        return false;
    }
    carafeSaveChanges();
    applyKeysLive(catalog);
    note("[CARAFE] settings menu: shortcut %d is %s", slot + 1, value);
    return true;
}

_Static_assert(CARAFE_HOTBAR_SLOTS == INPUT_HOTBAR_SLOTS, "a slot of the menu for every one of the hotbar");
_Static_assert(sizeof(((CarafeHotbarSlot*)0)->name) == INPUT_HOTBAR_NAME_MAX, "a slot's name fits");
/* "0x10c+0x10c+0x10c+0x10c:" and the name. */
_Static_assert(6 * INPUT_CHORD_MAX + INPUT_HOTBAR_NAME_MAX <= CARAFE_VALUE_SIZE, "a slot's value fits");

static int hotbarMode(const CarafeCatalog* catalog) {
    int index = carafeCatalogFindKey(catalog, CarafeFileKeys, "hotbar");
    const CarafeSetting* setting = index >= 0 ? &catalog->settings[index] : NULL;
    return setting != NULL && setting->current >= 0 ? atoi(setting->values[setting->current].text) : INPUT_HOTBAR_OFF;
}

bool carafeHotbarOn(const CarafeCatalog* catalog) {
    return hotbarMode(catalog) != INPUT_HOTBAR_OFF;
}

void carafeHotbarButtonsLabel(const CarafeCatalog* catalog, int slot, char* out, size_t size) {
    /* In the order of input_hotbar_sources. */
    static const char* const GLYPHS[INPUT_HOTBAR_BUTTONS] = { "←", "↑", "→", "↓", "Y", "X", "A", "B" };
    char held[32];
    out[0] = '\0';
    if (slot < 0 || slot >= CARAFE_HOTBAR_SLOTS) {
        return;
    }
    input_hotbar_set_label(hotbarMode(catalog), (unsigned int)slot / INPUT_HOTBAR_BUTTONS, " > ", held, sizeof(held));
    snprintf(out, size, "%s · %s", held, GLYPHS[slot % INPUT_HOTBAR_BUTTONS]);
}

bool carafeHotbarKey(unsigned int code) {
    return code < INPUT_MOUSE_UP || code > INPUT_MOUSE_MOVE_RIGHT;
}

bool carafeHotbarSet(CarafeCatalog* catalog, int slot, const CarafeChord* keys) {
    if (catalog == NULL || slot < 0 || slot >= CARAFE_HOTBAR_SLOTS) {
        return false;
    }
    char key[KEY_SIZE];
    char value[CARAFE_VALUE_SIZE];
    struct input_hotbar_slot in = { 0 };
    struct launcher_kv* kv = calloc(1, sizeof(*kv));
    snprintf(key, sizeof(key), "hotbar.%d", slot + 1);
    if (keys != NULL && keys->count > 0) {
        int count = keys->count > INPUT_CHORD_MAX ? INPUT_CHORD_MAX : keys->count;
        for (int i = 0; i < count; i++) {
            in.keys.code[i] = keys->code[i];
        }
        in.keys.count = (unsigned int)count;
        memcpy(in.name, catalog->hotbar[slot].name, sizeof(in.name));
    }
    /* An empty one is "none", as an empty shortcut. */
    bool saved = kv != NULL && input_hotbar_save(kv, (unsigned int)slot, &in) &&
        launcher_kv_get(kv, key, value, sizeof(value)) != NULL;
    free(kv);
    if (!saved || !recordChange(CarafeFileKeys, key, value)) {
        return false;
    }
    carafeSaveChanges();
    applyKeysLive(catalog);
    note("[CARAFE] settings menu: hotbar slot %d is %s", slot + 1, value);
    return true;
}

void carafeChordLabel(const CarafeCatalog* catalog, bool pad, const CarafeChord* chord, char* out, size_t size) {
    static const char* const NONE[] = {
        "Нет", "None", "无", "なし", "없음", "無", "Aucun", "Aucun", "Keine", "Nessuno", "Ninguno", "Ninguno", "Geen",
        "Nenhum", "Nenhum",
    };
    _Static_assert(sizeof(NONE) / sizeof(NONE[0]) == CarafeLanguageCount, "a word for every language");
    if (chord->count == 0) {
        snprintf(out, size, "%s", NONE[carafeLanguage()]);
        return;
    }
    size_t used = 0;
    out[0] = '\0';
    for (int i = 0; i < chord->count && used < size; i++) {
        const char* label = NULL;
        const CarafeKey* list = pad ? catalog->pads : catalog->keys;
        int count = pad ? catalog->pad_count : catalog->key_count;
        for (int k = 0; k < count && label == NULL; k++) {
            if (list[k].code == chord->code[i]) {
                label = carafeText(list[k].label);
            }
        }
        char fallback[16];
        if (label == NULL) {
            snprintf(fallback, sizeof(fallback), "0x%x", chord->code[i]);
            label = fallback;
        }
        used += (size_t)snprintf(out + used, size - used, "%s%s", i ? " + " : "", label);
    }
}

bool carafeUndoPending(CarafeCatalog* catalog) {
    for (int i = 0; i < catalog->setting_count; i++) {
        CarafeSetting* s = &catalog->settings[i];
        if (!carafeSettingPending(s)) {
            continue;
        }
        removeChange(s->file, s->key);
        s->current = s->start;
        snprintf(s->current_text, sizeof(s->current_text), "%s", s->start_text);
    }
    return carafeSaveChanges();
}

static void stripKeysFromFile(const CarafeCatalog* catalog, const char* path) {
    char* disk = readWhole(path, FILE_LIMIT);
    if (disk == NULL) {
        return;
    }
    for (int i = 0; i < catalog->setting_count; i++) {
        if (catalog->settings[i].file == CarafeFileKeys) {
            char* next = textSet(disk, catalog->settings[i].key, NULL);
            if (next != NULL) {
                free(disk);
                disk = next;
            }
        }
    }
    for (int s = 0; s < CARAFE_SOURCES; s++) {
        char k[KEY_SIZE];
        snprintf(k, sizeof(k), "%s", carafe_source_names[s]);
        char* legacy = textSet(disk, k, NULL);
        if (legacy != NULL) {
            free(disk);
            disk = legacy;
        }
        snprintf(k, sizeof(k), "key.%s", carafe_source_names[s]);
        char* next = textSet(disk, k, NULL);
        if (next != NULL) {
            free(disk);
            disk = next;
        }
        snprintf(k, sizeof(k), "pad.%s", carafe_source_names[s]);
        next = textSet(disk, k, NULL);
        if (next != NULL) {
            free(disk);
            disk = next;
        }
    }
    if (disk[0] == '\0') {
        removeWhole(path);
    } else {
        writeWhole(path, disk);
    }
    free(disk);
}

bool carafeResetAll(CarafeCatalog* catalog, bool live) {
    carafeRegistryReset();
    g_change_count = 0;
    bool ok = carafeSaveChanges();
    char trial[PATH_SIZE];
    volatilePath("trial.txt", trial, sizeof(trial));
    removeWhole(trial);
    CarafeCatalog* owned = NULL;
    if (catalog == NULL) {
        owned = carafeCatalogLoad();
        catalog = owned;
        if (catalog == NULL) {
            return ok;
        }
    }
    for (int f = 0; f < CarafeFileCount; f++) {
        if ((CarafeFile)f == CarafeFileKeys) {
            char path[PATH_SIZE];
            if (filePath(CarafeFileKeys, path, sizeof(path))) {
                stripKeysFromFile(catalog, path);
                char prog_path[PATH_SIZE];
                if (filePath(CarafeFileProgram, prog_path, sizeof(prog_path)) && strcmp(prog_path, path) != 0) {
                    stripKeysFromFile(catalog, prog_path);
                }
            }
        }
        for (int i = 0; i < catalog->setting_count; i++) {
            CarafeSetting* s = &catalog->settings[i];
            if (s->file != (CarafeFile)f) {
                continue;
            }
            int def = (s->base >= 0 && s->base < s->value_count) ? s->base
                : (s->default_index >= 0 && s->default_index < s->value_count ? s->default_index : 0);
            if (s->now) {
                if ((CarafeFile)f != CarafeFileKeys) {
                    applyOneKeyToDisk((CarafeFile)f, s->key, "-");
                }
                s->current = def;
                s->start = def;
                s->current_text[0] = '\0';
                s->start_text[0] = '\0';
            } else {
                recordChange(s->file, s->key, "-");
                s->current = def;
                s->current_text[0] = '\0';
                if (!live) {
                    s->start = def;
                    s->start_text[0] = '\0';
                }
            }
        }
    }
    if (!live && g_change_count > 0) {
        applyPendingArrayToDisk();
        g_change_count = 0;
    }
    carafeSaveChanges();
    free(g_effective[CarafeFileKeys]);
    g_effective[CarafeFileKeys] = effectiveText(CarafeFileKeys);
    loadBindings(catalog, g_effective[CarafeFileKeys]);
    if (live) {
        applyKeysLive(catalog);
        for (int i = 0; i < catalog->setting_count; i++) {
            const CarafeSetting* s = &catalog->settings[i];
            if (s->now && s->file != CarafeFileKeys) {
                followLive(catalog, s);
            }
        }
    }
    if (owned != NULL) {
        carafeCatalogFree(owned);
    }
    return ok;
}

bool carafeRestartRequested(void) {
    return g_restart;
}

static bool hasTrialEntry(const Change* list, int count, CarafeFile file, const char* key) {
    for (int i = 0; i < count; i++) {
        if (list[i].file == file && strcasecmp(list[i].key, key) == 0) {
            return true;
        }
    }
    return false;
}

void carafeTrialWrite(bool trial) {
    char path[PATH_SIZE];
    volatilePath("trial.txt", path, sizeof(path));
    if (trial) {
        loadChanges();
        Change* prevs = calloc(MAX_CHANGES, sizeof(Change));
        int prev_count = 0;
        if (prevs != NULL) {
            char* existing = readWhole(path, FILE_LIMIT);
            if (existing != NULL) {
                prev_count = parseChangesText(existing, prevs, MAX_CHANGES);
                free(existing);
            }
            for (int i = 0; i < g_change_count && prev_count < MAX_CHANGES; i++) {
                if (hasTrialEntry(prevs, prev_count, g_changes[i].file, g_changes[i].key)) {
                    continue;
                }
                char prev[CARAFE_VALUE_SIZE] = "";
                const char* src = g_snapshot_disk[g_changes[i].file];
                bool had = src != NULL && textValue(src, g_changes[i].key, prev, sizeof(prev));
                prevs[prev_count].file = g_changes[i].file;
                snprintf(prevs[prev_count].key, sizeof(prevs[prev_count].key), "%s", g_changes[i].key);
                snprintf(prevs[prev_count].value, sizeof(prevs[prev_count].value), "%s",
                    (had && prev[0] != '\0') ? prev : "-");
                prev_count++;
            }
        }
        char* text = changesTextOf(prevs, prev_count);
        if (text != NULL) {
            writeWhole(path, text);
        }
        free(text);
        free(prevs);
    } else {
        removeWhole(path);
    }
    carafeSettingsFlush();
    carafeOverlayCommit("before restarting with new settings");
}

void carafeRequestRestart(bool trial) {
    carafeTrialWrite(trial);
    if (g_change_count > 0) {
        applyPendingArrayToDisk();
        g_change_count = 0;
        carafeSaveChanges();
        carafeSettingsFlush();
    }
    g_restart = true;
    if (wine_nx_request_quit != NULL) {
        wine_nx_request_quit("restart with new settings");
    }
}

bool carafeTrialActive(void) {
    return g_trial_active && !__atomic_load_n(&g_trial_done, __ATOMIC_ACQUIRE);
}

bool carafeTrialRead(char* out, size_t size) {
    char path[PATH_SIZE];
    volatilePath("trial.txt", path, sizeof(path));
    char* text = readWhole(path, FILE_LIMIT);
    if (text == NULL) {
        return false;
    }
    snprintf(out, size, "%s", text);
    free(text);
    return true;
}

void carafeTrialClear(void) {
    char path[PATH_SIZE];
    volatilePath("trial.txt", path, sizeof(path));
    removeWhole(path);
    __atomic_store_n(&g_trial_done, true, __ATOMIC_RELEASE);
    carafeRegistryTrialClear();
}

unsigned int carafeFailures(void) {
    char path[PATH_SIZE];
    volatilePath("failures.txt", path, sizeof(path));
    char* text = readWhole(path, 32);
    unsigned int count = text != NULL ? (unsigned int)strtoul(text, NULL, 10) : 0;
    free(text);
    return count;
}

unsigned int carafeFailuresAdd(void) {
    unsigned int count = carafeFailures() + 1;
    char path[PATH_SIZE];
    volatilePath("failures.txt", path, sizeof(path));
    char text[16];
    snprintf(text, sizeof(text), "%u\n", count);
    writeWhole(path, text);
    return count;
}

void carafeFailuresClear(void) {
    char path[PATH_SIZE];
    volatilePath("failures.txt", path, sizeof(path));
    removeWhole(path);
}

void carafeSettingsFlush(void) {
    int lost = storeFlush(true);
    if (lost > 0) {
        note("[CARAFE] settings: the card did not take %d file(s)", lost);
    }
}

void carafeSettingsEnd(void) {
    storeBehind(false);
    carafeSettingsFlush();
}

void carafeSettingsTick(void) {
    storeBehind(true);
    if (__atomic_exchange_n(&g_controls_due, false, __ATOMIC_ACQ_REL)) {
        carafeSettingsFlush();
        controlsFollow();
    } else if (storeKeeps()) {
        int lost = storeFlush(false);
        if (lost > 0) {
            note("[CARAFE] settings: the card did not take %d file(s)", lost);
        }
    }
    if (!__atomic_load_n(&g_changes_loaded, __ATOMIC_ACQUIRE)
        || __atomic_load_n(&g_trial_tick_cleared, __ATOMIC_ACQUIRE)) {
        return;
    }
    pthread_mutex_lock(&g_tick_lock);
    if (__atomic_load_n(&g_changes_loaded, __ATOMIC_ACQUIRE)
        && !__atomic_load_n(&g_trial_tick_cleared, __ATOMIC_ACQUIRE)
        && armTicksToNs(armGetSystemTick() - g_start_tick) >= (u64)TRIAL_SECONDS * 1000000000ULL) {
        __atomic_store_n(&g_trial_tick_cleared, true, __ATOMIC_RELEASE);
        if (g_trial_active && !__atomic_load_n(&g_trial_done, __ATOMIC_ACQUIRE)) {
            carafeTrialClear();
            note("[CARAFE] settings: the trial run lasted %d s, its settings stay", TRIAL_SECONDS);
        }
        carafeFailuresClear();
    }
    pthread_mutex_unlock(&g_tick_lock);
}
