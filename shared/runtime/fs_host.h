/* Unified nn::fs host layer: RomFS (romfs.c) plus writable save, temporary and cache storage. */
#pragma once
#include <stdint.h>

void *runtime_fs_host_override(const char *name);

/* romfs.c */
int runtime_romfs_owns(const char *path);
#if defined(GAME_SSBU) || defined(GAME_TMNT)
#else
#if defined(GAME_DREAD)
int runtime_romfs_unmount(const char *name);
#endif
#endif
int runtime_romfs_handle(uint64_t h);
#if defined(GAME_SSBU) || defined(GAME_TMNT)
unsigned runtime_romfs_list(const char *path, int mode, void (*add)(void *ctx, const char *name, int is_dir, int64_t size), void *ctx);
#endif
unsigned runtime_romfs_open(uint64_t *out, const char *path, int mode);
unsigned runtime_romfs_read(uint64_t *out, uint64_t h, int64_t offset, void *buffer, uint64_t size);
unsigned runtime_romfs_size(int64_t *out, uint64_t h);
void runtime_romfs_close(uint64_t h);
unsigned runtime_romfs_entry_type(int *out, const char *path);
#if defined(GAME_SSBU) || defined(GAME_TMNT)
#else
/* The immediate children of a RomFS folder (mode: 1 folders, 2 files); add is called once per child. */
unsigned runtime_romfs_list(const char *path, int mode, void (*add)(void *ctx, const char *name, int is_dir, int64_t size), void *ctx);
#endif

/* account.c: the local user identity */
void runtime_account_uid(uint64_t out[2]);
#if defined(GAME_SSBU) || defined(GAME_TMNT)

#define BOTW_AOC_OPEN(out, path, mode)
#define BOTW_AOC_READ(out, h, off, buf, size)
#define BOTW_AOC_SIZE(out, h)
#define BOTW_AOC_CLOSE(h)
#define BOTW_AOC_TYPE(out, path)
#define BOTW_AOC_UNMOUNT(name)
#define BOTW_AOC_TABLE
#endif
