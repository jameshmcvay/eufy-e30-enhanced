/* Plain MP4 recorder for the E30. Follows the vendor stream buffers read-only and
 * writes ordinary fragmented MP4 files: H.264 or H.265 video as the camera made
 * it, plus the app's own AAC-LC from the same buffer. With --pcm-key the audio
 * is instead encoded here from a buffer of raw samples.
 *
 *   e30_rec --key KEY [--pcm-key KEY] --root DIR [--segment S] [--retention oldest] [--reserve-mb N]
 *   e30_rec --file PATH [--pcm-file PATH] --root DIR ...     buffers kept in files, for testing
 *
 * Clips go where the stock recorder puts continuous footage, with its naming:
 *   ROOT/Camera00/continue/YYYYMM/YYYYMMDD/YYYYMMDDHHMMSS.mp4
 * named for the local time of the first frame. Files are created exclusively;
 * a name already taken moves on by a second. A clip is cut at a key frame once
 * it is SECONDS long (default 30) and whenever the camera changes codec or
 * parameter sets. While a clip is open a hidden ".NAME.open" marker sits beside it.
 *
 * Retention is opt-in, as on the 2K cameras. With --retention oldest the
 * oldest finished clips of our own (14 digits and ".mp4", no marker) under
 * Camera00/continue and Camera00/event are deleted to keep N MiB free (default
 * 256). Without it, recording pauses while that space is not free. Nothing
 * else is ever deleted. A child process does the deleting, because finding the
 * oldest clip reads the card and has held this one for seconds; recording goes
 * on meanwhile down to seven eighths of N.
 *
 * --clips events records only around motion, into Camera00/event/...: media is
 * held for 7 seconds, so a clip starts at the key frame 5 to 7 seconds before
 * the motion; it ends once there has been no motion for 10 seconds and is
 * split at 2 minutes. Motion is "on" while the file given by --motion-file
 * exists; e30_motion keeps it up to date on the camera.
 *
 * The MP4 writer is the Indoor Cam 2K project's (third_party/eufy2k-recording).
 */
/* The 2K headers declare the libc byte functions themselves, so they go before <string.h>. */
#include "../third_party/eufy2k-recording/plain_mp4.h"
#include "../third_party/eufy2k-recording/mp4_packets.h"
#include "../third_party/eufy2k-recording/hevc_config.h"
#include "../third_party/eufy2k-recording/h264_dimensions.h"
#include "../third_party/eufy2k-recording/annexb_scan.h"

#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "ring.h"
#include "adts.h"
#ifdef WITH_FDK
#include "aacenc_lib.h"
static struct ring pcm_ring;
#endif

static struct ring video_ring;
static volatile sig_atomic_t stopping;
static void on_signal(int s) { (void)s; stopping = 1; }

/* ---- one output file ---- */

static const char *root = ".";
static const char *clip_kind = "continue", *motion_file;
static unsigned lead_ms;                            /* how far the writer runs behind capture */
static int retain_oldest;
static unsigned long reserve_mb = 256;
static char clip_path[600], marker_path[620];
static FILE *fp;
static struct mp4_writer writer;
static struct mp4_config config;
static struct hevc_config hevc_cfg;
static int is_hevc, have_audio;
static uint8_t sps[1024], pps[1024];
static uint64_t file_pts0;                          /* buffer timestamp (ms) of this file's first frame */
static unsigned clip_frames, clip_refused, clip_last_code;   /* per clip, reported when it closes */
static unsigned files_written, file_serial;         /* file_serial changes with every file opened */
static unsigned refused_run;                        /* frames the MP4 writer has refused in a row */
static uint64_t video_in_us, video_out_us;          /* when a frame last came from the buffer, and last went into a file */

static int write_all(void *opaque, const void *data, size_t n)
{
    return fwrite(data, 1, n, opaque) == n ? 0 : -1;
}

static void close_file(void)
{
    if (fp) {
        fclose(fp); fp = NULL; files_written++; unlink(marker_path);
        fprintf(stderr, "e30_rec: closed with %u frames%s\n", clip_frames, clip_refused ? "" : "");
        if (clip_refused) fprintf(stderr, "e30_rec: %u frames refused by the MP4 writer, last code %d\n", clip_refused, (int)clip_last_code);
        clip_frames = clip_refused = 0;
    }
    memset(&writer, 0, sizeof writer);
}

/* ---- where clips go, and making room for them ---- */

static int own_clip(const char *name)
{
    size_t i;
    if (strlen(name) != 18 || strcmp(name + 14, ".mp4")) return 0;
    for (i = 0; i < 14; i++) if (name[i] < '0' || name[i] > '9') return 0;
    return 1;
}

/* The first name in dir of this length that sorts after `after`. Returns 0 when there is none. */
static int name_after(const char *dir, const char *after, size_t len, char *out)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    int found = 0;
    if (!d) return 0;
    while ((e = readdir(d)))
        if (e->d_name[0] != '.' && strlen(e->d_name) == len && strcmp(e->d_name, after) > 0 && (!found || strcmp(e->d_name, out) < 0)) {
            memcpy(out, e->d_name, len + 1); found = 1;
        }
    closedir(d);
    return found;
}

/* Oldest finished clip of ours under ROOT/Camera00/KIND/YYYYMM/YYYYMMDD: names sort by time, so it is
 * the first one in the earliest day that has any. Only that day's folder is read through. */
static void oldest_in(const char *kind, char *best, size_t best_size, char *best_name)
{
    char months[512], days[540], dir[570], marker[620], month[8] = "", next[16];
    snprintf(months, sizeof months, "%s/Camera00/%s", root, kind);
    while (name_after(months, month, 6, next)) {
        char day[10] = "";
        memcpy(month, next, 7);
        snprintf(days, sizeof days, "%s/%s", months, month);
        while (name_after(days, day, 8, next)) {
            char first[19] = "";
            DIR *df;
            struct dirent *f;
            memcpy(day, next, 9);
            snprintf(dir, sizeof dir, "%s/%s", days, day);
            if (!(df = opendir(dir))) continue;
            while ((f = readdir(df))) {
                if (!own_clip(f->d_name) || (first[0] && strcmp(f->d_name, first) >= 0)) continue;
                snprintf(marker, sizeof marker, "%s/.%s.open", dir, f->d_name);
                if (!access(marker, F_OK)) continue;                 /* still being written */
                memcpy(first, f->d_name, 19);
            }
            closedir(df);
            if (!first[0]) { rmdir(dir); continue; }                 /* a day with nothing of ours left: gone if it is empty */
            if (!best_name[0] || strcmp(first, best_name) < 0) {
                snprintf(best, best_size, "%s/%s", dir, first);
                memcpy(best_name, first, 19);
            }
            return;
        }
    }
}

/* Bytes free for us on the card. E30_REC_FREE_MB_FILE names a file holding a number of MiB instead, for the tests. */
static int free_space(unsigned long long *bytes)
{
    const char *fake = getenv("E30_REC_FREE_MB_FILE");
    struct statvfs v;
    if (fake) {
        char text[24] = "";
        FILE *f = fopen(fake, "r");
        int ok = f && fgets(text, sizeof text, f) && text[0] >= '0' && text[0] <= '9';
        if (f) fclose(f);
        *bytes = (unsigned long long)strtoul(text, NULL, 10) << 20;
        return ok ? 0 : -1;
    }
    if (statvfs(root, &v)) return -1;
    *bytes = (unsigned long long)v.f_bavail * v.f_frsize;
    return 0;
}

/* Returns 0 when at least reserve_mb is free, deleting our oldest clips first if allowed. */
static int make_room(void)
{
    int tries;
    for (tries = 0; tries < 10000; tries++) {
        unsigned long long free_b;
        char best[600] = "", name[19] = "";
        if (free_space(&free_b)) return -1;
        if (free_b >= (unsigned long long)reserve_mb << 20) return 0;
        if (!retain_oldest) return -1;
        oldest_in("continue", best, sizeof best, name);
        oldest_in("event", best, sizeof best, name);
        if (!best[0] || unlink(best)) return -1;
        fprintf(stderr, "e30_rec: removed %s\n", best);
    }
    return -1;
}

/* Whether a clip may be opened now. Deleting is a child's work, so the reader of the stream buffer is
 * never held for it: on a full card it once was for long enough to fall a whole lap behind. */
static int room(void)
{
    static pid_t tidier;
    unsigned long long free_b, want = (unsigned long long)reserve_mb << 20;
    if (tidier > 0 && waitpid(tidier, NULL, WNOHANG)) tidier = 0;
    if (free_space(&free_b)) return -1;
    if (free_b >= want) return 0;
    if (!retain_oldest) return -1;
    if (!tidier) {
        fflush(stderr);
        tidier = fork();
        if (!tidier) { make_room(); _exit(0); }
        if (tidier < 0) { tidier = 0; return make_room(); }           /* no child to be had: as before */
    }
    return free_b >= want - want / 8 ? 0 : -1;
}

/* Creates ROOT/Camera00/continue/YYYYMM/YYYYMMDD/YYYYMMDDHHMMSS.mp4 exclusively, with its marker. */
static FILE *create_clip(void)
{
    time_t when = time(NULL) - lead_ms / 1000;      /* the first frame is that much older than now */
    int attempt;
    for (attempt = 0; attempt < 60; attempt++, when++) {
        char dir[540], name[32], part[540];
        struct tm tm;
        int fd;
        FILE *f;
        localtime_r(&when, &tm);
        snprintf(part, sizeof part, "%s/Camera00", root); mkdir(part, 0755);
        snprintf(part, sizeof part, "%s/Camera00/%s", root, clip_kind); mkdir(part, 0755);
        strftime(name, sizeof name, "%Y%m", &tm);
        snprintf(part, sizeof part, "%s/Camera00/%s/%s", root, clip_kind, name); mkdir(part, 0755);
        strftime(name, sizeof name, "%Y%m%d", &tm);
        snprintf(dir, sizeof dir, "%s/%s", part, name);
        if (mkdir(dir, 0755) && errno != EEXIST) { perror(dir); return NULL; }
        strftime(name, sizeof name, "%Y%m%d%H%M%S.mp4", &tm);
        snprintf(clip_path, sizeof clip_path, "%s/%s", dir, name);
        snprintf(marker_path, sizeof marker_path, "%s/.%s.open", dir, name);
        fd = open(clip_path, O_WRONLY | O_CREAT | O_EXCL, 0644);
        if (fd < 0) { if (errno == EEXIST) continue; perror(clip_path); return NULL; }
        f = fdopen(fd, "wb");
        if (!f) { close(fd); return NULL; }
        fd = open(marker_path, O_WRONLY | O_CREAT, 0644);
        if (fd >= 0) close(fd);
        return f;
    }
    return NULL;
}

/* Parameter sets of one key frame, without start codes. Returns 0 when the frame has a full set. */
static int find_sets(const uint8_t *b, size_t n, const uint8_t **v, size_t *vn, const uint8_t **s, size_t *sn,
                     const uint8_t **p, size_t *pn, int *hevc)
{
    *v = *s = *p = NULL; *hevc = 0;
    while (n) {
        size_t prefix = annexb_prefix(b, n), len, payload;
        if (!prefix) return -1;
        b += prefix; n -= prefix;
        len = annexb_next(b, n);
        payload = len; while (payload && b[payload - 1] == 0) payload--;
        if (payload >= 2) {
            unsigned t265 = (b[0] >> 1) & 63, t264 = b[0] & 31;
            if (t265 == 32 && !(b[0] & 0x81) && b[1] == 1) { *hevc = 1; *v = b; *vn = payload; }
            else if (*hevc && t265 == 33) { *s = b; *sn = payload; }
            else if (*hevc && t265 == 34) { *p = b; *pn = payload; }
            else if (!*hevc && t264 == 7) { *s = b; *sn = payload; }
            else if (!*hevc && t264 == 8) { *p = b; *pn = payload; }
        }
        b += len; n -= len;
    }
    return *s && *p && (!*hevc || *v) ? 0 : -1;
}

static int open_file(const uint8_t *key_frame, size_t n, uint64_t pts, unsigned audio_rate)
{
    const uint8_t *v, *s, *p;
    size_t vn = 0, sn = 0, pn = 0;
    const char *path = clip_path;
    int r;
    if (find_sets(key_frame, n, &v, &vn, &s, &sn, &p, &pn, &is_hevc)) return -1;
    memset(&config, 0, sizeof config);
    config.audio_rate = audio_rate; config.audio_channels = audio_rate ? 1 : 0;
    if (room()) {
        static time_t told;
        if (time(NULL) - told > 60) { told = time(NULL); fprintf(stderr, "e30_rec: less than %lu MiB free, not recording\n", reserve_mb); }
        return -1;
    }
    fp = create_clip();
    if (!fp) return -1;
    if (is_hevc) {
        if (hevc_config_make(&hevc_cfg, v, vn, s, sn, p, pn)) { fprintf(stderr, "unsupported H.265 configuration\n"); close_file(); return -1; }
        config.width = hevc_cfg.width; config.height = hevc_cfg.height;
        r = mp4_begin_hevc(&writer, &config, hevc_cfg.hvcc, hevc_cfg.size, write_all, fp);
    } else {
        if (sn > sizeof sps || pn > sizeof pps || h264_dimensions(s, sn, &config.width, &config.height)) { close_file(); return -1; }
        memcpy(sps, s, sn); memcpy(pps, p, pn);
        config.sps = sps; config.sps_size = sn; config.pps = pps; config.pps_size = pn;
        r = mp4_begin(&writer, &config, write_all, fp);
    }
    if (r) { fprintf(stderr, "could not start %s (%d)\n", path, r); close_file(); return -1; }
    file_pts0 = pts; have_audio = audio_rate != 0; file_serial++;
    fprintf(stderr, "e30_rec: %s  %s %ux%u%s\n", path, is_hevc ? "H.265" : "H.264", config.width, config.height,
            have_audio ? " + AAC-LC" : "");
    return 0;
}

/* ---- video: each frame is written when the next one arrives, so its duration is known ---- */

static uint8_t *held, *scratch;
static uint32_t held_len, last_duration = 6000;
static uint64_t held_pts;
static int held_valid;
static unsigned segment_ms = 30000;
static unsigned pcm_rate;                           /* known once the first raw-audio entry is seen */
static unsigned app_rate;                           /* known once the first frame of the app's AAC-LC is complete */
static struct adts app_audio;

static int frame_is_key(const uint8_t *b, size_t n, int hevc)
{
    while (n) {
        size_t prefix = annexb_prefix(b, n), len;
        if (!prefix) return 0;
        b += prefix; n -= prefix;
        len = annexb_next(b, n);
        if (len) {
            unsigned t = hevc ? (b[0] >> 1) & 63 : b[0] & 31;
            if (hevc ? (t >= 16 && t <= 21) : t == 5) return 1;
        }
        b += len; n -= len;
    }
    return 0;
}

/* Writes the held frame with the given duration (90 kHz ticks). Returns -3 when the file must be rotated. */
static int flush_held(uint32_t duration)
{
    uint64_t dts = (held_pts - file_pts0) * 90;
    size_t used;
    int key, r;
    if (!held_valid || !fp) return 0;
    held_valid = 0;
    if (is_hevc) {
        r = mp4_hevc_annexb_convert(hevc_cfg.hvcc, hevc_cfg.size, held, held_len, scratch, MAX_FRAME + 4096, &used, &key);
        if (!r) r = mp4_sample(&writer, 1, dts, duration, key, scratch, used);
    } else r = mp4_annexb(&writer, &config, dts, duration, held, held_len, scratch, MAX_FRAME + 4096);
    if (r == -2) { fprintf(stderr, "write failed\n"); exit(1); }
    if (r) { clip_refused++; clip_last_code = (unsigned)r; refused_run++; }
    else { clip_frames++; refused_run = 0; video_out_us = ring_clock(); }
    return r;
}

static void video_frame(uint32_t len, uint64_t pts)
{
    int hevc_guess = is_hevc, key;
    const uint8_t *v, *s, *p; size_t vn, sn, pn; int h;
    video_in_us = ring_clock();
    if (!find_sets(frame, len, &v, &vn, &s, &sn, &p, &pn, &h)) hevc_guess = h;
    key = frame_is_key(frame, len, hevc_guess);
    if (held_valid) {
        uint32_t d = pts > held_pts && pts - held_pts < 2000 ? (uint32_t)(pts - held_pts) * 90 : last_duration;
        int r = flush_held(d);
        last_duration = d;
        if (r == -3 || (key && hevc_guess != is_hevc)) close_file();         /* the camera changed its stream */
    }
    if (fp && key && pts - file_pts0 >= segment_ms) close_file();
    if (!fp) {
        if (!key || open_file(frame, len, pts, pcm_rate ? pcm_rate : app_rate)) return;   /* wait for a key frame */
    }
    if (!held_valid) video_out_us = video_in_us;         /* a clip's first frame: counted from here */
    memcpy(held, frame, len); held_len = len; held_pts = pts; held_valid = 1;
    if (key) fflush(fp);
}

/* ---- audio: AAC-LC, 1024 samples per packet ---- */

static uint64_t audio_dts;                          /* samples written to the current file's audio track */
static unsigned audio_serial;                       /* the file audio_dts belongs to */

/* Audio joins a file once its video has started and the packet is not earlier than that. */
static void audio_packet(const uint8_t *data, uint32_t len, uint64_t pts, unsigned rate)
{
    if (!fp || !have_audio || !writer.started[0] || pts < file_pts0 || rate != config.audio_rate) return;
    if (audio_serial != file_serial) { audio_serial = file_serial; audio_dts = (pts - file_pts0) * rate / 1000; }
    if (mp4_sample(&writer, 2, audio_dts, 1024, 1, data, len) == -2) { fprintf(stderr, "write failed\n"); exit(1); }
    audio_dts += 1024;
}

#ifdef WITH_FDK
static HANDLE_AACENCODER lc;
static int16_t lc_pending[1024 + 4096];
static uint32_t lc_count;
static uint64_t lc_next_pts;                        /* buffer timestamp (ms) of the first pending sample */

static int lc_open(uint32_t rate)
{
    AACENC_InfoStruct info;
    return aacEncOpen(&lc, 0, 1) || aacEncoder_SetParam(lc, AACENC_AOT, 2) || aacEncoder_SetParam(lc, AACENC_SAMPLERATE, rate) ||
           aacEncoder_SetParam(lc, AACENC_CHANNELMODE, MODE_1) || aacEncoder_SetParam(lc, AACENC_CHANNELORDER, 1) ||
           aacEncoder_SetParam(lc, AACENC_BITRATE, rate >= 32000 ? 128000 : 64000) ||
           aacEncoder_SetParam(lc, AACENC_TRANSMUX, TT_MP4_RAW) || aacEncEncode(lc, NULL, NULL, NULL, NULL) ||
           aacEncInfo(lc, &info) || info.frameLength != 1024;
}

static void audio_block(const uint8_t *pcm, uint32_t bytes, uint32_t rate, uint64_t pts)
{
    static uint8_t out[2048];
    uint32_t n = bytes / 2;
    if (!pcm_rate) { if (lc_open(rate)) { fprintf(stderr, "AAC-LC encoder did not start\n"); exit(1); } pcm_rate = rate; }
    if (rate != pcm_rate || n > 4096) return;
    if (!lc_count) lc_next_pts = pts;
    memcpy(lc_pending + lc_count, pcm, n * 2); lc_count += n;
    while (lc_count >= 1024) {
        AACENC_BufDesc ib = { 0 }, ob = { 0 };
        AACENC_InArgs ia = { 0 };
        AACENC_OutArgs oa = { 0 };
        void *ip = lc_pending, *op = out;
        INT iid = IN_AUDIO_DATA, isz = 2048, iel = 2, oid = OUT_BITSTREAM_DATA, osz = sizeof out, oel = 1;
        ib.numBufs = 1; ib.bufs = &ip; ib.bufferIdentifiers = &iid; ib.bufSizes = &isz; ib.bufElSizes = &iel;
        ob.numBufs = 1; ob.bufs = &op; ob.bufferIdentifiers = &oid; ob.bufSizes = &osz; ob.bufElSizes = &oel;
        ia.numInSamples = 1024;
        if (aacEncEncode(lc, &ib, &ob, &ia, &oa)) return;
        if (oa.numOutBytes > 0) audio_packet(out, oa.numOutBytes, lc_next_pts, pcm_rate);
        lc_next_pts += 1024 * 1000 / pcm_rate;
        lc_count -= 1024; memmove(lc_pending, lc_pending + 1024, lc_count * 2);
    }
}
#endif

/* ---- delay line: everything passes through it, so event clips can start before the motion ---- */

struct item { struct item *next; uint64_t pts; uint32_t len, rate; int audio; uint8_t data[]; };   /* audio: 1 raw samples, 2 AAC-LC */
static struct item *queue_head, *queue_tail;
static uint64_t newest_pts, motion_last;
static int motion_seen;

static void enqueue(int audio, const uint8_t *data, uint32_t len, uint64_t pts, uint32_t rate)
{
    struct item *it = malloc(sizeof *it + len);
    if (!it) { fprintf(stderr, "out of memory\n"); exit(1); }
    it->next = NULL; it->pts = pts; it->len = len; it->rate = rate; it->audio = audio;
    memcpy(it->data, data, len);
    if (queue_tail) queue_tail->next = it; else queue_head = it;
    queue_tail = it;
    if (pts > newest_pts) newest_pts = pts;
    if (motion_file && !access(motion_file, F_OK)) { motion_last = newest_pts; motion_seen = 1; }
}

/* A frame is wanted when motion was seen no more than 10 s before it, or at any time since. */
static int wanted(uint64_t pts)
{
    return !motion_file || (motion_seen && motion_last + 10000 >= pts);
}

static void pump(int drain)
{
    while (queue_head && (drain || queue_head->pts + lead_ms <= newest_pts)) {
        struct item *it = queue_head;
        queue_head = it->next; if (!queue_head) queue_tail = NULL;
        if (!wanted(it->pts)) {
            if (fp) { flush_held(last_duration); close_file(); }
            held_valid = 0;
        } else if (it->audio == 2) {
            audio_packet(it->data, it->len, it->pts, it->rate);
        } else if (it->audio) {
#ifdef WITH_FDK
            audio_block(it->data, it->len, it->rate, it->pts);
#endif
        } else { memcpy(frame, it->data, it->len); video_frame(it->len, it->pts); }
        free(it);
    }
}

int main(int argc, char **argv)
{
    const char *file = NULL, *pcm_file = NULL;
    uint32_t key = 0, pcm_key = 0, type, len;
    unsigned duration = 0, idle = 0, seen_resyncs = 0, seen_overruns = 0;
    uint64_t pts;
    time_t started = time(NULL);
    int i, use_pcm = 0;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--key") && i + 1 < argc) key = strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--file") && i + 1 < argc) file = argv[++i];
        else if (!strcmp(argv[i], "--pcm-key") && i + 1 < argc) pcm_key = strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--pcm-file") && i + 1 < argc) pcm_file = argv[++i];
        else if (!strcmp(argv[i], "--root") && i + 1 < argc) root = argv[++i];
        else if (!strcmp(argv[i], "--clips") && i + 1 < argc) { i++; if (!strcmp(argv[i], "events")) { clip_kind = "event"; lead_ms = 7000; segment_ms = 120000; } else if (strcmp(argv[i], "continuous")) return 2; }
        else if (!strcmp(argv[i], "--motion-file") && i + 1 < argc) motion_file = argv[++i];
        else if (!strcmp(argv[i], "--retention") && i + 1 < argc) { i++; if (!strcmp(argv[i], "oldest")) retain_oldest = 1; else if (strcmp(argv[i], "off")) return 2; }
        else if (!strcmp(argv[i], "--reserve-mb") && i + 1 < argc) reserve_mb = strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--segment") && i + 1 < argc) segment_ms = atoi(argv[++i]) * 1000u;
        else if (!strcmp(argv[i], "--duration") && i + 1 < argc) duration = atoi(argv[++i]);
        else { fprintf(stderr, "usage: e30_rec (--key KEY | --file PATH) [--pcm-key KEY | --pcm-file PATH] --root DIR [--clips continuous|events --motion-file PATH] [--segment S] [--retention oldest|off] [--reserve-mb N] [--duration S]\n"); return 2; }
    }
    if (attach(&video_ring, key, file)) return 1;
    if (pcm_key || pcm_file) {
#ifdef WITH_FDK
        if (attach(&pcm_ring, pcm_key, pcm_file)) return 1;
        use_pcm = 1;
#else
        fprintf(stderr, "built without the AAC-LC encoder\n"); return 2;
#endif
    }
    frame = malloc(MAX_FRAME); held = malloc(MAX_FRAME); scratch = malloc(MAX_FRAME + 4096);
    if (!frame || !held || !scratch) return 1;
    signal(SIGINT, on_signal); signal(SIGTERM, on_signal);

    while (!stopping && (!duration || time(NULL) - started < (time_t)duration)) {
        int got = 0;
#ifdef WITH_FDK
        /* Audio first, so the sample rate is known before the first file is opened. */
        while (use_pcm && (len = next_frame(&pcm_ring, &type, &pts))) {
            got = 1;
            if (type == PCM_TYPE || type == AI_PCM_TYPE) {
                uint32_t rate = rd32(entry(&pcm_ring, (pcm_ring.idx + pcm_ring.entries - 1) % pcm_ring.entries) + 16);
                if (!pcm_rate) audio_block(frame, 0, rate, pts);         /* opens the encoder so the rate is known */
                enqueue(1, frame, len, pts, rate);
            }
        }
#endif
        if (!use_pcm || pcm_rate) {
            while ((len = next_frame(&video_ring, &type, &pts))) {
                got = 1;
                if (IS_VIDEO(type)) enqueue(0, frame, len, pts, 0);
                else if (type == LC_AUDIO_TYPE && !use_pcm) {
                    static uint8_t raw[2048];
                    uint64_t apts;
                    uint32_t n;
                    adts_add(&app_audio, frame, len, pts);
                    while ((n = adts_next(&app_audio, raw, sizeof raw, &apts))) {
                        if (!app_rate && app_audio.channels == 1) app_rate = app_audio.rate;
                        enqueue(2, raw, n, apts, app_audio.rate);
                    }
                }
            }
            if (video_ring.resyncs != seen_resyncs) { seen_resyncs = video_ring.resyncs; adts_reset(&app_audio); }
            if (video_ring.overruns != seen_overruns) {
                seen_overruns = video_ring.overruns;
                fprintf(stderr, "e30_rec: the reader had fallen a lap behind the stream buffer and started again (%u)\n", seen_overruns);
            }
        }
        pump(0);
        /* Frames coming in and none going out: the reader has lost its place in a way it cannot see.
         * The clip is closed and the reader starts again; the next key frame opens a new clip. */
        if (fp && (refused_run >= 60 || (video_in_us > video_out_us && video_in_us - video_out_us > 10000000))) {
            fprintf(stderr, "e30_rec: %u frames refused in a row, none written for %.1f s: the reader starts again\n",
                    refused_run, video_in_us > video_out_us ? (video_in_us - video_out_us) / 1e6 : 0.0);
            flush_held(last_duration); close_file(); held_valid = 0; refused_run = 0;
            resync(&video_ring);
        }
        if (got) idle = 0; else if (++idle > 3000) { fprintf(stderr, "e30_rec: buffers stopped moving\n"); break; }
        usleep(5000);
    }
    pump(1);
    flush_held(last_duration);
    close_file();
    if (app_audio.skipped) fprintf(stderr, "e30_rec: %u bytes of AAC-LC skipped while looking for frame headers\n", app_audio.skipped);
    fprintf(stderr, "e30_rec: %u file(s)\n", files_written);
    return 0;
}
