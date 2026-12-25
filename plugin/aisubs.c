/*****************************************************************************
 * aisubs.c: AI subtitle tracks for VLC 3.0.x
 *
 * Rule number one: subtitles may fail, playback must not. This plugin holds no
 * AI code. It is a thin client: one thread talks to the translate-vlc engine
 * over a unix socket, and the demux callback hands finished cues to VLC. No
 * VLC thread ever waits for the engine.
 *
 *  - "interface" module: attaches an aisubs:// subtitle source to every local
 *    video VLC opens.
 *  - "access_demux" module: that source. Its tracks show up in VLC's normal
 *    Subtitle > Sub Track menu and are filled while the movie plays.
 *****************************************************************************/
#define MODULE_STRING "aisubs"
#include <errno.h>
#include <poll.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <fcntl.h>

#include <vlc_common.h>
#include <vlc_plugin.h>
#include <vlc_demux.h>
#include <vlc_input.h>
#include <vlc_input_item.h>
#include <vlc_interface.h>
#include <vlc_playlist.h>
#include <vlc_url.h>
#include <vlc_vout.h>
#include <vlc_vout_osd.h>

#define SCHEME      "aisubs://"
#define ES_BASE     0x5A000          /* our track ids: ES_BASE + engine id */
#define MAX_TRACKS  32
#define MAX_CUES    60000
#define MAX_LINE    65536
#define STATUS_LEN  (CLOCK_FREQ + CLOCK_FREQ / 5)

static int  IntfOpen(vlc_object_t *);
static void IntfClose(vlc_object_t *);
static int  DemuxOpen(vlc_object_t *);
static void DemuxClose(vlc_object_t *);

vlc_module_begin()
    set_shortname("AI subtitles")
    set_description("AI subtitles: adds generated subtitle tracks to videos")
    set_category(CAT_INTERFACE)
    set_subcategory(SUBCAT_INTERFACE_CONTROL)
    set_capability("interface", 0)
    set_callbacks(IntfOpen, IntfClose)
    add_shortcut("aisubs")
    add_submodule()
        set_shortname("AI subtitles")
        set_description("AI subtitles track source")
        set_category(CAT_INPUT)
        set_subcategory(SUBCAT_INPUT_ACCESS)
        set_capability("access_demux", 0)
        set_callbacks(DemuxOpen, DemuxClose)
        add_shortcut("aisubs")
vlc_module_end()

/*****************************************************************************
 * Interface module
 *****************************************************************************/
struct intf_sys_t { playlist_t *pl; };

static bool WantsSubtitles(const char *uri)
{
    static const char *const audio[] = { "mp3", "flac", "ogg", "oga", "opus",
        "wav", "m4a", "aac", "wma", "ape", "aiff", "aif", "mka", "m3u", "m3u8",
        "pls", "xspf", "jpg", "jpeg", "png", "gif", "webp", "iso" };
    if (strncasecmp(uri, "file://", 7))
        return false;
    const char *dot = strrchr(uri, '.');
    if (dot && !strchr(dot, '/'))
        for (size_t i = 0; i < ARRAY_SIZE(audio); i++)
            if (!strcasecmp(dot + 1, audio[i]))
                return false;
    return true;
}

static int InputChanged(vlc_object_t *obj, const char *var, vlc_value_t old,
                        vlc_value_t cur, void *data)
{
    input_thread_t *input = cur.p_address;
    VLC_UNUSED(obj); VLC_UNUSED(var); VLC_UNUSED(old);
    if (input == NULL)
        return VLC_SUCCESS;

    char *uri = input_item_GetURI(input_GetItem(input));
    if (uri && WantsSubtitles(uri))
    {
        char *ours;
        if (asprintf(&ours, SCHEME "%s", uri + 7) >= 0)
        {
            /* queued: handled by the input thread, never blocks here */
            if (input_AddSlave(input, SLAVE_TYPE_SPU, ours, false, false, false))
                msg_Warn((intf_thread_t *)data, "could not attach AI subtitles");
            free(ours);
        }
    }
    free(uri);
    return VLC_SUCCESS;
}

static int IntfOpen(vlc_object_t *obj)
{
    intf_thread_t *intf = (intf_thread_t *)obj;
    intf_sys_t *sys = malloc(sizeof(*sys));
    if (!sys)
        return VLC_ENOMEM;
    sys->pl = pl_Get(intf);
    intf->p_sys = sys;
    var_AddCallback(sys->pl, "input-current", InputChanged, intf);
    msg_Dbg(intf, "AI subtitles ready");
    return VLC_SUCCESS;
}

static void IntfClose(vlc_object_t *obj)
{
    intf_thread_t *intf = (intf_thread_t *)obj;
    var_DelCallback(intf->p_sys->pl, "input-current", InputChanged, intf);
    free(intf->p_sys);
}

/*****************************************************************************
 * Track source
 *****************************************************************************/
typedef struct
{
    vlc_tick_t start, stop;
    char      *text;
    int        id;
    bool       sent;
} cue_t;

typedef struct
{
    int          id;
    char        *lang, *name;
    es_out_id_t *es;
    bool         was_on;             /* selected at the last demux call */
    char        *status;             /* shown while there is nothing better */
    vlc_tick_t   status_until;
    cue_t       *cues;               /* sorted by start */
    size_t       count, cap;
    vlc_tick_t   longest;
    /* set on tracks that are a re-timed copy of a track of the movie */
    int          fix_index;          /* n-th foreign subtitle track, or -1 */
    char        *fix_note;
    bool         fix_done;
} track_t;

struct demux_sys_t
{
    input_thread_t *input;
    char       *path;
    vlc_thread_t thread;
    int         wake[2];

    vlc_mutex_t lock;                /* everything below */
    track_t     tracks[MAX_TRACKS];
    int         ntracks;
    vlc_tick_t  next;                /* demux target date, no VLC_TICK_0 */
};

static void ClearCues(track_t *t)
{
    for (size_t i = 0; i < t->count; i++)
        free(t->cues[i].text);
    t->count = 0;
    t->longest = 0;
}

static track_t *FindTrack(demux_sys_t *sys, int id)
{
    for (int i = 0; i < sys->ntracks; i++)
        if (sys->tracks[i].id == id)
            return &sys->tracks[i];
    return NULL;
}

/* First cue with start >= t */
static size_t LowerBound(const track_t *t, vlc_tick_t when)
{
    size_t lo = 0, hi = t->count;
    while (lo < hi)
    {
        size_t mid = (lo + hi) / 2;
        if (t->cues[mid].start < when) lo = mid + 1; else hi = mid;
    }
    return lo;
}

static void InsertCue(track_t *t, int id, vlc_tick_t start, vlc_tick_t stop,
                      const char *text)
{
    if (t->count >= MAX_CUES || stop <= start || start < 0)
        return;
    if (t->count == t->cap)
    {
        size_t cap = t->cap ? t->cap * 2 : 256;
        cue_t *grown = realloc(t->cues, cap * sizeof(*grown));
        if (!grown)
            return;
        t->cues = grown;
        t->cap = cap;
    }
    char *copy = strdup(text);
    if (!copy)
        return;
    size_t at = LowerBound(t, start);
    memmove(&t->cues[at + 1], &t->cues[at], (t->count - at) * sizeof(cue_t));
    t->cues[at] = (cue_t){ .start = start, .stop = stop, .text = copy, .id = id };
    t->count++;
    if (stop - start > t->longest)
        t->longest = stop - start;
}

static void ResetSent(track_t *t)
{
    for (size_t i = 0; i < t->count; i++)
        t->cues[i].sent = false;
    t->status_until = 0;
}

/*** Wire format: one message per line, fields split by tabs, \-escapes ***/
static void Unescape(char *s)
{
    char *out = s;
    for (; *s; s++)
    {
        if (*s == '\\' && s[1])
        {
            s++;
            *out++ = *s == 'n' ? '\n' : *s == 't' ? '\t' : *s;
        }
        else
            *out++ = *s;
    }
    *out = '\0';
}

static bool SendLine(int fd, const char *fmt, ...)
{
    char *line;
    va_list ap;
    va_start(ap, fmt);
    int len = vasprintf(&line, fmt, ap);
    va_end(ap);
    if (len < 0)
        return false;
    /* The engine always drains its socket. A full buffer means it hangs, so
     * drop the connection instead of waiting for it. */
    bool ok = send(fd, line, len, MSG_NOSIGNAL | MSG_DONTWAIT) == len;
    free(line);
    return ok;
}

static bool SendField(int fd, const char *verb, const char *value)
{
    char *esc = malloc(strlen(value) * 2 + 1), *o = esc;
    if (!esc)
        return false;
    for (const char *s = value; *s; s++)
    {
        if (*s == '\n' || *s == '\t' || *s == '\\')
        {
            *o++ = '\\';
            *o++ = *s == '\n' ? 'n' : *s == '\t' ? 't' : '\\';
        }
        else
            *o++ = *s;
    }
    *o = '\0';
    bool ok = SendLine(fd, "%s\t%s\n", verb, esc);
    free(esc);
    return ok;
}

static void Osd(demux_sys_t *sys, const char *text)
{
    vout_thread_t *vout = input_GetVout(sys->input);
    if (vout)
    {
        vout_OSDMessage(vout, VOUT_SPU_CHANNEL_OSD, "%s", text);
        vlc_object_release(vout);
    }
}

static void HandleLine(demux_t *demux, char *line)
{
    demux_sys_t *sys = demux->p_sys;
    char *f[8] = { NULL };
    int n = 0;
    for (char *p = line; n < 8; )
    {
        f[n++] = p;
        char *tab = strchr(p, '\t');
        if (!tab)
            break;
        *tab = '\0';
        p = tab + 1;
    }
    for (int i = 0; i < n; i++)
        Unescape(f[i]);

    if (!strcmp(f[0], "NOTE") && n >= 2)
    {
        Osd(sys, f[1]);
        return;
    }
    if (n < 2)
        return;

    int id = atoi(f[1]);
    vlc_mutex_lock(&sys->lock);
    track_t *t = FindTrack(sys, id);
    if (!strcmp(f[0], "TRACK") && n >= 4)
    {
        if (!t && sys->ntracks < MAX_TRACKS && id >= 0)
        {
            t = &sys->tracks[sys->ntracks];
            *t = (track_t){ .id = id, .fix_index = -1,
                            .lang = strdup(f[2]), .name = strdup(f[3]) };
            if (t->lang && t->name)
                sys->ntracks++;
            else
            {
                free(t->lang);
                free(t->name);
            }
        }
    }
    else if (!t)
        ;
    else if (!strcmp(f[0], "CUE") && n >= 6)
    {
        int cue = atoi(f[2]);
        InsertCue(t, cue, atoll(f[3]) * 1000, atoll(f[4]) * 1000, f[5]);
    }
    else if (!strcmp(f[0], "CLEAR"))
        ClearCues(t);
    else if (!strcmp(f[0], "STATUS"))
    {
        free(t->status);
        t->status = n >= 3 && f[2][0] ? strdup(f[2]) : NULL;
        t->status_until = 0;
    }
    else if (!strcmp(f[0], "FIX") && n >= 4)
    {
        t->fix_index = atoi(f[2]);
        free(t->fix_note);
        t->fix_note = strdup(f[3]);
    }
    vlc_mutex_unlock(&sys->lock);
}

/*** Engine connection ***/
static int TryConnect(const char *dir, const char *name)
{
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    if (!dir || (size_t)snprintf(sa.sun_path, sizeof(sa.sun_path), "%s/%s",
                                 dir, name) >= sizeof(sa.sun_path))
        return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return -1;
    int size = 1 << 20;
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)))
    {
        close(fd);
        return -1;
    }
    return fd;
}

static int Connect(void)
{
    const char *over = getenv("TRANSLATE_VLC_SOCKET_DIR");
    if (over)
        return TryConnect(over, "translate-vlc.sock");
    int fd = TryConnect(getenv("SNAP_USER_COMMON"), "translate-vlc.sock");
    if (fd < 0)
        fd = TryConnect(getenv("XDG_RUNTIME_DIR"), "translate-vlc.sock");
    return fd;
}

typedef struct
{
    int64_t spu, pos;
    int     audio, subs;
    vlc_tick_t pos_sent;
} view_t;                            /* what the engine was last told */

/* Position of the selected audio track among the audio tracks, or -1. */
static int AudioIndex(input_thread_t *input)
{
    vlc_value_t list;
    int64_t cur = var_GetInteger(input, "audio-es");
    int at = -1, n = 0;
    if (cur < 0 || var_Change(input, "audio-es", VLC_VAR_GETCHOICES, &list, NULL))
        return -1;
    for (int i = 0; i < list.p_list->i_count; i++)
    {
        int64_t id = list.p_list->p_values[i].i_int;
        if (id < 0)
            continue;
        if (id == cur)
            at = n;
        n++;
    }
    var_FreeList(&list, NULL);
    return at;
}

/* Id of the n-th subtitle track that is not ours, or -1. */
static int64_t ForeignSpu(input_thread_t *input, int index)
{
    vlc_value_t list;
    int64_t found = -1;
    int n = 0;
    if (var_Change(input, "spu-es", VLC_VAR_GETCHOICES, &list, NULL))
        return -1;
    for (int i = 0; i < list.p_list->i_count && found < 0; i++)
    {
        int64_t id = list.p_list->p_values[i].i_int;
        if (id < 0 || (id >= ES_BASE && id < ES_BASE + 0x1000))
            continue;
        if (n++ == index)
            found = id;
    }
    var_FreeList(&list, NULL);
    return found;
}

static bool SendSubs(int fd, demux_sys_t *sys, view_t *v)
{
    input_item_t *item = input_GetItem(sys->input);
    char *uris[16];
    int n = 0;
    vlc_mutex_lock(&item->lock);
    for (int i = 0; i < item->i_slaves && n < 16; i++)
        if (item->pp_slaves[i]->i_type == SLAVE_TYPE_SPU &&
            !strncmp(item->pp_slaves[i]->psz_uri, "file://", 7) &&
            (uris[n] = strdup(item->pp_slaves[i]->psz_uri)) != NULL)
            n++;
    vlc_mutex_unlock(&item->lock);
    bool ok = true;
    for (int i = 0; i < n; i++)
    {
        if (i >= v->subs && ok)
        {
            char *path = vlc_uri2path(uris[i]);
            if (path)
                ok = SendField(fd, "SUB", path);
            free(path);
        }
        free(uris[i]);
    }
    if (n > v->subs)
        v->subs = n;
    return ok;
}

/* Tell the engine what changed in the player. False when the link is dead. */
static bool Report(int fd, demux_sys_t *sys, view_t *v)
{
    int64_t pos = var_GetInteger(sys->input, "time") / 1000;
    vlc_tick_t now = mdate();
    if (llabs(pos - v->pos) > 1500 || (pos != v->pos && now - v->pos_sent > CLOCK_FREQ))
    {
        if (!SendLine(fd, "POS\t%"PRId64"\n", pos))
            return false;
        v->pos = pos;
        v->pos_sent = now;
    }
    int audio = AudioIndex(sys->input);
    if (audio >= 0 && audio != v->audio)
    {
        if (!SendLine(fd, "AUDIO\t%d\n", audio))
            return false;
        v->audio = audio;
    }
    if (!SendSubs(fd, sys, v))
        return false;

    int64_t spu = var_GetInteger(sys->input, "spu-es");

    /* A subtitle that was found to be out of time is selected: move to the
     * repaired copy, once. The user can still go back. */
    int64_t go = -1;
    char *note = NULL;
    vlc_mutex_lock(&sys->lock);
    for (int i = 0; i < sys->ntracks && go < 0 && spu >= 0; i++)
    {
        track_t *t = &sys->tracks[i];
        if (t->fix_index < 0 || t->fix_done || !t->es)
            continue;
        vlc_mutex_unlock(&sys->lock);
        int64_t orig = ForeignSpu(sys->input, t->fix_index);
        vlc_mutex_lock(&sys->lock);
        if (orig == spu)
        {
            t->fix_done = true;
            go = ES_BASE + t->id;
            note = t->fix_note ? strdup(t->fix_note) : NULL;
        }
    }
    vlc_mutex_unlock(&sys->lock);
    if (go >= 0)
    {
        var_SetInteger(sys->input, "spu-es", go);
        if (note)
            Osd(sys, note);
        spu = go;
    }
    free(note);

    if (spu != v->spu)
    {
        int64_t ours = spu >= ES_BASE && spu < ES_BASE + 0x1000 ? spu - ES_BASE : -1;
        if (!SendLine(fd, "SELECT\t%"PRId64"\n", ours))
            return false;
        v->spu = spu;
    }
    return true;
}

static void *Worker(void *data)
{
    demux_t *demux = data;
    demux_sys_t *sys = demux->p_sys;
    char *buf = malloc(MAX_LINE);
    size_t len = 0;
    int fd = -1, retry = 250;
    bool skip = false;
    view_t view;

    while (buf)
    {
        if (fd < 0)
        {
            fd = Connect();
            if (fd >= 0)
            {
                msg_Dbg(demux, "connected to the subtitle engine");
                len = 0;
                skip = false;
                view = (view_t){ .spu = -2, .pos = -1, .audio = -1 };
                /* A new engine sends every cue again. */
                vlc_mutex_lock(&sys->lock);
                for (int i = 0; i < sys->ntracks; i++)
                    ClearCues(&sys->tracks[i]);
                vlc_mutex_unlock(&sys->lock);
                if (!SendLine(fd, "HELLO\t1\n") || !SendField(fd, "OPEN", sys->path))
                {
                    close(fd);
                    fd = -1;
                }
            }
        }

        struct pollfd p[2] = { { .fd = sys->wake[0], .events = POLLIN },
                               { .fd = fd, .events = POLLIN } };
        int got = poll(p, 2, fd < 0 ? retry : 200);
        if (p[0].revents)
            break;
        if (fd < 0)
        {
            retry = __MIN(retry * 2, 10000);
            continue;
        }

        bool dead = false;
        if (got > 0 && p[1].revents)
        {
            ssize_t r = recv(fd, buf + len, MAX_LINE - 1 - len, 0);
            if (r == 0 || (r < 0 && errno != EAGAIN && errno != EINTR))
                dead = true;
            else if (r > 0)
            {
                retry = 250;
                len += r;
                char *line = buf, *nl;
                while ((nl = memchr(line, '\n', buf + len - line)) != NULL)
                {
                    *nl = '\0';
                    if (!skip)
                        HandleLine(demux, line);
                    skip = false;
                    line = nl + 1;
                }
                len = buf + len - line;
                memmove(buf, line, len);
                if (len >= MAX_LINE - 1)   /* absurdly long line: drop it */
                {
                    len = 0;
                    skip = true;
                }
            }
        }
        if (dead || !Report(fd, sys, &view))
        {
            msg_Warn(demux, "lost the subtitle engine, reconnecting");
            /* Finished lines stay. "Listening" is no longer true. */
            vlc_mutex_lock(&sys->lock);
            for (int i = 0; i < sys->ntracks; i++)
            {
                free(sys->tracks[i].status);
                sys->tracks[i].status = NULL;
            }
            vlc_mutex_unlock(&sys->lock);
            close(fd);
            fd = -1;
        }
    }
    if (fd >= 0)
        close(fd);
    free(buf);
    return NULL;
}

/*** VLC side ***/
static void SendCue(demux_t *demux, track_t *t, vlc_tick_t start, vlc_tick_t stop,
                    const char *text)
{
    block_t *b = block_Alloc(strlen(text) + 1);
    if (!b)
        return;
    memcpy(b->p_buffer, text, b->i_buffer);
    b->i_pts = b->i_dts = VLC_TICK_0 + start;
    b->i_length = stop - start;
    es_out_Send(demux->out, t->es, b);
}

static void AddTrack(demux_t *demux, track_t *t)
{
    es_format_t fmt;
    es_format_Init(&fmt, SPU_ES, VLC_CODEC_SUBT);
    fmt.i_id = ES_BASE + t->id;
    int64_t program = var_GetInteger(demux->p_sys->input, "program");
    fmt.i_group = program > 0 ? program : 0;
    fmt.i_priority = ES_PRIORITY_NOT_DEFAULTABLE;   /* only when picked */
    fmt.psz_language = *t->lang ? strdup(t->lang) : NULL;
    fmt.psz_description = strdup(t->name);
    fmt.subs.psz_encoding = strdup("UTF-8");
    t->es = es_out_Add(demux->out, &fmt);
    es_format_Clean(&fmt);
}

static int Demux(demux_t *demux)
{
    demux_sys_t *sys = demux->p_sys;
    vlc_mutex_lock(&sys->lock);
    vlc_tick_t now = sys->next;
    for (int i = 0; i < sys->ntracks; i++)
    {
        track_t *t = &sys->tracks[i];
        if (!t->es)
        {
            AddTrack(demux, t);
            if (!t->es)
                continue;
        }
        bool on = false;
        es_out_Control(demux->out, ES_OUT_GET_ES_STATE, t->es, &on);
        if (on && !t->was_on)
            ResetSent(t);
        t->was_on = on;
        if (!on)
            continue;

        bool any = false;
        for (size_t c = LowerBound(t, now - t->longest); c < t->count
             && t->cues[c].start <= now; c++)
        {
            cue_t *cue = &t->cues[c];
            if (cue->stop <= now - CLOCK_FREQ / 2)
                continue;
            any = true;
            if (!cue->sent)
            {
                SendCue(demux, t, cue->start, cue->stop, cue->text);
                cue->sent = true;
            }
        }
        if (t->status && !any && now >= t->status_until)
        {
            SendCue(demux, t, now, now + STATUS_LEN, t->status);
            t->status_until = now + STATUS_LEN;
        }
    }
    vlc_mutex_unlock(&sys->lock);
    return VLC_DEMUXER_SUCCESS;      /* never "end of file": cues may still come */
}

static int Control(demux_t *demux, int query, va_list args)
{
    demux_sys_t *sys = demux->p_sys;
    switch (query)
    {
        case DEMUX_CAN_SEEK:
        case DEMUX_CAN_PAUSE:
        case DEMUX_CAN_CONTROL_PACE:
            *va_arg(args, bool *) = true;
            return VLC_SUCCESS;
        case DEMUX_SET_PAUSE_STATE:
            return VLC_SUCCESS;
        case DEMUX_GET_PTS_DELAY:
            *va_arg(args, int64_t *) = 0;
            return VLC_SUCCESS;
        case DEMUX_GET_LENGTH:
            *va_arg(args, int64_t *) = 0;
            return VLC_SUCCESS;
        case DEMUX_GET_TIME:
            vlc_mutex_lock(&sys->lock);
            *va_arg(args, int64_t *) = sys->next;
            vlc_mutex_unlock(&sys->lock);
            return VLC_SUCCESS;
        case DEMUX_SET_TIME:
            vlc_mutex_lock(&sys->lock);
            sys->next = va_arg(args, int64_t);
            for (int i = 0; i < sys->ntracks; i++)
                ResetSent(&sys->tracks[i]);
            vlc_mutex_unlock(&sys->lock);
            return VLC_SUCCESS;
        case DEMUX_SET_NEXT_DEMUX_TIME:
            vlc_mutex_lock(&sys->lock);
            sys->next = va_arg(args, int64_t);
            vlc_mutex_unlock(&sys->lock);
            return VLC_SUCCESS;
        default:
            return VLC_EGENERIC;
    }
}

static int DemuxOpen(vlc_object_t *obj)
{
    demux_t *demux = (demux_t *)obj;
    if (strcasecmp(demux->psz_access, "aisubs") || !demux->p_input || !demux->out)
        return VLC_EGENERIC;
    /* One source per movie, also when VLC replays an item it kept. */
    if (var_Type(demux->p_input, "aisubs-active"))
        return VLC_EGENERIC;

    demux_sys_t *sys = calloc(1, sizeof(*sys));
    if (!sys)
        return VLC_ENOMEM;
    char *uri;
    if (asprintf(&uri, "file://%s", demux->psz_location) >= 0)
    {
        sys->path = vlc_uri2path(uri);
        free(uri);
    }
    if (!sys->path || pipe2(sys->wake, O_CLOEXEC))
        goto error;
    sys->input = demux->p_input;
    vlc_mutex_init(&sys->lock);
    demux->p_sys = sys;
    demux->pf_demux = Demux;
    demux->pf_control = Control;
    if (vlc_clone(&sys->thread, Worker, demux, VLC_THREAD_PRIORITY_LOW))
    {
        vlc_mutex_destroy(&sys->lock);
        close(sys->wake[0]);
        close(sys->wake[1]);
        goto error;
    }
    var_Create(sys->input, "aisubs-active", VLC_VAR_BOOL);
    return VLC_SUCCESS;
error:
    free(sys->path);
    free(sys);
    return VLC_EGENERIC;
}

static void DemuxClose(vlc_object_t *obj)
{
    demux_t *demux = (demux_t *)obj;
    demux_sys_t *sys = demux->p_sys;
    if (write(sys->wake[1], "x", 1) != 1)
        close(sys->wake[1]), sys->wake[1] = -1;     /* hangup also wakes it */
    vlc_join(sys->thread, NULL);
    for (int i = 0; i < sys->ntracks; i++)
    {
        track_t *t = &sys->tracks[i];
        if (t->es)
            es_out_Del(demux->out, t->es);
        ClearCues(t);
        free(t->cues);
        free(t->lang);
        free(t->name);
        free(t->status);
        free(t->fix_note);
    }
    var_Destroy(sys->input, "aisubs-active");
    vlc_mutex_destroy(&sys->lock);
    close(sys->wake[0]);
    if (sys->wake[1] >= 0)
        close(sys->wake[1]);
    free(sys->path);
    free(sys);
}
