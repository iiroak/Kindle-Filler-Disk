/*
 * kindle_mtp_fill - fill / unfill an MTP Kindle's storage on macOS (or Linux)
 * using libmtp directly.
 *
 * Why this exists: macOS has no MTP support, so Filler.sh cannot see modern
 * Kindles (Scribe, Colorsoft, PW 12th gen, Basic 2024) on a Mac, and GUI tools
 * like OpenMTP expose no path a script can write to.
 *
 * Two libmtp quirks with these Kindles are worked around here (observed on a
 * Kindle Colorsoft Signature Edition, USB 1949:9981, which libmtp lists as
 * "Kindle Scribe 32GB"):
 *
 *  1. libmtp's device table gives 1949:9981 DEVICE_FLAGS_ANDROID_BUGS, which
 *     includes FORCE_RESET_ON_CLOSE. The USB reset on close knocks the Kindle
 *     off the bus until it is replugged, so every stock mtp-* tool works once
 *     and then the device "disappears". We clear that flag before opening.
 *
 *  2. LIBMTP_Create_Folder() passes parent 0 to the device as-is, while file
 *     sends map 0 -> 0xFFFFFFFF (the MTP "storage root" handle). We pass
 *     0xFFFFFFFF explicitly so folder creation uses the same root handle.
 *
 * Troubleshooting: if every write fails with "PTP General Error" (0x2002)
 * while reads work, restart the Kindle (hold power ~40s). One Colorsoft was
 * observed in a state that rejected all MTP writes, from OpenMTP as well,
 * until it was restarted.
 *
 * Files are generated on the fly (zeros), so no scratch space is needed on
 * the Mac. Each run uses a single MTP session.
 *
 * Usage:
 *   kindle_mtp_fill info
 *   kindle_mtp_fill fill <min_free_mb> [--yes]
 *   kindle_mtp_fill remove [--yes]
 *
 * Build (macOS, Homebrew libmtp):
 *   cc -O2 -o kindle_mtp_fill kindle_mtp_fill.c \
 *      -I"$(brew --prefix libmtp)/include" -L"$(brew --prefix libmtp)/lib" -lmtp
 */
#include <libmtp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define AMAZON_VID 0x1949
#define FILL_DIR "fill_disk"
#define MTP_ROOT_PARENT 0xFFFFFFFFU
/* From libmtp src/device-flags.h (not installed as a public header). */
#define DEVICE_FLAG_FORCE_RESET_ON_CLOSE 0x10000000U
#define MB (1024ULL * 1024ULL)

static volatile sig_atomic_t g_interrupted = 0;

static void on_sigint(int sig) {
    (void)sig;
    g_interrupted = 1;
}

/* ---- zero-data source for LIBMTP_Send_File_From_Handler ---- */
typedef struct {
    uint64_t remaining;
} zero_src_t;

static uint16_t zero_get(void *params, void *priv, uint32_t wantlen,
                         unsigned char *data, uint32_t *gotlen) {
    (void)params;
    zero_src_t *src = (zero_src_t *)priv;
    if (g_interrupted) {
        *gotlen = 0;
        return LIBMTP_HANDLER_RETURN_CANCEL;
    }
    uint32_t n = wantlen;
    if ((uint64_t)n > src->remaining) n = (uint32_t)src->remaining;
    memset(data, 0, n);
    src->remaining -= n;
    *gotlen = n;
    return LIBMTP_HANDLER_RETURN_OK;
}

/* ---- helpers ---- */
static int confirm(const char *question) {
    char buf[16];
    printf("%s [y/N]: ", question);
    fflush(stdout);
    if (!fgets(buf, sizeof buf, stdin)) return 0;
    return buf[0] == 'y' || buf[0] == 'Y' || buf[0] == 's' || buf[0] == 'S';
}

static LIBMTP_devicestorage_t *pick_storage(LIBMTP_mtpdevice_t *dev) {
    if (LIBMTP_Get_Storage(dev, LIBMTP_STORAGE_SORTBY_NOTSORTED) != 0) return NULL;
    LIBMTP_devicestorage_t *s, *first = NULL;
    for (s = dev->storage; s != NULL; s = s->next) {
        if (s->AccessCapability != 0) continue; /* 0 = read/write */
        if (!first) first = s;
        if (s->StorageDescription && strcasestr(s->StorageDescription, "intern"))
            return s;
    }
    return first;
}

/* Re-read storage info from the device and return free bytes (0 on error). */
static uint64_t refresh_free(LIBMTP_mtpdevice_t *dev, uint32_t storage_id) {
    if (LIBMTP_Get_Storage(dev, LIBMTP_STORAGE_SORTBY_NOTSORTED) != 0) return 0;
    for (LIBMTP_devicestorage_t *s = dev->storage; s; s = s->next)
        if (s->id == storage_id) return s->FreeSpaceInBytes;
    return 0;
}

static void free_file_list(LIBMTP_file_t *f) {
    while (f) {
        LIBMTP_file_t *next = f->next;
        LIBMTP_destroy_file_t(f);
        f = next;
    }
}

/* Returns folder id of /fill_disk on the storage, or 0 if absent. */
static uint32_t find_fill_dir(LIBMTP_mtpdevice_t *dev, uint32_t storage_id) {
    uint32_t id = 0;
    LIBMTP_file_t *list = LIBMTP_Get_Files_And_Folders(dev, storage_id,
                                                       LIBMTP_FILES_AND_FOLDERS_ROOT);
    for (LIBMTP_file_t *f = list; f; f = f->next) {
        if (f->filetype == LIBMTP_FILETYPE_FOLDER && f->filename &&
            strcmp(f->filename, FILL_DIR) == 0) {
            id = f->item_id;
            break;
        }
    }
    free_file_list(list);
    return id;
}

static LIBMTP_mtpdevice_t *open_kindle(void) {
    LIBMTP_raw_device_t *raw = NULL;
    int n = 0;
    LIBMTP_error_number_t err = LIBMTP_Detect_Raw_Devices(&raw, &n);
    if (err == LIBMTP_ERROR_NO_DEVICE_ATTACHED || n == 0) {
        fprintf(stderr, "[!] No MTP device found.\n");
        return NULL;
    }
    if (err != LIBMTP_ERROR_NONE) {
        fprintf(stderr, "[!] Error detecting MTP devices (code %d).\n", err);
        return NULL;
    }
    int pick = -1;
    for (int i = 0; i < n; i++) {
        if (raw[i].device_entry.vendor_id == AMAZON_VID) { pick = i; break; }
    }
    if (pick < 0) {
        fprintf(stderr, "[!] MTP device(s) found, but none is an Amazon Kindle:\n");
        for (int i = 0; i < n; i++)
            fprintf(stderr, "    VID=%04x PID=%04x %s %s\n",
                    raw[i].device_entry.vendor_id, raw[i].device_entry.product_id,
                    raw[i].device_entry.vendor ? raw[i].device_entry.vendor : "",
                    raw[i].device_entry.product ? raw[i].device_entry.product : "");
        free(raw);
        return NULL;
    }
    /* Don't USB-reset the Kindle when we close: it drops off the bus. */
    raw[pick].device_entry.device_flags &= ~DEVICE_FLAG_FORCE_RESET_ON_CLOSE;
    LIBMTP_mtpdevice_t *dev = LIBMTP_Open_Raw_Device_Uncached(&raw[pick]);
    free(raw);
    if (!dev) fprintf(stderr, "[!] Could not open the Kindle over MTP.\n");
    return dev;
}

static void print_device(LIBMTP_mtpdevice_t *dev, LIBMTP_devicestorage_t *st) {
    char *model = LIBMTP_Get_Modelname(dev);
    printf("[OK] Connected: %s\n", model ? model : "Kindle");
    printf("     Storage  : %s\n", st->StorageDescription ? st->StorageDescription : "(unnamed)");
    printf("     Capacity : %llu MB\n", (unsigned long long)(st->MaxCapacity / MB));
    printf("     Free     : %llu MB\n", (unsigned long long)(st->FreeSpaceInBytes / MB));
    free(model);
}

/* ---- modes ---- */
static int do_fill(LIBMTP_mtpdevice_t *dev, LIBMTP_devicestorage_t *st,
                   uint64_t min_free_mb, int assume_yes) {
    uint32_t sid = st->id;
    uint64_t initial_free = st->FreeSpaceInBytes;
    uint64_t min_free = min_free_mb * MB;

    if (initial_free <= min_free) {
        printf("[i] Free space (%llu MB) is already at or below %llu MB. Nothing to do.\n",
               (unsigned long long)(initial_free / MB), (unsigned long long)min_free_mb);
        return 0;
    }
    uint64_t target = initial_free - min_free;

    printf("\n  +--- Please confirm --------------------------------------+\n");
    printf("    Destination : /%s (on the Kindle, via MTP)\n", FILL_DIR);
    printf("    Free now    : %llu MB\n", (unsigned long long)(initial_free / MB));
    printf("    Will fill   : ~%llu MB  (leaving %llu MB free)\n",
           (unsigned long long)(target / MB), (unsigned long long)min_free_mb);
    printf("  +---------------------------------------------------------+\n");
    if (!assume_yes && !confirm("  Proceed with filling this device?")) {
        printf("[!] Cancelled. Nothing was written.\n");
        return 0;
    }

    uint32_t dir_id = find_fill_dir(dev, sid);
    int next_index = 0;
    if (dir_id) {
        /* Resume: continue numbering after existing file_N entries. */
        LIBMTP_file_t *kids = LIBMTP_Get_Files_And_Folders(dev, sid, dir_id);
        for (LIBMTP_file_t *f = kids; f; f = f->next) {
            int k;
            if (f->filename && sscanf(f->filename, "file_%d", &k) == 1 && k >= next_index)
                next_index = k + 1;
        }
        free_file_list(kids);
        printf("[OK] Using existing /%s (resuming at file_%d)\n", FILL_DIR, next_index);
    } else {
        char name[] = FILL_DIR;
        dir_id = LIBMTP_Create_Folder(dev, name, MTP_ROOT_PARENT, sid);
        if (dir_id == 0) {
            fprintf(stderr, "[!] Could not create /%s on the Kindle.\n", FILL_DIR);
            LIBMTP_Dump_Errorstack(dev);
            LIBMTP_Clear_Errorstack(dev);
            return 1;
        }
        printf("[OK] Created /%s\n", FILL_DIR);
    }

    printf("\n[>] Filling... (Ctrl+C stops cleanly; run again later to resume)\n\n");

    uint64_t sent = 0;
    int files = 0, failed = 0;
    while (!g_interrupted) {
        /* Trust whichever is lower: the device's report (may lag) or our own count. */
        uint64_t reported = refresh_free(dev, sid);
        uint64_t expected = initial_free > sent ? initial_free - sent : 0;
        uint64_t free_now = (reported && reported < expected) ? reported : expected;
        if (free_now <= min_free) break;
        uint64_t fillable = free_now - min_free;

        uint64_t size;
        if (fillable >= 100 * MB) size = 100 * MB;
        else if (fillable >= 50 * MB) size = 50 * MB;
        else if (fillable >= 10 * MB) size = 10 * MB;
        else if (fillable >= 1 * MB) size = 1 * MB;
        else break;

        char fname[64];
        snprintf(fname, sizeof fname, "file_%d", next_index);

        int pct = (int)((sent * 100) / target);
        if (pct > 100) pct = 100;
        printf("\r\033[2K  [%3d%%] writing %s (%llu MB) | free ~%llu MB", pct, fname,
               (unsigned long long)(size / MB), (unsigned long long)(free_now / MB));
        fflush(stdout);

        LIBMTP_file_t *meta = LIBMTP_new_file_t();
        meta->filename = strdup(fname);
        meta->filesize = size;
        meta->filetype = LIBMTP_FILETYPE_UNKNOWN;
        meta->parent_id = dir_id;
        meta->storage_id = sid;

        zero_src_t src = { size };
        int ret = LIBMTP_Send_File_From_Handler(dev, zero_get, &src, meta, NULL, NULL);
        LIBMTP_destroy_file_t(meta);

        if (ret != 0) {
            if (g_interrupted) break;
            printf("\n[!] Write of %s failed (storage may be full).\n", fname);
            LIBMTP_Dump_Errorstack(dev);
            LIBMTP_Clear_Errorstack(dev);
            if (++failed >= 2) break;
            continue;
        }
        failed = 0;
        sent += size;
        files++;
        next_index++;
    }

    uint64_t final_free = refresh_free(dev, sid);
    printf("\n\n  +---------------------------------------------------------+\n");
    printf("  |  %s\n", g_interrupted ? "Stopped by user (partial fill is safe)." : "Disk fill complete!");
    printf("  |  Files written : %d (%llu MB)\n", files, (unsigned long long)(sent / MB));
    printf("  |  Free now      : %llu MB (device-reported)\n", (unsigned long long)(final_free / MB));
    printf("  |  Directory     : /%s\n", FILL_DIR);
    printf("  +---------------------------------------------------------+\n");
    return files > 0 || g_interrupted ? 0 : 1;
}

static int do_remove(LIBMTP_mtpdevice_t *dev, LIBMTP_devicestorage_t *st, int assume_yes) {
    uint32_t sid = st->id;
    uint32_t dir_id = find_fill_dir(dev, sid);
    if (!dir_id) {
        printf("[!] No /%s folder found on the Kindle.\n", FILL_DIR);
        return 0;
    }
    uint64_t before = st->FreeSpaceInBytes;
    if (!assume_yes && !confirm("  Delete /" FILL_DIR " and everything in it?")) {
        printf("[!] Cancelled.\n");
        return 0;
    }
    LIBMTP_file_t *kids = LIBMTP_Get_Files_And_Folders(dev, sid, dir_id);
    int deleted = 0, errors = 0;
    for (LIBMTP_file_t *f = kids; f && !g_interrupted; f = f->next) {
        if (LIBMTP_Delete_Object(dev, f->item_id) == 0) {
            deleted++;
            printf("\r\033[2K  deleted %s", f->filename ? f->filename : "?");
            fflush(stdout);
        } else {
            errors++;
            LIBMTP_Clear_Errorstack(dev);
        }
    }
    free_file_list(kids);
    printf("\n");
    if (!g_interrupted && errors == 0 && LIBMTP_Delete_Object(dev, dir_id) != 0) {
        LIBMTP_Clear_Errorstack(dev);
        printf("[i] Files removed but the empty /%s folder could not be deleted.\n", FILL_DIR);
    }
    uint64_t after = refresh_free(dev, sid);
    printf("[OK] Deleted %d file(s)%s\n", deleted, errors ? " (some failed; run again)" : "");
    printf("[*] Free space before: %llu MB\n", (unsigned long long)(before / MB));
    printf("[*] Free space after : %llu MB\n", (unsigned long long)(after / MB));
    return errors ? 1 : 0;
}

/* Delete the `count` largest filler files (normally 100 MB each), keeping the
 * rest in place so OTA updates stay blocked. Handy for making room for a book
 * or a package. */
static int do_free(LIBMTP_mtpdevice_t *dev, LIBMTP_devicestorage_t *st, int count) {
    uint32_t sid = st->id;
    uint32_t dir_id = find_fill_dir(dev, sid);
    if (!dir_id) {
        printf("[!] No /%s folder found on the Kindle.\n", FILL_DIR);
        return 1;
    }
    uint64_t before = st->FreeSpaceInBytes;
    int deleted = 0;
    uint64_t freed = 0;
    while (deleted < count && !g_interrupted) {
        LIBMTP_file_t *kids = LIBMTP_Get_Files_And_Folders(dev, sid, dir_id);
        LIBMTP_file_t *biggest = NULL;
        for (LIBMTP_file_t *f = kids; f; f = f->next)
            if (f->filetype != LIBMTP_FILETYPE_FOLDER && (!biggest || f->filesize > biggest->filesize))
                biggest = f;
        if (!biggest) { free_file_list(kids); break; }
        if (LIBMTP_Delete_Object(dev, biggest->item_id) != 0) {
            printf("[!] Could not delete %s\n", biggest->filename ? biggest->filename : "?");
            LIBMTP_Dump_Errorstack(dev);
            LIBMTP_Clear_Errorstack(dev);
            free_file_list(kids);
            break;
        }
        printf("  deleted %s (%llu MB)\n", biggest->filename ? biggest->filename : "?",
               (unsigned long long)(biggest->filesize / MB));
        freed += biggest->filesize;
        deleted++;
        free_file_list(kids);
    }
    uint64_t after = refresh_free(dev, sid);
    printf("[OK] Deleted %d file(s), ~%llu MB\n", deleted, (unsigned long long)(freed / MB));
    printf("[*] Free space before: %llu MB\n", (unsigned long long)(before / MB));
    printf("[*] Free space after : %llu MB\n", (unsigned long long)(after / MB));
    return deleted == count ? 0 : 1;
}

static void usage(const char *argv0) {
    fprintf(stderr,
            "Usage:\n"
            "  %s info\n"
            "  %s fill <min_free_mb> [--yes]\n"
            "  %s free <count>        (delete <count> filler files, ~100 MB each)\n"
            "  %s remove [--yes]\n",
            argv0, argv0, argv0, argv0);
}

int main(int argc, char **argv) {
    if (argc < 2) { usage(argv[0]); return 2; }
    const char *mode = argv[1];
    int assume_yes = 0;
    uint64_t min_free_mb = 0;
    int free_count = 0;

    for (int i = 2; i < argc; i++)
        if (strcmp(argv[i], "--yes") == 0) assume_yes = 1;

    if (strcmp(mode, "free") == 0) {
        if (argc < 3) { usage(argv[0]); return 2; }
        char *end;
        long v = strtol(argv[2], &end, 10);
        if (*end != '\0' || v < 1 || v > 10000) { fprintf(stderr, "[!] Invalid count: %s\n", argv[2]); return 2; }
        free_count = (int)v;
    } else if (strcmp(mode, "fill") == 0) {
        if (argc < 3) { usage(argv[0]); return 2; }
        char *end;
        unsigned long long v = strtoull(argv[2], &end, 10);
        if (*end != '\0' || v == 0) { fprintf(stderr, "[!] Invalid min_free_mb: %s\n", argv[2]); return 2; }
        min_free_mb = v;
    } else if (strcmp(mode, "remove") != 0 && strcmp(mode, "info") != 0) {
        usage(argv[0]);
        return 2;
    }

    signal(SIGINT, on_sigint);
    LIBMTP_Init();

    LIBMTP_mtpdevice_t *dev = open_kindle();
    if (!dev) return 3;

    int rc;
    LIBMTP_devicestorage_t *st = pick_storage(dev);
    if (!st) {
        fprintf(stderr, "[!] Could not read the Kindle's storage.\n");
        rc = 1;
    } else {
        print_device(dev, st);
        if (strcmp(mode, "fill") == 0) rc = do_fill(dev, st, min_free_mb, assume_yes);
        else if (strcmp(mode, "remove") == 0) rc = do_remove(dev, st, assume_yes);
        else if (strcmp(mode, "free") == 0) rc = do_free(dev, st, free_count);
        else {
            printf("     Root     :");
            LIBMTP_file_t *list = LIBMTP_Get_Files_And_Folders(dev, st->id,
                                                               LIBMTP_FILES_AND_FOLDERS_ROOT);
            for (LIBMTP_file_t *f = list; f; f = f->next)
                printf(" %s%s", f->filename ? f->filename : "?",
                       f->filetype == LIBMTP_FILETYPE_FOLDER ? "/" : "");
            printf("\n");
            free_file_list(list);
            rc = 0;
        }
    }

    LIBMTP_Release_Device(dev);
    return rc;
}
