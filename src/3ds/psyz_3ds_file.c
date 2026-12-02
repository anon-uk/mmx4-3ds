// POSIX file I/O backend for Psy-Z on Nintendo 3DS (newlib + sdmc:/).
// Uses opendir/readdir/stat + qsort instead of scandir/d_type for FAT32 compatibility.
#include <psyz.h>
#include <psyz/log.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <kernel.h>
#include <romio.h>

typedef struct {
    char name[256];
    int size;
} FileEntry;

typedef struct {
    char base_dir[512];
    FileEntry* entries;
    int entry_count;
    int current_index;
} DirSearchState;

static DirSearchState g_dir = {0};

static int compare_entries(const void* a, const void* b) {
    const FileEntry* ea = (const FileEntry*)a;
    const FileEntry* eb = (const FileEntry*)b;
    return strcmp(ea->name, eb->name);
}

static void close_dir(void) {
    free(g_dir.entries);
    g_dir.entries = NULL;
    g_dir.base_dir[0] = '\0';
    g_dir.entry_count = 0;
    g_dir.current_index = 0;
}

static int open_dir(const char* basePath) {
    close_dir();

    DIR* dir = opendir(basePath);
    if (!dir) {
        return -1;
    }

    strncpy(g_dir.base_dir, basePath, sizeof(g_dir.base_dir) - 1);
    g_dir.base_dir[sizeof(g_dir.base_dir) - 1] = '\0';

    int cap = 16;
    g_dir.entries = (FileEntry*)malloc((size_t)cap * sizeof(FileEntry));
    if (!g_dir.entries) {
        closedir(dir);
        return -1;
    }

    struct dirent* de;
    while ((de = readdir(dir)) != NULL) {
        if (de->d_name[0] == '.') {
            continue;
        }
        char full[768];
        strncpy(full, basePath, sizeof(full) - 1);
        full[sizeof(full) - 1] = '\0';
        if (!Psyz_JoinPath(full, de->d_name, (int)sizeof(full))) {
            continue;
        }
        struct stat st;
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }
        if (g_dir.entry_count >= cap) {
            cap *= 2;
            FileEntry* grown = (FileEntry*)realloc(
                g_dir.entries, (size_t)cap * sizeof(FileEntry));
            if (!grown) {
                break;
            }
            g_dir.entries = grown;
        }
        FileEntry* e = &g_dir.entries[g_dir.entry_count++];
        strncpy(e->name, de->d_name, sizeof(e->name) - 1);
        e->name[sizeof(e->name) - 1] = '\0';
        e->size = (int)st.st_size;
    }
    closedir(dir);

    if (g_dir.entry_count == 0) {
        close_dir();
        return -1;
    }
    qsort(g_dir.entries, (size_t)g_dir.entry_count, sizeof(FileEntry),
          compare_entries);
    return 0;
}

static void populate_entry(struct DIRENTRY* dst, const FileEntry* src) {
    strncpy(dst->name, src->name, sizeof(dst->name) - 1);
    dst->name[sizeof(dst->name) - 1] = '\0';
    dst->attr = 0x10 | 0x40;
    dst->size = src->size;
    dst->next = NULL;
    dst->system[0] = 0;
}

struct DIRENTRY* my_firstfile(char* dirPath, struct DIRENTRY* firstEntry) {
    char basePath[256];
    Psyz_AdjustPath(basePath, dirPath, (int)sizeof(basePath));
    if (open_dir(basePath) != 0) {
        return NULL;
    }
    if (g_dir.current_index >= g_dir.entry_count) {
        close_dir();
        return NULL;
    }
    populate_entry(firstEntry, &g_dir.entries[g_dir.current_index++]);
    return firstEntry;
}

struct DIRENTRY* my_nextfile(struct DIRENTRY* outEntry) {
    if (!outEntry || !g_dir.entries) {
        return NULL;
    }
    if (g_dir.current_index >= g_dir.entry_count) {
        close_dir();
        return NULL;
    }
    populate_entry(outEntry, &g_dir.entries[g_dir.current_index++]);
    return outEntry;
}

long my_format(char* fs) {
    char path[512];
    Psyz_AdjustPath(path, fs, (int)sizeof(path));
    DIR* dir = opendir(path);
    if (!dir) {
        return 0;
    }
    struct dirent* de;
    while ((de = readdir(dir)) != NULL) {
        if (de->d_name[0] == '.') {
            continue;
        }
        char full[768];
        strncpy(full, path, sizeof(full) - 1);
        full[sizeof(full) - 1] = '\0';
        if (!Psyz_JoinPath(full, de->d_name, (int)sizeof(full))) {
            continue;
        }
        struct stat st;
        if (stat(full, &st) == 0 && S_ISREG(st.st_mode)) {
            if (remove(full) != 0) {
                closedir(dir);
                return 0;
            }
        }
    }
    closedir(dir);
    return 1;
}

long my_erase(char* path) {
    char adjPath[256];
    Psyz_AdjustPath(adjPath, path, (int)sizeof(adjPath));
    return remove(adjPath) == 0;
}

#undef open
#undef close
#undef lseek
#undef read
#undef write
#undef ioctl
#include <fcntl.h>
#include <unistd.h>

int psyz_open(const char* devname, int flag) {
    int oflag = O_RDONLY;
    if ((flag & (FREAD | FWRITE)) == (FREAD | FWRITE)) {
        oflag = O_RDWR;
    } else if (flag & FWRITE) {
        oflag = O_WRONLY;
    }
    if (flag & FAPPEND) oflag |= O_APPEND;
    if (flag & FCREAT)  oflag |= O_CREAT;
    if (flag & FTRUNC)  oflag |= O_TRUNC;

    char path[256];
    Psyz_AdjustPath(path, devname, (int)sizeof(path));
    if (oflag & O_CREAT) {
        return open(path, oflag, 0644);
    }
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        return -1;
    }
    return open(path, oflag);
}

int psyz_close(int fd) {
    return close(fd);
}

long psyz_lseek(long fd, long offset, long flag) {
    return (long)lseek((int)fd, (off_t)offset, (int)flag);
}

long psyz_read(long fd, void* buf, long n) {
    return (long)read((int)fd, buf, (size_t)n);
}

long psyz_write(long fd, void* buf, long n) {
    return (long)write((int)fd, buf, (size_t)n);
}

long psyz_ioctl(long fd, long com, long arg) {
    (void)fd;
    (void)com;
    (void)arg;
    return -1;
}
