/* A test of the filesystem of the guest.
 *
 * The test uses the functions of nn::fs through their mangled names, the way the
 * game does, and checks that they find and read the files of the game's own
 * directory.
 *
 * Build and run it with tools/sdk/test_nnfs.py
 */
#include "nn_stub.h"
#include "nnfs.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The functions of nn::fs, with the names the game uses. */
void _ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci(int64_t *handle, const char *path, int mode);
void _ZN2nn2fs9CloseFileENS0_10FileHandleE(int64_t handle);
void _ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm(uint64_t *read, int64_t handle,
                                               int64_t offset, void *buffer,
                                               uint64_t size);
void _ZN2nn2fs11GetFileSizeEPlNS0_10FileHandleE(int64_t *size, int64_t handle);
void _ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci(int64_t *handle,
                                                          const char *path, int mode);
void _ZN2nn2fs14CloseDirectoryENS0_15DirectoryHandleE(int64_t handle);
void _ZN2nn2fs22GetDirectoryEntryCountEPlNS0_15DirectoryHandleE(int64_t *count,
                                                                 int64_t handle);
void _ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc(int64_t *type,
                                                           const char *path);
void _ZN2nn2fs8MountRomEPKcPvm(const char *name, void *header, uint64_t size);
void _ZN2nn2fs13ReadDirectoryEPlPNS0_14DirectoryEntryENS0_15DirectoryHandleEl(
    int64_t *read, void *entries, int64_t handle, int64_t count);

static int failures = 0;

static void check(const char *what, int good)
{
    printf("%s: %s\n", what, good ? "yes" : "NO");
    if (!good)
        failures++;
}

/* the layout of one entry of a directory, as the SDK has it */
typedef struct {
    char name[0x100];
    int64_t type;
} Entry;

int main(int argc, char **argv)
{
    const char *root = (argc > 1) ? argv[1] : "D:/Games/onetwoswitch-recomp/game_data/romfs";
    nnfs_set_romfs_root(root);
    printf("the root of the rom filesystem: %s\n", nnfs_romfs_root());
    check("the root is there", nnfs_exists(nnfs_romfs_root()));

    /* the game mounts the rom filesystem */
    _ZN2nn2fs8MountRomEPKcPvm("romfs", NULL, 0);
    check("the rom filesystem is mounted", nnfs_exists("romfs:/boot.lua"));

    /* a file is opened and read */
    int64_t handle = 0;
    _ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci(&handle, "romfs:/boot.lua", 0);
    check("the file is opened", handle != 0);
    if (handle == 0)
        return 1;

    int64_t size = -1;
    _ZN2nn2fs11GetFileSizeEPlNS0_10FileHandleE(&size, handle);
    check("the size of the file is known", size > 0);
    printf("  the size is %lld\n", (long long)size);

    char buffer[64];
    uint64_t got = 0;
    _ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm(&got, handle, 0, buffer, 16);
    check("the file is read", got == 16);
    printf("  the first bytes: %.16s\n", buffer);

    /* the read starts where the game says */
    uint64_t got2 = 0;
    _ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm(&got2, handle, 4, buffer, 8);
    check("the read starts at the place that was asked for", got2 == 8);
    check("the second read is four bytes further",
          memcmp(buffer, "boot.lua", 8) != 0);

    _ZN2nn2fs9CloseFileENS0_10FileHandleE(handle);

    /* a file that is not there */
    int64_t missing = 0;
    _ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci(&missing, "romfs:/not/here.txt", 0);
    check("a file that is not there is not opened", missing == 0);

    /* where the paths go */
    {
        char where[1024];
        nnfs_resolve("romfs:/movie/movie", where, sizeof where);
        printf("  romfs:/movie/movie -> %s\n", where);
        nnfs_resolve("romfs:/boot.lua", where, sizeof where);
        printf("  romfs:/boot.lua -> %s\n", where);
    }

    /* a directory is opened and read */
    int64_t directory = 0;
    _ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci(&directory,
                                                          "romfs:/movie/movie", 0);
    check("the directory is opened", directory != 0);
    if (directory == 0)
        return 1;

    int64_t count = -1;
    _ZN2nn2fs22GetDirectoryEntryCountEPlNS0_15DirectoryHandleE(&count, directory);
    check("the number of entries is known", count > 0);
    printf("  the directory has %lld entries\n", (long long)count);

    Entry entries[8];
    memset(entries, 0, sizeof entries);
    int64_t read = 0;
    _ZN2nn2fs13ReadDirectoryEPlPNS0_14DirectoryEntryENS0_15DirectoryHandleEl(
        &read, entries, directory, 8);
    check("the entries are read", read > 0 && read <= 8);
    printf("  the first entry: %s (kind %lld)\n", entries[0].name,
           (long long)entries[0].type);
    check("the first entry has a name", entries[0].name[0] != 0);
    check("the first entry is a file", entries[0].type == 1);

    _ZN2nn2fs14CloseDirectoryENS0_15DirectoryHandleE(directory);

    /* the kind of a thing */
    int64_t type = 0;
    _ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc(&type, "romfs:/boot.lua");
    check("a file is a file", type == 1);
    _ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc(&type, "romfs:/movie");
    check("a directory is a directory", type == 2);

    printf("\n%d failures\n", failures);
    return failures ? 1 : 0;
}
