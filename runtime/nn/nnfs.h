/* The filesystem of the guest: the part of nn::fs that the game uses.
 *
 * The guest runs on the host, so its files are the host's files. The guest asks for
 * a path like "romfs:/movie/movie/MC_MVP00.mp4"; the runtime finds the mount the
 * name belongs to and opens the file under it on the host.
 */
#ifndef NNFS_H
#define NNFS_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Where the game's own directory is on the host. The runtime is told this when it
   starts; until then the files cannot be found. */
void nnfs_set_romfs_root(const char *path);
const char *nnfs_romfs_root(void);

/* The path of the guest is turned into the path of the host. */
int nnfs_resolve(const char *guest_path, char *out, size_t out_size);
int nnfs_exists(const char *path);

/* The open files. The handle is never 0, which is what the SDK says about an
   invalid handle. */
int nnfs_open_file(const char *guest_path, int write, int64_t *out_handle);
int nnfs_close_file(int64_t handle);
int64_t nnfs_file_size(int64_t handle);
int nnfs_read_file(int64_t handle, int64_t offset, void *buffer, uint64_t size,
                   uint64_t *out_read);
int nnfs_write_file(int64_t handle, int64_t offset, const void *buffer,
                    uint64_t size, uint64_t *out_written);
int nnfs_flush_file(int64_t handle);
int nnfs_set_file_size(int64_t handle, int64_t size);

/* The open directories. */
int nnfs_open_directory(const char *guest_path, char *out_path, size_t out_size);
int nnfs_close_directory(int64_t handle);
int nnfs_directory_count(int64_t handle);
int nnfs_read_directory(int64_t handle, void *entries, int64_t count,
                        int64_t *out_read);
int nnfs_entry_type(const char *guest_path, int64_t *out_type);

/* The files that are made and removed. */
int nnfs_create_file(const char *guest_path, int64_t size);
int nnfs_delete_file(const char *guest_path);
int nnfs_create_directory(const char *guest_path);

/* The mounts. */
int nnfs_mount_rom(const char *name);
int nnfs_mount_save_data(const char *name);
int nnfs_commit_save_data(const char *name);
int nnfs_unmount(const char *name);
int nnfs_query_rom_cache_size(uint64_t *out_size);

/* A report of something the game did that the filesystem cannot do. */
void nnfs_report(const char *what, const char *detail);

#ifdef __cplusplus
}
#endif

#endif /* NNFS_H */
