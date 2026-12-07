/*
 * file.c — File helpers: path roots, read-all, atomic write (temp file + fsync + rename),
 *          existence/mtime queries, mkdir -p.
 *
 * Owner: engine-core (src/core/).
 * Thread-safety: all functions any thread. Roots are set once on main during sc_core_init
 *   (before other threads exist) and read-only afterwards.
 * Paths: UTF-8, '/'-separated. SC_ROOT_ASSETS → <assets_dir>/path, SC_ROOT_USER →
 *   <user_dir>/path, SC_ROOT_ABSOLUTE → path as given (may also be cwd-relative).
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif

#include "core_private.h"
#include "atomic.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  include <direct.h>
#  include <io.h>
#  define sc_mkdir(p) _mkdir(p)
#else
#  include <fcntl.h>
#  include <unistd.h>
#  define sc_mkdir(p) mkdir((p), 0755)
#endif

#define SC_PATH_MAX 1024

static char g_roots[2][SC_PATH_MAX] = { "assets", "." };

void sc_file_set_root(sc_path_root root, const char *dir)
{
    if (root == SC_ROOT_ABSOLUTE || !dir) return;
    snprintf(g_roots[root], SC_PATH_MAX, "%s", *dir ? dir : ".");
    size_t n = strlen(g_roots[root]);
    while (n > 1 && (g_roots[root][n - 1] == '/' || g_roots[root][n - 1] == '\\')) g_roots[root][--n] = '\0';
}

bool sc_file_resolve(sc_path_root root, const char *path, char *out, size_t out_size)
{
    if (!path || !out || out_size == 0) return false;
    int n;
    if (root == SC_ROOT_ABSOLUTE) n = snprintf(out, out_size, "%s", path);
    else n = snprintf(out, out_size, "%s/%s", g_roots[root], path);
    return n >= 0 && (size_t)n < out_size;
}

bool sc_file_mkdirs_for(const char *abs_file_path)
{
    char buf[SC_PATH_MAX];
    snprintf(buf, sizeof(buf), "%s", abs_file_path);
    char *last = strrchr(buf, '/');
#if defined(_WIN32)
    char *last2 = strrchr(buf, '\\');
    if (last2 > last) last = last2;
#endif
    if (!last) return true;
    *last = '\0';
    for (char *p = buf + 1; *p; ++p) {
        if (*p == '/' || *p == '\\') {
            char c = *p;
            *p = '\0';
            if (sc_mkdir(buf) != 0 && errno != EEXIST) { *p = c; return false; }
            *p = c;
        }
    }
    if (buf[0] && sc_mkdir(buf) != 0 && errno != EEXIST) return false;
    return true;
}

bool sc_file_read_all(sc_path_root root, const char *path, void **out_data, size_t *out_size, sc_mem_tag tag)
{
    char full[SC_PATH_MAX];
    *out_data = NULL;
    if (out_size) *out_size = 0;
    if (!sc_file_resolve(root, path, full, sizeof(full))) return false;
    FILE *f = fopen(full, "rb");
    if (!f) return false;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    long len = ftell(f);
    if (len < 0) { fclose(f); return false; }
    rewind(f);
    /* +1 NUL terminator so text consumers can treat the buffer as a C string. */
    uint8_t *data = (uint8_t *)SC_ALLOC((size_t)len + 1, tag);
    if (!data) { fclose(f); return false; }
    size_t got = fread(data, 1, (size_t)len, f);
    fclose(f);
    if (got != (size_t)len) { SC_FREE(data); return false; }
    data[len] = 0;
    *out_data = data;
    if (out_size) *out_size = (size_t)len;
    return true;
}

static SC_ATOMIC(uint32_t) g_tmp_counter;

bool sc_file_write_all(sc_path_root root, const char *path, const void *data, size_t size)
{
    char full[SC_PATH_MAX], tmp[SC_PATH_MAX + 32];
    if (!sc_file_resolve(root, path, full, sizeof(full))) return false;
    if (!sc_file_mkdirs_for(full)) return false;
    /* Unique temp name per call so concurrent writers of different files never collide;
     * relaxed: only uniqueness matters. */
    uint32_t serial = sc_atomic_add_relaxed(&g_tmp_counter, 1u);
    snprintf(tmp, sizeof(tmp), "%s.tmp%u", full, serial);
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        sc_log(SC_LOG_ERROR, "file", "cannot create '%s'", tmp);
        return false;
    }
    bool ok = size == 0 || fwrite(data, 1, size, f) == size;
    ok = (fflush(f) == 0) && ok;
#if defined(_WIN32)
    ok = ok && _commit(_fileno(f)) == 0;
#else
    ok = ok && fsync(fileno(f)) == 0;
#endif
    ok = (fclose(f) == 0) && ok;
    if (!ok) { remove(tmp); sc_log(SC_LOG_ERROR, "file", "write failed '%s'", full); return false; }
#if defined(_WIN32)
    ok = MoveFileExA(tmp, full, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    ok = rename(tmp, full) == 0;
#endif
    if (!ok) { remove(tmp); sc_log(SC_LOG_ERROR, "file", "rename to '%s' failed", full); }
    return ok;
}

bool sc_file_exists(sc_path_root root, const char *path)
{
    char full[SC_PATH_MAX];
    if (!sc_file_resolve(root, path, full, sizeof(full))) return false;
    struct stat st;
    return stat(full, &st) == 0;
}

uint64_t sc_file_mtime(sc_path_root root, const char *path)
{
    char full[SC_PATH_MAX];
    if (!sc_file_resolve(root, path, full, sizeof(full))) return 0;
    struct stat st;
    if (stat(full, &st) != 0) return 0;
#if defined(__linux__)
    return (uint64_t)st.st_mtim.tv_sec * 1000000000ull + (uint64_t)st.st_mtim.tv_nsec;
#elif defined(__APPLE__)
    return (uint64_t)st.st_mtimespec.tv_sec * 1000000000ull + (uint64_t)st.st_mtimespec.tv_nsec;
#else
    return (uint64_t)st.st_mtime * 1000000000ull;
#endif
}

bool sc_file_remove(sc_path_root root, const char *path)
{
    char full[SC_PATH_MAX];
    if (!sc_file_resolve(root, path, full, sizeof(full))) return false;
    return remove(full) == 0;
}

uint64_t sc_file_change_sig(sc_path_root root, const char *path)
{
    char full[SC_PATH_MAX];
    if (!sc_file_resolve(root, path, full, sizeof(full))) return 0;
    struct stat st;
    if (stat(full, &st) != 0) return 0;
    uint64_t h = sc_hash64(sc_file_mtime(root, path));
    h = sc_hash64(h ^ (uint64_t)st.st_size);
    h = sc_hash64(h ^ (uint64_t)st.st_ino);   /* atomic-rename saves always change the inode */
    return h ? h : 1u;
}
