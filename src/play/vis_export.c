/* vis_export.c: the player's Export menu and a hidden renderer. The helper has its own Bare context,
 * sample feed and clock. It gets two private handles. Only the player can publish the completed file. */
#include "vis_export.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kit.h"
#include "plist.h"
#include "vis.h"
#include "vis_custom.h"
#include "vis_draw.h"
#include "vis_face.h"
#include "vis_feed.h"
#include "vis_list.h"
#include "../runout.h"
#include "../plat/plat.h"
#include "../plat/plat_launch.h"
#include "../plat/plat_worker.h"

typedef struct Quality {
    const char *label, *detail;
    int width, height, fps, mbps;
} Quality;

static const Quality qualities[] = {
    { "720p", "30 fps", 1280, 720, 30, 5 },
    { "1080p", "30 fps", 1920, 1080, 30, 10 },
    { "1080p", "60 fps", 1920, 1080, 60, 16 },
    { "1440p", "60 fps", 2560, 1440, 60, 28 },
    { "Vertical", "1080 \xC3\x97 1920, 60 fps", 1080, 1920, 60, 16 },
};
enum { QUALITY_COUNT = sizeof qualities / sizeof qualities[0] };
/* The size of the status file is the state. 1: the helper loads the style. 2: it looks for an encoder. From STATUS_STEP: the encoder
 * and the percent. */
enum { RETRY_CPU = 4, STATUS_STEP = 100, STATUS_LOAD = 1, STATUS_PROBE = 2 };
typedef struct Codec {
    const char *listed, *label;
    const wchar_t *name, *device;
    bool mf;
} Codec;

/* The same hardware order as the video editor. The first entry is software. */
static const Codec codecs[] = {
    { NULL, "CPU", NULL, NULL, false },
    { " h264_nvenc ", "NVIDIA NVENC", L"h264_nvenc", NULL, false },
    { " h264_qsv ", "Intel Quick Sync", L"h264_qsv", NULL, false },
    { " h264_amf ", "AMD AMF", L"h264_amf", NULL, false },
    { " h264_d3d12va ", "Direct3D 12", L"h264_d3d12va", L"d3d12va=hw", false },
    { " h264_mf ", "Media Foundation", L"h264_mf", NULL, true },
    { " h264_vaapi ", "VAAPI", L"h264_vaapi", L"vaapi=hw", false },
};
enum { CODEC_COUNT = sizeof codecs / sizeof codecs[0] };

static struct {
    VisExport *job;
    PlatProc *worker;
    PlatFile *request, *output;
    wchar_t destination[VIS_FILE_CAP];
    bool choosing;
} E;

bool vis_export_busy(void) { return E.worker != NULL; }

bool vis_export_open(void) {
    if (E.worker || E.choosing) return false;
    if (!vis_active()) { kit_say("Turn on the visualizer in Options > Visualizer first."); return false; }
    const char *problem = vis_feed_state_text();
    if (problem) { kit_say(problem); return false; }
    free(E.job);
    E.job = calloc(1, sizeof *E.job);
    if (!E.job || !vis_export_snapshot(E.job)) {
        if (vis_options()->style == VIS_STYLE_CUSTOM && vis_list_error()[0]) kit_say("This visualizer has an error. Choose a different one.");
        else kit_say("Couldn't read the song. Open a local audio file and try again.");
        return false;
    }
    return true;
}

/* A tall video has the picture for a tall window. */
static void find_backgrounds(VisExport *j) {
    memset(j->backgrounds, 0, sizeof j->backgrounds);
    if (j->opt.style != VIS_STYLE_PHONK) return;
    const Quality *q = &qualities[j->quality];
    const char *paths[4];
    int n = vis_face_paths((VisPlace)vis_phonk_place_of((int)j->opt.phonk_look), q->width > q->height, paths);
    for (int i = 0; i < n; i++) snprintf(j->backgrounds[i], sizeof j->backgrounds[i], "%s", paths[i]);
}

bool vis_export_menu(void) {
    VisExport *j = E.job;
    if (!j || E.choosing) return true;
    bare_column(.width = BARE_GROW, .padding = 10, .gap = 5) {
        kit_heading("EXPORT MP4");
        bare_text(vis_label(&j->opt), .size = 15, .weight = BARE_SEMIBOLD, .color = BARE_WHITE);
        bare_text(j->title, .size = 12, .color = DIM, .max_lines = 1, .ellipsis = true);
    }
    kit_separator();
    for (int i = 0; i < QUALITY_COUNT; i++) {
        if (kit_menu_row(BARE_IDI("export_quality", i), qualities[i].label, qualities[i].detail, false)) {
            char path[VIS_FILE_CAP * 3], name[1024], suggestion[1100];
            if (plat_utf16_to_utf8(j->file, -1, path, sizeof path) <= 0) path[0] = 0;
            plist_name(path, false, name, sizeof name);
            snprintf(suggestion, sizeof suggestion, "%s - Visualizer.mp4", name);
            j->quality = i;
            find_backgrounds(j);
            E.choosing = true;
            bare_file_dialog(BARE_ID("export_file"), BARE_FILE_SAVE, "MP4 video:mp4", suggestion);
            return true;
        }
    }
    bare_row(.padding = 8) {
        bare_text("Keep the player open until the export ends.", .size = 12, .color = DIM, .max_lines = 2);
    }
    return false;
}

static void close_attempt(void) {
    if (E.worker) plat_proc_free(E.worker);
    if (E.output) {
        plat_file_delete_on_close(E.output, true);
        plat_file_close(E.output);
    }
    plat_file_close(E.request);
    E.worker = NULL;
    E.request = E.output = NULL;
}

static void close_export(void) {
    close_attempt();
    free(E.job);
    memset(&E, 0, sizeof E);
}

void vis_export_cancel(void) {
    if (E.worker) {
        plat_proc_kill(E.worker, 1);
        plat_wait(E.worker, 1000);
        kit_say("Export canceled.");
    }
    close_export();
}

static bool start_export(void) {
    wchar_t temp[VIS_FILE_CAP], request[VIS_FILE_CAP], part[VIS_FILE_CAP], exe[VIS_FILE_CAP], cmd[VIS_FILE_CAP * 2];
    uint64_t nonce;
    if (!plat_random(&nonce, sizeof nonce) || !plat_temp_dir(temp, VIS_FILE_CAP) || !plat_exe_path(exe, VIS_FILE_CAP)) return false;
    const wchar_t *leaf = wcsrchr(E.destination, PLAT_SEP);
    if (!leaf) return false;
    int n = swprintf(part, VIS_FILE_CAP, L"%.*lscq-%016llx.part", (int)(leaf - E.destination + 1), E.destination, (unsigned long long)nonce);
    if (n <= 0 || n >= VIS_FILE_CAP) return false;
    n = swprintf(request, VIS_FILE_CAP, L"%lscq-%016llx.job", temp, (unsigned long long)nonce);
    if (n <= 0 || n >= VIS_FILE_CAP) return false;
    E.request = plat_file_open(request, PLAT_CREATE_NEW | PLAT_OPEN_READ | PLAT_OPEN_WRITE | PLAT_OPEN_DELETE_ON_CLOSE | PLAT_NEW_TEMPORARY);
    if (!E.request || !plat_make_private(request) || !plat_file_write_all(E.request, E.job, sizeof *E.job) ||
        !plat_file_seek(E.request, 0, PLAT_SEEK_SET, NULL)) return false;
    E.output = plat_file_open(part, PLAT_CREATE_NEW | PLAT_OPEN_WRITE | PLAT_OPEN_DELETE);
    if (!E.output || !plat_file_delete_on_close(E.output, true)) return false;
    n = swprintf(cmd, VIS_FILE_CAP * 2, L"\"%ls\" --render-visualizer %llu %llu", exe,
                 (unsigned long long)plat_worker_pipe_id(E.request), (unsigned long long)plat_worker_pipe_id(E.output));
    if (n <= 0 || n >= VIS_FILE_CAP * 2) return false;
    E.worker = plat_worker_start(exe, cmd, E.request, E.output);
    return E.worker != NULL;
}

static void chosen(const char *path) {
    if (!path[0]) { close_export(); return; }
    wchar_t name[VIS_FILE_CAP];
    int n = plat_utf8_to_utf16(path, -1, name, VIS_FILE_CAP - 4);
    if (n <= 0) goto failed;
    const wchar_t *dot = wcsrchr(name, L'.');
    if (!dot || _wcsicmp(dot, L".mp4")) wcscat(name, L".mp4");
    if (!plat_full_path(name, E.destination, VIS_FILE_CAP)) goto failed;
    if (plat_attrs(E.destination) != PLAT_ATTR_INVALID) {
        kit_say("That file already exists. Choose a new name.");
        close_export();
        return;
    }
    if (start_export()) return;
failed:
    kit_say("Couldn't start the export. Choose a different folder.");
    close_export();
}

void vis_export_frame(bool menu_open) {
    if (!menu_open && !E.choosing && !E.worker && E.job) close_export();
    if (E.choosing) {
        const char *path = bare_file_chosen(BARE_ID("export_file"));
        if (path) { E.choosing = false; chosen(path); }
    }
    if (!E.worker) return;
    uint32_t code;
    if (plat_proc_exit_code(E.worker, &code)) {
        if (code == RETRY_CPU && !E.job->cpu_only) {
            close_attempt();
            E.job->cpu_only = true;
            if (start_export()) { bare_wake(); return; }
        }
        uint64_t size;
        if (code || !plat_file_size(E.output, &size) || !size) {
            kit_say(code == 3 ? "Couldn't draw the visualizer." : "Couldn't export the video. Check ffmpeg and the free space.");
        } else if (plat_file_delete_on_close(E.output, false) && plat_file_rename(E.output, E.destination, false)) {
            plat_file_close(E.output);
            E.output = NULL;
            kit_say("Video exported.");
        } else kit_say("Couldn't save the video. Choose a new name.");
        close_export();
        return;
    }
    uint64_t progress = 0;
    plat_file_size(E.request, &progress);
    char label[64];
    uint64_t slot = progress / STATUS_STEP;
    if (!slot || slot > CODEC_COUNT)
        snprintf(label, sizeof label, "%s", E.job->cpu_only ? "Retrying on CPU" : progress == STATUS_LOAD ? "Loading the style" :
                                            progress == STATUS_PROBE ? "Checking the encoder" : "Preparing MP4");
    else if (E.job->duration > 0)
        snprintf(label, sizeof label, "Exporting MP4  %u%%  |  %s", (unsigned)(progress % STATUS_STEP), codecs[slot - 1].label);
    else snprintf(label, sizeof label, "Exporting MP4  |  %s", codecs[slot - 1].label);
    bare_row(.position = BARE_ABSOLUTE, .anchor = BARE_TOP, .y = 52, .pad = { 7, 12, 7, 12 },
             .color = SOLID, .radius = 10, .gap = 12, .align = BARE_CENTER) {
        bare_text(label, .size = 13, .color = BARE_WHITE);
        if (kit_button(BARE_ID("export_stop"), "Cancel export", false, false)) vis_export_cancel();
    }
    bare_wake_in(0.2f);
}

/* ---- The helper ---- */

typedef struct Encoder {
    PlatProc *proc;
    PlatFile *frames, *output, *status;
    const VisExport *job;
    int w, h;
    bool bgra, sent, hardware;
} Encoder;

/* Use identical device, filter and codec arguments in the trial and the actual encode. */
static int device_args(const Codec *c, const wchar_t **args) {
    if (!c->device) return 0;
    args[0] = L"-init_hw_device"; args[1] = c->device;
    args[2] = L"-filter_hw_device"; args[3] = L"hw";
    return 4;
}

static int video_args(const Codec *c, const wchar_t **args, const wchar_t *filter, const wchar_t *bitrate,
                      const wchar_t *software) {
    int n = 0;
    args[n++] = L"-vf"; args[n++] = filter;
    args[n++] = L"-c:v"; args[n++] = c->name ? c->name : software;
    if (c->mf) { args[n++] = L"-hw_encoding"; args[n++] = L"1"; }
    args[n++] = L"-b:v"; args[n++] = bitrate;
    return n;
}

static int choose_codec(const wchar_t *exe, const char *available, const Quality *q, const wchar_t *bitrate,
                        wchar_t filter[96]) {
    wchar_t source[64];
    swprintf(source, 64, L"color=s=%dx%d:r=%d", q->width, q->height, q->fps);
    for (int i = 1; available && i < CODEC_COUNT; i++) {
        const Codec *c = &codecs[i];
        if (!strstr(available, c->listed)) continue;
        swprintf(filter, 96, L"scale=%d:%d,setsar=1,format=nv12%ls", q->width, q->height, c->device ? L",hwupload" : L"");
        const wchar_t *trial[32] = { exe, L"-nostdin", L"-v", L"error", L"-xerror" };
        int n = 5;
        n += device_args(c, trial + n);
        trial[n++] = L"-f"; trial[n++] = L"lavfi"; trial[n++] = L"-i"; trial[n++] = source;
        trial[n++] = L"-frames:v"; trial[n++] = L"3";
        n += video_args(c, trial + n, filter, bitrate, NULL);
        trial[n++] = L"-f"; trial[n++] = L"null"; trial[n++] = L"-";
        RunOut result = { 0 };
        bool ok = run_output_soon(trial, n, 4096, 5000, NULL, NULL, &result) == RUN_ENDED && result.code == 0;
        free(result.text);
        if (ok) return i;
    }
    swprintf(filter, 96, L"scale=%d:%d,setsar=1,format=yuv420p", q->width, q->height);
    return 0;
}

static bool start_encoder(Encoder *e, int w, int h, bool bgra) {
    wchar_t exe[VIS_FILE_CAP], cmd[VIS_FILE_CAP * 3], size[32], fps[16], bitrate[16], stream[32], filter[96];
    if (!vis_find_ffmpeg(exe, VIS_FILE_CAP)) return false;
    const wchar_t *probe[] = { exe, L"-hide_banner", L"-encoders" };
    RunOut r = { 0 };
    run_output_soon(probe, 3, 128 * 1024, 10000, NULL, NULL, &r);
    bool openh264 = r.text && strstr(r.text, " libopenh264 ");
    const Quality *q = &qualities[e->job->quality];
    swprintf(size, 32, L"%dx%d", w, h);
    swprintf(fps, 16, L"%d", q->fps);
    swprintf(bitrate, 16, L"%dM", q->mbps);
    int id = choose_codec(exe, e->job->cpu_only ? NULL : r.text, q, bitrate, filter);
    free(r.text);
    e->hardware = id != 0;
    /* Each encoder owns a range of 100 sizes. The last two digits hold the percent. */
    static const char base[CODEC_COUNT * STATUS_STEP] = { 0 };
    if (!plat_file_write_all(e->status, base, (size_t)(id + 1) * STATUS_STEP - STATUS_PROBE)) return false;
    if (e->job->stream < 0) wcscpy(stream, L"1:a:0");
    else swprintf(stream, 32, L"1:%d", e->job->stream);
    const wchar_t *args[64] = { exe, L"-nostdin", L"-hide_banner", L"-v", L"error", L"-xerror" };
    int count = 6;
    count += device_args(&codecs[id], args + count);
    const wchar_t *inputs[] = {
        L"-f", L"rawvideo", L"-pixel_format", bgra ? L"bgra" : L"rgba", L"-video_size", size, L"-framerate", fps, L"-i", L"pipe:0",
        L"-protocol_whitelist", L"file,pipe", L"-i", e->job->file, L"-map", L"0:v:0", L"-map", stream,
    };
    memcpy(args + count, inputs, sizeof inputs);
    count += (int)(sizeof inputs / sizeof inputs[0]);
    count += video_args(&codecs[id], args + count, filter, bitrate, openh264 ? L"libopenh264" : L"libx264");
    const wchar_t *output[] = {
        L"-c:a", L"aac", L"-b:a", L"192k", L"-map_metadata", L"-1", L"-map_chapters", L"-1",
        L"-f", L"mp4", L"-fd", L"1", L"fd:"
    };
    memcpy(args + count, output, sizeof output);
    count += (int)(sizeof output / sizeof output[0]);
    int n = 0;
    for (int i = 0; i < count; i++)
        if (!vis_arg_append(cmd, VIS_FILE_CAP * 3, &n, args[i])) return false;
    PlatFile *input = NULL;
    if (!plat_pipe(&input, &e->frames, 1 << 20, true, false)) return false;
    PlatFile *err = plat_file_open(L"NUL", PLAT_OPEN_WRITE | PLAT_SHARE_ALL | PLAT_OPEN_INHERIT);
    if (err) {
        PlatProcSpec spec = { .exe = exe, .cmdline = cmd, .std_in = input, .std_out = e->output, .std_err = err,
            .flags = PLAT_PROC_NO_WINDOW | (id ? 0 : PLAT_PROC_LOW_PRIORITY) | PLAT_PROC_KILL_ON_CLOSE | PLAT_PROC_INHERIT };
        bool failed;
        e->proc = plat_launch_helper(&spec, &failed);
    }
    plat_file_close(input);
    plat_file_close(err);
    e->w = w;
    e->h = h;
    e->bgra = bgra;
    return e->proc != NULL;
}

static void send_frame(void *user, const void *pixels, int w, int h, int pitch, bool bgra) {
    Encoder *e = user;
    if (!pixels || w < 1 || h < 1 || pitch < w * 4) return;
    if (!e->proc && (!plat_file_write_all(e->status, "", 1) || !start_encoder(e, w, h, bgra))) return;
    if (w != e->w || h != e->h || bgra != e->bgra) return;
    if (pitch == w * 4) e->sent = plat_file_write_all(e->frames, pixels, (size_t)pitch * (size_t)h);
    else {
        for (int y = 0; y < h; y++)
            if (!plat_file_write_all(e->frames, (const unsigned char *)pixels + (size_t)y * (size_t)pitch, (size_t)w * 4)) return;
        e->sent = true;
    }
}

static int render(const VisExport *j, VisFeed *feed, PlatFile *status, Encoder *enc) {
    static VisAnalyser analyser;
    static VisAudio audio;
    static float samples[VIS_FFT_N], wide[VIS_WIDE_N];
    vis_analyser_reset(&analyser);
    const Quality *q = &qualities[j->quality];
    VisCoverColours colours = { 0 };
    VisFrame f = { .audio = &audio, .opt = &j->opt, .dt = 1.0f / (float)q->fps, .offline = true,
                   .title = j->title, .artist = j->artist, .animations = j->animations, .cover = &colours };
    if (j->width && j->height) {
        f.cover_image = bare_image_from_pixels(j->width, j->height, j->rgba);
        vis_cover_colours(j->rgba, j->width, j->height, &colours);
    }
    bool custom = j->opt.style == VIS_STYLE_CUSTOM;
    if (custom) {
        char why[256];
        f.script = vis_script_new(j->script, (size_t)j->script_len, j->script_file, why, sizeof why);
        if (!f.script) return 3;
        vis_script_set_values(f.script, j->script_values);
        f.samples = samples;
        f.duration = j->duration;
    }
    bool swarm = j->opt.style == VIS_STYLE_SWARM;
    if (swarm) {
        vis_swarm_video(&j->swarm, j->file, j->stream);
        vis_swarm_cover(f.cover_image, j->rgba, j->width, j->height, 1);
    }
    int result = 3, progress = 0;
    int64_t frame = 0;
    uint64_t deadline = plat_ticks_ms() + (swarm ? 130000 : 30000);       /* Swarm reads the whole song first */
    while (bare_frame()) {
        bare_continuous(true);
        if (frame && !enc->sent) { result = enc->hardware ? RETRY_CPU : 2; break; }
        f.size = bare_window_size();
        f.scale = bare_pixel_scale();
        if (j->opt.style == VIS_STYLE_PHONK) {
            for (int i = 0; i < 4 && j->backgrounds[i][0]; i++) {
                f.face = vis_face_load(j->backgrounds[i], (float)q->height * vis_phonk_zoom(&j->opt), &f.face_wait);
                if (f.face || f.face_wait) break;
            }
            if (f.face_wait) {
                if (plat_ticks_ms() >= deadline) break;
                continue;
            }
        }
        if (swarm && vis_swarm_waits()) {
            if (plat_ticks_ms() >= deadline) break;
            plat_sleep(5);
            continue;
        }
        double t = (double)frame / q->fps;
        vis_feed_set_time(feed, t);
        /* Phonk needs more samples ahead of the clock than the short spectrum does. */
        double ahead = j->opt.style == VIS_STYLE_PHONK ? (VIS_WIDE_N - VIS_FFT_N) / (2.0 * VIS_RATE) : 0;
        if (!vis_feed_wait(feed, t + ahead, 15000)) { result = 2; break; }
        VisFeedInfo info = vis_feed_info(feed);
        if (info.state == VIS_FEED_ENDED && t >= info.ring_end) { result = frame ? 0 : 2; break; }
        if (!vis_feed_window(feed, t, samples, VIS_FFT_N)) { result = 2; break; }
        if (j->opt.style == VIS_STYLE_PHONK) {
            vis_feed_window(feed, t, wide, VIS_WIDE_N);
            f.wide = wide;
        }
        f.time = f.position = t;
        vis_analyse(&analyser, samples, VIS_RATE, custom ? vis_script_bands(f.script) : vis_draw_bands(&j->opt, f.size), f.dt, &j->opt, true, &audio);
        bool drawn = true;
        bare_stack(.width = BARE_GROW, .height = BARE_GROW, .clip = true) {
            if (custom) drawn = vis_custom_draw(&f);
            else if (swarm) drawn = vis_swarm_video_draw(f.size, f.dt, t, samples);
            else if (j->opt.style == VIS_STYLE_PHONK) vis_phonk_draw(&f);
            else if (j->opt.style == VIS_STYLE_PARTICLES) vis_particles_draw(&f);
            else vis_ascii_draw(&f);
        }
        if (!drawn || !vis_custom_available() || !vis_phonk_available() || !vis_particles_available()) break;
        enc->sent = false;
        if (!frame && !bare_window_frames(send_frame, enc)) break;
        frame++;
        /* Append one byte per percent after the encoder marker, so the parent can poll
         * its size without a shared seek or any wait for the renderer. */
        int percent = j->duration > 0 ? (int)fmin(99, 100 * t / j->duration) : 0;
        if (percent > progress) {
            static const char marks[100] = { 0 };
            plat_file_write_all(status, marks, (size_t)(percent - progress));
            progress = percent;
        }
    }
    bare_window_frames(NULL, NULL);
    vis_swarm_free();
    if (f.cover_image) bare_image_free(f.cover_image);
    vis_script_free(f.script);
    vis_draw_free();
    return result;
}

int vis_export_worker(const char *input, const char *output) {
    PlatFile *request = plat_worker_pipe_open(strtoull(input, NULL, 10));
    PlatFile *file = plat_worker_pipe_open(strtoull(output, NULL, 10));
    static VisExport j;
    if (!request || !file || !plat_file_read_all(request, &j, sizeof j) ||
        (unsigned)j.quality >= QUALITY_COUNT || (unsigned)j.opt.style >= VIS_STYLE_OFF ||
        j.script_len < 0 || j.script_len > VIS_SCRIPT_MAX || (unsigned)j.width > VIS_COVER_MAX || (unsigned)j.height > VIS_COVER_MAX) return 2;
    j.script[VIS_SCRIPT_MAX] = j.script_file[sizeof j.script_file - 1] = j.script_values[sizeof j.script_values - 1] = 0;
    if (!plat_file_seek(request, 0, PLAT_SEEK_SET, NULL) || !plat_file_truncate(request)) return 2;
    /* Bare's test and capture scripts belong to the parent window only. */
    const char *vars[] = { "BARE_TEST", "BARE_CAPTURE", "BARE_RECORD", "BARE_EVENTS" };
    for (size_t i = 0; i < sizeof vars / sizeof vars[0]; i++) {
#ifdef _WIN32
        _putenv_s(vars[i], "");
#else
        unsetenv(vars[i]);
#endif
    }
    const Quality *q = &qualities[j.quality];
    BareMonitor monitors[16];
    int n = bare_monitors(monitors, 16);
    float scale = 1;
    for (int i = 0; i < n; i++) if (monitors[i].primary && monitors[i].scale > 0) scale = monitors[i].scale;
    if (!bare_window_with(.width = (int)ceilf((float)q->width / scale), .height = (int)ceilf((float)q->height / scale),
                          .title = "Export", .prepared = true, .fixed = true, .no_focus = true, .no_taskbar = true,
                          .frameless = true, .no_snapshot = true)) return 3;
    bare_background(BARE_RGB(0, 0, 0));
    VisFeed *feed = vis_feed_new(VIS_RATE);
    VisSource src;
    Encoder enc = { .output = file, .status = request, .job = &j };
    int result = 2;
    if (feed && vis_ffmpeg_source(j.file, j.stream, VIS_RATE, &src)) {
        vis_feed_open(feed, src);
        plat_file_write_all(request, "", STATUS_LOAD);
        result = render(&j, feed, request, &enc);
    }
    plat_file_close(enc.frames);
    if (enc.proc) {
        uint32_t code;
        if (!result && (!plat_wait(enc.proc, 60000) || !plat_proc_exit_code(enc.proc, &code) || code))
            result = enc.hardware ? RETRY_CPU : 2;
        plat_proc_free(enc.proc);
    } else if (!result) result = enc.hardware ? RETRY_CPU : 2;
    vis_feed_free(feed);
    plat_file_close(request);
    plat_file_close(file);
    bare_quit();
    return result;
}
