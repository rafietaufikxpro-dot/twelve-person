/* The filesystem of the guest: the part of nn::fs that the game uses.
 *
 * The guest runs on the host, so its files are the host's files. The guest asks for
 * a path like "romfs:/movie/movie/MC_MVP00.mp4"; the runtime finds the mount the
 * name belongs to and opens the file under it on the host.
 *
 * The mounts are:
 *   - the rom filesystem, which is the game's own directory on the host,
 *   - the save data, which is a directory the runtime makes for the account,
 *   - the add-on content, which the game does not use here.
 *
 * The names of the mounts are what the game gives when it mounts them, so the
 * runtime keeps them and the paths are looked up in that order.
 */
#include "nnfs.h"
#include "nn_stub.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#include <io.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

/* ---- the mounts ---- */

#define MAX_MOUNTS 16
#define NNFS_PATH_MAX 1024

typedef struct {
    char name[64];
    char root[NNFS_PATH_MAX];   /* where the mount is on the host */
    int  used;
} Mount;

static Mount g_mounts[MAX_MOUNTS];
static uint32_t g_mount_count = 0;

/* the directory the rom filesystem is in. The runtime is told where it is when it
   starts; until then the files cannot be found. */
static char g_romfs_root[NNFS_PATH_MAX] = "";

void nnfs_set_romfs_root(const char *path)
{
    if (!path)
        return;
    size_t size = strlen(path);
    if (size >= sizeof g_romfs_root)
        size = sizeof g_romfs_root - 1;
    memcpy(g_romfs_root, path, size);
    g_romfs_root[size] = 0;
    /* the trailing slash is taken off, so the paths can be joined with one */
    while (size > 0 && (g_romfs_root[size - 1] == '/' || g_romfs_root[size - 1] == '\\')) {
        g_romfs_root[size - 1] = 0;
        size--;
    }
}

const char *nnfs_romfs_root(void)
{
    return g_romfs_root;
}

/* The mount that goes with a name, or NULL. */
static Mount *mount_find(const char *name)
{
    if (!name || !*name)
        return NULL;
    for (uint32_t i = 0; i < g_mount_count; i++) {
        if (g_mounts[i].used && strcmp(g_mounts[i].name, name) == 0)
            return &g_mounts[i];
    }
    return NULL;
}

/* The mount is made under a name. When the name is already used, the old one is
   replaced. */
static Mount *mount_add(const char *name, const char *root)
{
    if (!name || !*name || !root || !*root)
        return NULL;

    Mount *m = mount_find(name);
    if (!m) {
        if (g_mount_count >= MAX_MOUNTS)
            return NULL;
        m = &g_mounts[g_mount_count++];
        m->used = 1;
    }
    size_t size = strlen(name);
    if (size >= sizeof m->name)
        size = sizeof m->name - 1;
    memcpy(m->name, name, size);
    m->name[size] = 0;

    size = strlen(root);
    if (size >= sizeof m->root)
        size = sizeof m->root - 1;
    memcpy(m->root, root, size);
    m->root[size] = 0;
    return m;
}

/* Whether a thing is there on the host. */
static int path_exists(const char *path)
{
#ifdef _WIN32
    DWORD attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES;
#else
    struct stat st;
    return stat(path, &st) == 0;
#endif
}

/* ---- the paths ---- */

/* The path of the guest is "name:/the/rest", or just "the/rest" when the game does
   not say which mount it means. The host path is written to out. */
static int path_exists(const char *path);

int nnfs_resolve(const char *guest_path, char *out, size_t out_size)
{
    if (!guest_path || !out || out_size == 0)
        return 0;

    const char *colon = strchr(guest_path, ':');
    if (colon && colon > guest_path) {
        /* the name of the mount is in front of the colon */
        char name[64];
        size_t size = (size_t)(colon - guest_path);
        if (size >= sizeof name)
            return 0;
        memcpy(name, guest_path, size);
        name[size] = 0;

        Mount *m = mount_find(name);
        if (!m) {
            /* a mount that was never made: the rom filesystem is the one the game
               means when it does not say */
            m = mount_find("romfs");
            if (!m && g_mount_count == 1 && g_mounts[0].used)
                m = &g_mounts[0];
        }
        if (!m)
            return 0;

        const char *rest = colon + 1;
        while (*rest == '/')
            rest++;
        if (snprintf(out, out_size, "%s/%s", m->root, rest) < 0)
            return 0;
        return 1;
    }

    /* no mount in the path: every mount is tried, the first one that has the file
       wins. The rom filesystem is tried first. */
    for (uint32_t i = 0; i < g_mount_count; i++) {
        if (!g_mounts[i].used)
            continue;
        if (snprintf(out, out_size, "%s/%s", g_mounts[i].root, guest_path) < 0)
            continue;
        if (path_exists(out))
            return 1;
    }

    /* nothing found: the path is still made up, so the caller can report it */
    if (g_mount_count == 0)
        return 0;
    snprintf(out, out_size, "%s/%s", g_mounts[0].root, guest_path);
    return 1;
}

/* Whether a thing is there. The path can be the guest's (with a mount in it) or
   the host's, so both are tried. */
int nnfs_exists(const char *path)
{
    if (!path)
        return 0;

    /* the host's path */
    if (path_exists(path))
        return 1;

    /* the guest's path */
    char resolved[NNFS_PATH_MAX];
    if (nnfs_resolve(path, resolved, sizeof resolved))
        return path_exists(resolved);
    return 0;
}

/* ---- the open files ---- */

#define MAX_FILES 256

typedef struct {
    void *handle;       /* the host's handle */
    int64_t size;
    int used;
} GuestFile;

static GuestFile g_files[MAX_FILES];

static GuestFile *file_slot(void)
{
    for (uint32_t i = 0; i < MAX_FILES; i++) {
        if (!g_files[i].used) {
            g_files[i].used = 1;
            return &g_files[i];
        }
    }
    return NULL;
}

static GuestFile *file_get(int64_t handle)
{
    if (handle <= 0 || handle > MAX_FILES)
        return NULL;
    GuestFile *f = &g_files[handle - 1];
    if (!f->used)
        return NULL;
    return f;
}

/* The file of the guest is opened on the host. The handle the guest gets is the
   number of the slot, so it is never 0, which is what the SDK says about an
   invalid handle. */
int nnfs_open_file(const char *guest_path, int write, int64_t *out_handle)
{
    char path[NNFS_PATH_MAX];
    int resolved = nnfs_resolve(guest_path, path, sizeof path);
    printf("  [nnfs] OpenFile guest=\"%s\" resolved=%d host=\"%s\" write=%d\n",
           guest_path ? guest_path : "(null)", resolved, resolved ? path : "", write);
    fflush(stdout);
    if (!resolved)
        return 0;

    GuestFile *f = file_slot();
    if (!f)
        return 0;

    FILE *fp = fopen(path, write ? "r+b" : "rb");
    if (!fp && write)
        fp = fopen(path, "w+b");
    if (!fp) {
        f->used = 0;
        return 0;
    }

    fseek(fp, 0, SEEK_END);
    f->size = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    f->handle = fp;

    *out_handle = (int64_t)(f - g_files) + 1;
    printf("  [nnfs] OpenFile \"%s\" -> handle=%lld size=%lld\n",
           guest_path ? guest_path : "", (long long)*out_handle, (long long)f->size);
    fflush(stdout);
    return 1;
}

int nnfs_close_file(int64_t handle)
{
    GuestFile *f = file_get(handle);
    if (!f)
        return 0;
    if (f->handle)
        fclose((FILE *)f->handle);
    f->handle = NULL;
    f->used = 0;
    return 1;
}

int64_t nnfs_file_size(int64_t handle)
{
    GuestFile *f = file_get(handle);
    if (!f)
        return -1;
    return f->size;
}

/* The read starts at the place the game says, so the game can read a file from
   several places at once. */
int nnfs_read_file(int64_t handle, int64_t offset, void *buffer, uint64_t size,
                   uint64_t *out_read)
{
    GuestFile *f = file_get(handle);
    if (!f)
        return 0;
    FILE *fp = (FILE *)f->handle;
    if (!fp)
        return 0;
    if (offset < 0)
        offset = 0;
    if (fseek(fp, (long)offset, SEEK_SET) != 0)
        return 0;
    size_t got = fread(buffer, 1, (size_t)size, fp);
    if (out_read)
        *out_read = (uint64_t)got;
    return 1;
}

int nnfs_write_file(int64_t handle, int64_t offset, const void *buffer,
                    uint64_t size, uint64_t *out_written)
{
    GuestFile *f = file_get(handle);
    if (!f)
        return 0;
    FILE *fp = (FILE *)f->handle;
    if (!fp)
        return 0;
    if (offset < 0)
        offset = 0;
    if (fseek(fp, (long)offset, SEEK_SET) != 0)
        return 0;
    size_t put = fwrite(buffer, 1, (size_t)size, fp);
    fflush(fp);
    if (out_written)
        *out_written = (uint64_t)put;
    return 1;
}

int nnfs_flush_file(int64_t handle)
{
    GuestFile *f = file_get(handle);
    if (!f || !f->handle)
        return 0;
    fflush((FILE *)f->handle);
    return 1;
}

int nnfs_set_file_size(int64_t handle, int64_t size)
{
    GuestFile *f = file_get(handle);
    if (!f || !f->handle)
        return 0;
    FILE *fp = (FILE *)f->handle;
    if (fseek(fp, (long)size, SEEK_SET) != 0)
        return 0;
#ifdef _WIN32
    if (_chsize_s(_fileno(fp), (long)size) != 0)
        return 0;
#else
    if (ftruncate(fileno(fp), (long)size) != 0)
        return 0;
#endif
    f->size = size;
    return 1;
}

/* ---- the open directories ---- */

#define MAX_DIRECTORIES 64

typedef struct {
    char path[NNFS_PATH_MAX];
    int used;
} OpenDirectory;

static OpenDirectory g_directories[MAX_DIRECTORIES];

int nnfs_open_directory(const char *guest_path, char *out_path, size_t out_size)
{
    char path[NNFS_PATH_MAX];
    if (!nnfs_resolve(guest_path, path, sizeof path))
        return 0;
    if (!nnfs_exists(path))
        return 0;

    for (uint32_t i = 0; i < MAX_DIRECTORIES; i++) {
        if (g_directories[i].used)
            continue;
        g_directories[i].used = 1;
        size_t size = strlen(path);
        if (size >= sizeof g_directories[i].path)
            size = sizeof g_directories[i].path - 1;
        memcpy(g_directories[i].path, path, size);
        g_directories[i].path[size] = 0;
        if (out_path)
            snprintf(out_path, out_size, "%s", path);
        return (int)(i + 1);
    }
    return 0;
}

int nnfs_close_directory(int64_t handle)
{
    if (handle <= 0 || handle > MAX_DIRECTORIES)
        return 0;
    g_directories[handle - 1].used = 0;
    return 1;
}

/* The names of the files in a directory. The list is built when the directory is
   opened, so it stays the same while the game reads it. */
typedef struct {
    char name[256];
    int is_directory;
} Entry;

static Entry g_entries[MAX_DIRECTORIES][4096];
static int g_entry_count[MAX_DIRECTORIES];

static void list_directory(int slot, const char *path)
{
    g_entry_count[slot] = 0;
#ifdef _WIN32
    /* the name of the folder is put after a star, so the system gives every file in
       it, not the folder itself */
    char pattern[NNFS_PATH_MAX + 4];
    snprintf(pattern, sizeof pattern, "%s\\*", path);
    WIN32_FIND_DATAA data;
    HANDLE find = FindFirstFileA(pattern, &data);
    if (find == INVALID_HANDLE_VALUE)
        return;
    do {
        if (strcmp(data.cFileName, ".") == 0 || strcmp(data.cFileName, "..") == 0)
            continue;
        int n = g_entry_count[slot];
        if (n >= 4096)
            break;
        snprintf(g_entries[slot][n].name, sizeof g_entries[slot][n].name, "%s",
                 data.cFileName);
        g_entries[slot][n].is_directory =
            (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
        g_entry_count[slot]++;
    } while (FindNextFileA(find, &data));
    FindClose(find);
#else
    DIR *dir = opendir(path);
    if (!dir)
        return;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        int n = g_entry_count[slot];
        if (n >= 4096)
            break;
        snprintf(g_entries[slot][n].name, sizeof g_entries[slot][n].name, "%s",
                 de->d_name);
        g_entries[slot][n].is_directory = 0;
        g_entry_count[slot]++;
    }
    closedir(dir);
#endif
}

int nnfs_directory_count(int64_t handle)
{
    if (handle <= 0 || handle > MAX_DIRECTORIES)
        return -1;
    OpenDirectory *d = &g_directories[handle - 1];
    if (!d->used)
        return -1;
    list_directory((int)handle - 1, d->path);
    return g_entry_count[handle - 1];
}

/* The entries are written into the guest's array. The layout of one entry is the
   one the SDK has: the name, then the kind, then the size of the file. */
int nnfs_read_directory(int64_t handle, void *entries, int64_t count,
                        int64_t *out_read)
{
    if (handle <= 0 || handle > MAX_DIRECTORIES)
        return 0;
    OpenDirectory *d = &g_directories[handle - 1];
    if (!d->used)
        return 0;

    int slot = (int)handle - 1;
    if (g_entry_count[slot] == 0)
        list_directory(slot, d->path);

    unsigned char *out = (unsigned char *)entries;
    int64_t done = 0;
    for (int64_t i = 0; i < count && i < g_entry_count[slot]; i++) {
        unsigned char *e = out + i * 0x110;
        memset(e, 0, 0x110);
        memcpy(e, g_entries[slot][i].name, strlen(g_entries[slot][i].name));
        /* the kind: 1 is a file, 2 is a directory */
        int64_t kind = g_entries[slot][i].is_directory ? 2 : 1;
        memcpy(e + 0x100, &kind, sizeof kind);
        done++;
    }
    if (out_read)
        *out_read = done;
    return 1;
}

int nnfs_entry_type(const char *guest_path, int64_t *out_type)
{
    char path[NNFS_PATH_MAX];
    if (!nnfs_resolve(guest_path, path, sizeof path))
        return 0;
    if (!nnfs_exists(path))
        return 0;

    int is_directory = 0;
#ifdef _WIN32
    DWORD attributes = GetFileAttributesA(path);
    if (attributes != INVALID_FILE_ATTRIBUTES)
        is_directory = (attributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
#else
    struct stat st;
    if (stat(path, &st) == 0)
        is_directory = S_ISDIR(st.st_mode) ? 1 : 0;
#endif
    *out_type = is_directory ? 2 : 1;
    return 1;
}

/* ---- the files that are made and removed ---- */

int nnfs_create_file(const char *guest_path, int64_t size)
{
    char path[NNFS_PATH_MAX];
    if (!nnfs_resolve(guest_path, path, sizeof path))
        return 0;
    FILE *fp = fopen(path, "w+b");
    if (!fp)
        return 0;
    if (size > 0) {
        if (fseek(fp, (long)(size - 1), SEEK_SET) != 0) {
            fclose(fp);
            return 0;
        }
        fputc(0, fp);
    }
    fclose(fp);
    return 1;
}

int nnfs_delete_file(const char *guest_path)
{
    char path[NNFS_PATH_MAX];
    if (!nnfs_resolve(guest_path, path, sizeof path))
        return 0;
    return remove(path) == 0;
}

int nnfs_create_directory(const char *guest_path)
{
    char path[NNFS_PATH_MAX];
    if (!nnfs_resolve(guest_path, path, sizeof path))
        return 0;
#ifdef _WIN32
    return _mkdir(path) == 0;
#else
    return mkdir(path, 0777) == 0;
#endif
}

/* ---- the forms the SDK has ---- */

/* The SDK has two forms of reading a file: one that gives the number of bytes
   that were read, and one that does not. These are the ones the game calls. */

int nnfs_get_file_size(int64_t *out_size, int64_t handle)
{
    int64_t size = nnfs_file_size(handle);
    if (size < 0)
        return 0;
    if (out_size)
        *out_size = size;
    return 1;
}

int nnfs_read_file_out(uint64_t *out_read, int64_t handle, int64_t offset,
                       void *buffer, uint64_t size)
{
    return nnfs_read_file(handle, offset, buffer, size, out_read);
}

int nnfs_read_file_no_count(int64_t handle, int64_t offset, void *buffer,
                           uint64_t size)
{
    return nnfs_read_file(handle, offset, buffer, size, NULL);
}

int nnfs_write_file_out(int64_t handle, int64_t offset, const void *buffer,
                        uint64_t size, uint64_t *out_written)
{
    return nnfs_write_file(handle, offset, buffer, size, out_written);
}

int nnfs_get_entry_type(int64_t *out_type, const char *path)
{
    int64_t t = 0;
    if (!nnfs_entry_type(path, &t))
        return 0;
    if (out_type)
        *(uint32_t *)out_type = (uint32_t)t;
    return 1;
}

int nnfs_get_directory_count(int64_t *out_count, int64_t handle)
{
    int count = nnfs_directory_count(handle);
    if (count < 0)
        return 0;
    if (out_count)
        *out_count = count;
    return 1;
}

int nnfs_read_directory_out(int64_t *out_read, void *entries, int64_t handle,
                            int64_t count)
{
    return nnfs_read_directory(handle, entries, count, out_read);
}

int nnfs_open_directory_out(int64_t *out_handle, const char *path)
{
    int handle = nnfs_open_directory(path, NULL, 0);
    if (handle <= 0)
        return 0;
    if (out_handle)
        *out_handle = handle;
    return 1;
}

/* ---- the mounts the game asks for ---- */

int nnfs_mount_rom(const char *name)
{
    if (!g_romfs_root[0])
        return 0;
    /* the name the game gives is kept; when the game does not give one, the
       rom filesystem is called "romfs", which is what the SDK says */
    if (!name || !*name)
        name = "romfs";
    return mount_add(name, g_romfs_root) != NULL;
}

int nnfs_mount_save_data(const char *name)
{
    if (!name || !*name)
        name = "save";
    char root[NNFS_PATH_MAX];
    const char *saves_dir = "d:/Games/onetwoswitch-recomp/save_data";
    snprintf(root, sizeof root, "%s/%s", saves_dir, name);
    /* Create persistent save directory outside game_data/romfs */
#ifdef _WIN32
    _mkdir(saves_dir);
    _mkdir(root);
#else
    mkdir(saves_dir, 0777);
    mkdir(root, 0777);
#endif
    fprintf(stderr, "  [nnfs] MountSaveData \"%s\" -> \"%s\"\n", name, root);
    return mount_add(name, root) != NULL;
}

int nnfs_commit_save_data(const char *name)
{
    for (int i = 0; i < MAX_FILES; i++) {
        if (g_files[i].used && g_files[i].handle) {
            fflush((FILE *)g_files[i].handle);
        }
    }
    fprintf(stderr, "  [nnfs] CommitSaveData \"%s\" flushed to disk\n", (name && *name) ? name : "save");
    return 1;
}

int nnfs_unmount(const char *name)
{
    Mount *m = mount_find(name);
    if (!m)
        return 0;
    m->used = 0;
    return 1;
}

/* The size of the cache of the rom filesystem: the size of the files on the host
   that were read, which the runtime does not keep, so it is zero. */
int nnfs_query_rom_cache_size(uint64_t *out_size)
{
    if (out_size)
        *out_size = 0;
    return 1;
}

/* ---- the reports ---- */

void nnfs_report(const char *what, const char *detail)
{
    nn_stub_report(what, (uint64_t)(uintptr_t)detail);
}
