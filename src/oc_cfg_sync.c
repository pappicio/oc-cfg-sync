/*
 * oc-cfg-sync: compares and aligns the Klipper configs of the OpenCreator repository (GitHub), of the printer (SoC) and of the SBC,
 * two at a time: a left side that is read, and a right side that is written.
 *
 * Small native daemon for the Creator 5 (oc-plugin startup item). It only moves files, through /tmp/oc-cfg-sync/{repo,soc,sbc}:
 *   repo   <repo>/<subdir>/ *.cfg from GitHub (/opt/bin/curl), never written
 *   soc    the config folder of this printer, read and written directly: it works also in tunneled mode, with its Moonraker off
 *   sbc    the config folder of the SBC, through its Moonraker
 * Every write makes a backup first, next to the files (config/oc-cfg-sync-backup/<date>/<file>.bak).
 * Parsing, rules, section compare and merge run in the browser (web/index.html), the same page of oc-tunneled-cfg-sync.
 *
 *   oc-cfg-sync [--port N] [--dir PLUGIN_DIR]
 *
 * Settings: $OC_PLUGIN_DATA/settings.conf (key=value). The machine that runs Klipper now (state, restart) is told by the tunnel
 * marker, like oc-plugin does: tunneled.sh executable = the SBC.
 *
 * This file may be distributed under the terms of the GNU GPLv3 license.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define VERSION     "1.7.0"
#define TUNNEL_MARK "/usr/data/opencreator/tunneled/tunneled.sh"
#define SOC_MOON    "http://127.0.0.1:7125"
#define SOC_CONFIG  "/usr/data/opencreator/klipper/config"
#define MOON_FILE   "/usr/data/opencreator/plugins/.moonraker-url"   /* oc-plugin: the Moonraker of the SBC */
#define TMP         "/tmp/oc-cfg-sync"
#define BACKUP_DIR  "oc-cfg-sync-backup"
#define MAX_HEADER  16384
#define MAX_BODY    (4 * 1024 * 1024)
#define MAX_FILES   512
#define MAX_OTHERS  20000

static const char *CURL_CANDIDATES[] = { "/opt/bin/curl", "/usr/bin/curl", "/bin/curl", NULL };
static const char *g_curl;
static long g_started;   /* the page reloads when this changes (daemon or printer restarted) */
static char g_dir[512] = ".";
static char g_data[512];
static int g_port = 8791;

static struct {
    char repo[160], ref[80], subdir[256], moonraker[256], apikey[160], ignore[1024], override[256], paths[4096], readonly[4096];
} S;

/* ---- small helpers ------------------------------------------------------------ */

static void logmsg(const char *fmt, ...)
{
    char ts[32];
    time_t now = time(NULL);
    va_list ap;
    strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", localtime(&now));
    printf("%s ", ts);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
}

static int safe_rel(const char *p)
{
    /* relative path of plain names: letters, digits, . _ - + / ; no "..", no leading / */
    const char *c;
    if (!p || !*p || *p == '/' || strlen(p) > 300)
        return 0;
    for (c = p; *c; c++)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') ||
              *c == '.' || *c == '_' || *c == '-' || *c == '+' || *c == '/'))
            return 0;
    if (strstr(p, "..") || strstr(p, "//"))
        return 0;
    return 1;
}

static int ends_with(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && strcmp(s + a - b, suf) == 0;
}

static int mkdir_p(const char *path)
{
    char tmp[1024], *p;
    snprintf(tmp, sizeof tmp, "%s", path);
    for (p = tmp + 1; *p; p++)
        if (*p == '/') {
            *p = 0;
            if (mkdir(tmp, 0755) < 0 && errno != EEXIST)
                return -1;
            *p = '/';
        }
    return (mkdir(tmp, 0755) < 0 && errno != EEXIST) ? -1 : 0;
}

static int mkdir_parent(const char *file)
{
    char d[1024], *s;
    snprintf(d, sizeof d, "%s", file);
    s = strrchr(d, '/');
    if (!s)
        return 0;
    *s = 0;
    return mkdir_p(d);
}

static char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    char *buf;
    long n;
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0 || n > 64L * 1024 * 1024) {
        fclose(f);
        return NULL;
    }
    buf = malloc((size_t)n + 1);
    if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        buf = NULL;
    }
    fclose(f);
    if (buf) {
        buf[n] = 0;
        if (len)
            *len = (size_t)n;
    }
    return buf;
}

static int write_file(const char *path, const char *data, size_t len)
{
    char tmp[1100];
    FILE *f;
    if (mkdir_parent(path) < 0)
        return -1;
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    f = fopen(tmp, "wb");
    if (!f)
        return -1;
    if (fwrite(data, 1, len, f) != len) {
        fclose(f);
        unlink(tmp);
        return -1;
    }
    if (fclose(f) != 0) {
        unlink(tmp);
        return -1;
    }
    return rename(tmp, path);
}

/* growable string */
typedef struct { char *s; size_t n, cap; } buf_t;

static void b_add(buf_t *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 1024;
        while (cap < b->n + n + 1)
            cap *= 2;
        b->s = realloc(b->s, cap);
        b->cap = cap;
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}
static void b_str(buf_t *b, const char *s) { b_add(b, s, strlen(s)); }
static void b_fmt(buf_t *b, const char *fmt, ...)
{
    char tmp[2048];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n > 0)
        b_add(b, tmp, (size_t)n < sizeof tmp ? (size_t)n : sizeof tmp - 1);
}
static void b_json_str(buf_t *b, const char *s)
{
    b_str(b, "\"");
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            char e[2] = { '\\', (char)c };
            b_add(b, e, 2);
        } else if (c < 0x20) {
            b_fmt(b, "\\u%04x", c);
        } else {
            b_add(b, (const char *)&c, 1);
        }
    }
    b_str(b, "\"");
}

/* ---- running curl --------------------------------------------------------------- */

/* Runs argv (no shell); stdout captured into out (NUL-terminated). Returns exit code, -1 on error. */
static int run_capture(char *const argv[], char *out, size_t outsz, int timeout_s)
{
    int pfd[2], status = 0;
    pid_t pid;
    size_t got = 0;
    time_t start = time(NULL);
    if (pipe(pfd) < 0)
        return -1;
    pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0) {
        int nul = open("/dev/null", O_RDWR);
        dup2(pfd[1], 1);
        if (nul >= 0) {
            dup2(nul, 0);
            dup2(nul, 2);
        }
        close(pfd[0]);
        close(pfd[1]);
        execv(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);
    fcntl(pfd[0], F_SETFL, O_NONBLOCK);
    for (;;) {
        char tmp[512];
        ssize_t n = read(pfd[0], tmp, sizeof tmp);
        if (n > 0) {
            size_t take = (size_t)n;
            if (got + take >= outsz)
                take = outsz - got - 1;
            memcpy(out + got, tmp, take);
            got += take;
            continue;
        }
        if (n == 0)
            break;
        if (errno != EAGAIN && errno != EINTR)
            break;
        if (time(NULL) - start > timeout_s + 5) {
            kill(pid, SIGKILL);
            break;
        }
        usleep(20000);
    }
    close(pfd[0]);
    out[got] = 0;
    if (waitpid(pid, &status, 0) < 0)
        return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

enum { M_GET, M_POST, M_DELETE };

/* curl request. outfile: response body (NULL: discarded). form: NULL-terminated -F values.
 * Returns the HTTP status code (0 on transport error). */
static int curl_req(int method, const char *url, const char *outfile, const char *const *form,
                    int moonraker, int timeout_s)
{
    char *argv[40], tmo[16], hdr[200], code[64];
    int a = 0, rc, i;
    if (!g_curl)
        return 0;
    snprintf(tmo, sizeof tmo, "%d", timeout_s);
    argv[a++] = (char *)g_curl;
    argv[a++] = "-s";
    argv[a++] = "-L";
    argv[a++] = "--max-time";
    argv[a++] = tmo;
    argv[a++] = "-o";
    argv[a++] = (char *)(outfile ? outfile : "/dev/null");
    argv[a++] = "-w";
    argv[a++] = "%{http_code}";
    if (method == M_POST && !form) {
        argv[a++] = "-X";
        argv[a++] = "POST";
    } else if (method == M_DELETE) {
        argv[a++] = "-X";
        argv[a++] = "DELETE";
    }
    if (moonraker && S.apikey[0]) {
        snprintf(hdr, sizeof hdr, "X-Api-Key: %s", S.apikey);
        argv[a++] = "-H";
        argv[a++] = hdr;
    }
    if (!moonraker) {
        argv[a++] = "-H";
        argv[a++] = "User-Agent: oc-cfg-sync";
    }
    for (i = 0; form && form[i] && a < 36; i++) {
        argv[a++] = "-F";
        argv[a++] = (char *)form[i];
    }
    argv[a++] = (char *)url;
    argv[a] = NULL;
    if (outfile)
        mkdir_parent(outfile);
    rc = run_capture(argv, code, sizeof code, timeout_s);
    if (rc != 0)
        return 0;
    return atoi(code);
}

/* tunneled when the tunnel script is executable (same test as oc-plugin) */
static int is_tunneled(void)
{
    const char *m = getenv("OC_CFG_TUNNEL_MARK");   /* tests */
    return access(m && *m ? m : TUNNEL_MARK, X_OK) == 0;
}

static int own_moonraker(const char *url)
{
    return !strncmp(url, "http://127.0.0.1:7125", 21) || !strncmp(url, "http://localhost:7125", 21);
}

/* The Moonraker of the SBC: Settings, else what oc-plugin knows, else (search) looked for on the network. "" if not found. In SoC
 * mode oc-plugin gives the one of the printer: not good here. */
static const char *sbc_moonraker(int search)
{
    static char found[256];
    const char *env = getenv("OC_MOONRAKER_URL");
    char *data;
    if (S.moonraker[0] && !own_moonraker(S.moonraker))
        return S.moonraker;
    if (env && *env && !own_moonraker(env))
        return env;
    if ((data = read_file(MOON_FILE, NULL))) {
        data[strcspn(data, "\r\n ")] = 0;
        if (!strncmp(data, "http", 4) && !own_moonraker(data))
            snprintf(found, sizeof found, "%s", data);
        free(data);
    }
    if (!found[0] && search) {
        char script[600], ip[64];
        char *argv[] = { "/usr/data/python-hf/bin/python3", "-I", script, "find", NULL };
        if (access(argv[0], X_OK) < 0)
            argv[0] = "/usr/prog/Python-3.8.2/bin/python3";
        snprintf(script, sizeof script, "%s/scripts/oc_other.py", g_dir);
        if (run_capture(argv, ip, sizeof ip, 30) == 0) {
            ip[strcspn(ip, "\r\n ")] = 0;
            if (ip[0])
                snprintf(found, sizeof found, "http://%s:7125", ip);
        }
    }
    return found;
}

/* the Moonraker of the machine that runs Klipper now */
static const char *target_moonraker(void)
{
    const char *soc = getenv("OC_CFG_SOC_MOONRAKER");   /* tests */
    if (is_tunneled()) return sbc_moonraker(0);
    return soc && *soc ? soc : SOC_MOON;
}

static void url_of(char *out, size_t sz, const char *base, const char *path, const char *rel)
{
    size_t n;
    snprintf(out, sz, "%s", base);
    n = strlen(out);
    while (n && out[n - 1] == '/')
        out[--n] = 0;
    snprintf(out + n, sz - n, "%s%s", path, rel);
}
static void moonraker_url(char *out, size_t sz, const char *path) { url_of(out, sz, target_moonraker(), path, ""); }

/* ---- settings ----------------------------------------------------------------------- */

static void settings_path(char *out, size_t sz) { snprintf(out, sz, "%s/settings.conf", g_data); }

static void load_settings(void)
{
    char path[600], line[4400];
    FILE *f;
    snprintf(S.repo, sizeof S.repo, "FlashForge-C5-Modding-Group/opencreator-fs");
    snprintf(S.ref, sizeof S.ref, "main");
    snprintf(S.subdir, sizeof S.subdir, "fs/usr/data/config");
    S.moonraker[0] = 0;
    S.apikey[0] = 0;
    S.ignore[0] = 0;
    S.paths[0] = 0;
    S.readonly[0] = 0;
    snprintf(S.override, sizeof S.override, "my-printer.cfg");
    settings_path(path, sizeof path);
    f = fopen(path, "r");
    if (!f)
        return;
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '='), *v, *e;
        if (!eq || line[0] == '#')
            continue;
        *eq = 0;
        v = eq + 1;
        e = v + strlen(v);
        while (e > v && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' '))
            *--e = 0;
        if (!strcmp(line, "repo") && *v)
            snprintf(S.repo, sizeof S.repo, "%s", v);
        else if (!strcmp(line, "ref") && *v)
            snprintf(S.ref, sizeof S.ref, "%s", v);
        else if (!strcmp(line, "subdir") && *v)
            snprintf(S.subdir, sizeof S.subdir, "%s", v);
        else if (!strcmp(line, "moonraker") && *v)
            snprintf(S.moonraker, sizeof S.moonraker, "%s", v);
        else if (!strcmp(line, "apikey"))
            snprintf(S.apikey, sizeof S.apikey, "%s", v);
        else if (!strcmp(line, "ignore"))
            snprintf(S.ignore, sizeof S.ignore, "%s", v);
        else if (!strcmp(line, "paths"))
            snprintf(S.paths, sizeof S.paths, "%s", v);
        else if (!strcmp(line, "readonly"))
            snprintf(S.readonly, sizeof S.readonly, "%s", v);
        else if (!strcmp(line, "override") && *v && safe_rel(v) && ends_with(v, ".cfg"))
            snprintf(S.override, sizeof S.override, "%s", v);
    }
    fclose(f);
}

static int valid_setting(const char *v)
{
    for (; *v; v++)
        if ((unsigned char)*v < 0x21 || *v == '"' || *v == '\'' || *v == '\\' || *v == '`')
            return 0;
    return 1;
}

/* ---- JSON path extraction (GitHub tree, Moonraker file list) ---------------------- */

/* Calls cb for every "path": "<value>" in json; for GitHub trees, blob_only skips type "tree". */
static void each_path(const char *json, int blob_only, void (*cb)(const char *, void *), void *ctx)
{
    const char *p = json;
    while ((p = strstr(p, "\"path\""))) {
        char val[512];
        size_t n = 0;
        const char *q = p + 6, *end;
        while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r')
            q++;
        if (*q != ':') {
            p += 6;
            continue;
        }
        q++;
        while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r')
            q++;
        if (*q != '"') {
            p = q;
            continue;
        }
        q++;
        while (*q && *q != '"' && n < sizeof val - 1) {
            if (*q == '\\' && q[1]) {
                q++;
                val[n++] = *q == '/' ? '/' : *q;
            } else {
                val[n++] = *q;
            }
            q++;
        }
        val[n] = 0;
        p = q;
        if (blob_only) {
            end = strchr(q, '}');
            if (!end)
                break;
            {
                const char *t = strstr(q, "\"type\"");
                if (!t || t > end || !strstr(t, "\"blob\"") || strstr(t, "\"blob\"") > end)
                    continue;
            }
        }
        cb(val, ctx);
    }
}

typedef struct { char **items; int n, cap; const char *prefix; } list_t;

static void list_push(list_t *l, const char *s)
{
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 64;
        l->items = realloc(l->items, (size_t)l->cap * sizeof *l->items);
    }
    l->items[l->n++] = strdup(s);
}

static void list_free(list_t *l)
{
    int i;
    for (i = 0; i < l->n; i++)
        free(l->items[i]);
    free(l->items);
    l->items = NULL;
    l->n = l->cap = 0;
}

/* api-server/ (printer) and mode-monitor/ (SBC): sections of the plugins, never the same on the two machines */
static int hidden(const char *rel)
{
    return rel[0] == '.' || strstr(rel, "/.") != NULL || !strncmp(rel, "api-server/", 11) || !strncmp(rel, "mode-monitor/", 13);
}

static void repo_cb(const char *path, void *ctx)
{
    list_t *l = ctx;
    size_t pl = strlen(l->prefix);
    const char *rel;
    if (strncmp(path, l->prefix, pl) || path[pl] != '/')
        return;
    rel = path + pl + 1;
    if (!ends_with(rel, ".cfg") || !safe_rel(rel) || hidden(rel) || l->n >= MAX_FILES)
        return;
    list_push(l, rel);
}

/* which: 0 all, 1 only the backups, 2 all but the backups */
static void json_list(buf_t *b, const char *key, list_t *l, int which)
{
    int i, first = 1;
    b_json_str(b, key);
    b_str(b, ":[");
    for (i = 0; i < l->n; i++) {
        int bak = !strncmp(l->items[i], BACKUP_DIR "/", sizeof BACKUP_DIR);
        if ((which == 1 && !bak) || (which == 2 && bak))
            continue;
        if (!first)
            b_str(b, ",");
        first = 0;
        b_json_str(b, l->items[i]);
    }
    b_str(b, "]");
}

static void rm_rf(const char *path)
{
    char *argv[] = { "/bin/rm", "-rf", (char *)path, NULL };
    char out[16];
    run_capture(argv, out, sizeof out, 30);
}

/* ---- the three sides ------------------------------------------------------------------- */

enum { REPO, SOC, SBC, NSIDES };
static const char *SIDE[NSIDES] = { "repo", "soc", "sbc" }, *NAME[NSIDES] = { "Repo", "SoC", "SBC" };

/* what was downloaded at the last check: files, others (backups and what the updater of OpenCreator left), where from */
static struct { int loaded; list_t files, others; char source[700]; } D[NSIDES];

static int is_leftover(const char *p)       /* 1: .conflict, 2: a copy of the user's file */
{
    return ends_with(p, ".conflict") ? 1 : ends_with(p, ".mine") || ends_with(p, ".before-save-fix") ? 2 : 0;
}

static const char *soc_root(void)
{
    const char *t = getenv("OC_CFG_SOC_CONFIG");   /* tests */
    return t && *t ? t : SOC_CONFIG;
}

typedef struct { list_t *files, *others; } split_t;
static void split_cb(const char *path, void *ctx)
{
    split_t *s = ctx;
    int bak = !strncmp(path, BACKUP_DIR "/", sizeof BACKUP_DIR);
    if (!safe_rel(path))
        return;
    if (bak ? ends_with(path, ".bak") : is_leftover(path) && !hidden(path)) {
        if (s->others->n < MAX_OTHERS)
            list_push(s->others, path);
    } else if (!bak && !hidden(path) && ends_with(path, ".cfg") && s->files->n < MAX_FILES)
        list_push(s->files, path);
}

static void walk(const char *rel, int depth, split_t *out)
{
    char path[1024], sub[600];
    struct dirent *e;
    struct stat st;
    DIR *d;
    snprintf(path, sizeof path, "%s/%s", soc_root(), rel);
    if (depth > 8 || !(d = opendir(path)))
        return;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        snprintf(sub, sizeof sub, "%s%s%s", rel, *rel ? "/" : "", e->d_name);
        snprintf(path, sizeof path, "%s/%s", soc_root(), sub);
        if (stat(path, &st) < 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            if (!hidden(sub))
                walk(sub, depth + 1, out);
        } else if (S_ISREG(st.st_mode))
            split_cb(sub, out);
    }
    closedir(d);
}

static int list_side(int side, split_t *out, buf_t *err)
{
    char url[700], *json;
    const char *base;
    struct stat st;
    int code;
    if (side == SOC) {
        if (stat(soc_root(), &st) < 0) {
            b_fmt(err, "no folder %s", soc_root());
            return -1;
        }
        walk("", 0, out);
        return 0;
    }
    base = sbc_moonraker(1);
    if (!*base) {
        b_str(err, "the SBC is not found on the network: set the URL of its Moonraker in Settings");
        return -1;
    }
    url_of(url, sizeof url, base, "/server/files/list?root=config", "");
    code = curl_req(M_GET, url, TMP "/list.json", NULL, 1, 20);
    if (code != 200 || !(json = read_file(TMP "/list.json", NULL))) {
        b_fmt(err, "Moonraker %s: file list failed (HTTP %d%s)", base, code,
              code == 401 ? ", set the API key" : code == 0 ? ", not reachable" : "");
        return -1;
    }
    each_path(json, 0, split_cb, out);
    free(json);
    return 0;
}

/* a file of the SoC that can be written: not a link, and in a folder that is really inside the config folder */
static int soc_path(const char *rel, char *path, size_t sz, buf_t *err)
{
    char dir[1024], real[PATH_MAX], root[PATH_MAX];
    struct stat st;
    size_t n;
    char *s;
    snprintf(path, sz, "%s/%s", soc_root(), rel);
    snprintf(dir, sizeof dir, "%s", path);
    do {                                            /* the closest folder that exists */
        if (!(s = strrchr(dir, '/')))
            break;
        *s = 0;
    } while (stat(dir, &st) < 0);
    if (!realpath(soc_root(), root) || !realpath(dir, real))
        real[0] = root[0] = 0;
    n = strlen(root);
    if (!n || strncmp(real, root, n) || (real[n] && real[n] != '/') || (lstat(path, &st) == 0 && S_ISLNK(st.st_mode))) {
        b_fmt(err, "%s is a link to a file outside the config folder (HTTP 403)", rel);
        return -1;
    }
    return 0;
}

/* a file as it is now, copied to out. HTTP code: 404 = there is none */
static int get_file(int side, const char *rel, const char *out)
{
    char url[1024], *data;
    size_t len;
    int rc;
    if (side == SBC) {
        url_of(url, sizeof url, sbc_moonraker(1), "/server/files/config/", rel);
        return curl_req(M_GET, url, out, NULL, 1, 30);
    }
    snprintf(url, sizeof url, "%s/%s", soc_root(), rel);
    if (access(url, F_OK) < 0)
        return errno == ENOENT || errno == ENOTDIR ? 404 : 502;
    if (!(data = read_file(url, &len)))
        return 502;
    rc = write_file(out, data, len);
    free(data);
    return rc < 0 ? 502 : 200;
}

static int put_soc(const char *rel, const char *data, size_t len, buf_t *err)
{
    char path[1024], tmp[1040], *s;
    struct stat own, st;
    int fd, ok;
    if (soc_path(rel, path, sizeof path, err) < 0 || stat(soc_root(), &own) < 0)
        return -1;
    for (s = path + strlen(soc_root()) + 1; (s = strchr(s, '/')); *s++ = '/') {     /* missing folders, with the owner of the others */
        *s = 0;
        if (mkdir(path, 0755) == 0 && chown(path, own.st_uid, own.st_gid) < 0)
            logmsg("owner of %s: %s", path, strerror(errno));
    }
    snprintf(tmp, sizeof tmp, "%s.new", path);
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    ok = fd >= 0;
    while (ok && len) {
        ssize_t n = write(fd, data, len);
        if (n <= 0)
            ok = 0;
        else {
            data += n;
            len -= (size_t)n;
        }
    }
    if (ok)
        ok = fchown(fd, own.st_uid, own.st_gid) == 0 && fchmod(fd, stat(path, &st) == 0 ? st.st_mode & 0777 : 0644) == 0 && fsync(fd) == 0;
    if (fd >= 0 && close(fd) < 0)
        ok = 0;
    if (!ok || rename(tmp, path) < 0) {
        b_fmt(err, "cannot write %s: %s", rel, strerror(errno));
        unlink(tmp);
        return -1;
    }
    return 0;
}

static int put_sbc(const char *local, const char *rel, buf_t *err)
{
    char url[600], base[300], fpath[1100], fdir[420];
    const char *form[5];
    const char *slash = strrchr(rel, '/');
    int code, f = 0;
    form[f++] = "root=config";
    if (slash) {
        snprintf(fdir, sizeof fdir, "path=%.*s", (int)(slash - rel), rel);
        form[f++] = fdir;
    }
    snprintf(base, sizeof base, "%s", slash ? slash + 1 : rel);
    snprintf(fpath, sizeof fpath, "file=@%s;filename=%s", local, base);
    form[f++] = fpath;
    form[f] = NULL;
    url_of(url, sizeof url, sbc_moonraker(1), "/server/files/upload", "");
    code = curl_req(M_POST, url, TMP "/upload.json", form, 1, 30);
    if (code < 200 || code > 299) {
        b_fmt(err, "upload %s failed (HTTP %d)", rel, code);
        return -1;
    }
    return 0;
}

static int put_file(int side, const char *rel, const char *data, size_t len, buf_t *err)
{
    if (side == SOC)
        return put_soc(rel, data, len, err);
    if (write_file(TMP "/out.tmp", data, len) < 0) {
        b_str(err, "cannot write in /tmp");
        return -1;
    }
    return put_sbc(TMP "/out.tmp", rel, err);
}

static int del_file(int side, const char *rel, buf_t *err)
{
    char path[1024];
    int code;
    if (side == SOC) {
        if (soc_path(rel, path, sizeof path, err) < 0)
            return -1;
        if (unlink(path) < 0) {
            b_fmt(err, "delete %s failed: %s", rel, strerror(errno));
            return -1;
        }
        return 0;
    }
    url_of(path, sizeof path, sbc_moonraker(1), "/server/files/config/", rel);
    code = curl_req(M_DELETE, path, TMP "/delete.json", NULL, 1, 20);
    if (code < 200 || code > 299) {
        b_fmt(err, "delete %s failed (HTTP %d)", rel, code);
        return -1;
    }
    return 0;
}

/* one backup, or all of them (date "") */
static int drop_backups(int side, const char *date, buf_t *err)
{
    char rel[64], path[1024];
    struct stat st;
    int code;
    snprintf(rel, sizeof rel, BACKUP_DIR "%s%s", *date ? "/" : "", date);
    if (side == SOC) {
        if (soc_path(rel, path, sizeof path, err) < 0)
            return -1;
        if (lstat(path, &st) == 0) {
            rm_rf(path);
            if (lstat(path, &st) == 0) {
                b_fmt(err, "cannot delete %s", rel);
                return -1;
            }
        }
        return 0;
    }
    url_of(path, sizeof path, sbc_moonraker(1), "/server/files/directory?force=true&path=config/", rel);
    code = curl_req(M_DELETE, path, TMP "/delete.json", NULL, 1, 30);
    if ((code < 200 || code > 299) && code != 404) {
        b_fmt(err, "delete %s failed (HTTP %d)", rel, code);
        return -1;
    }
    return 0;
}

/* ---- downloads ------------------------------------------------------------------------ */

static int fetch_repo(list_t *files, buf_t *err)
{
    char url[1024], out[700], *json;
    int code, i, bad = 0;
    const char *api = getenv("OC_GITHUB_API");   /* tests */
    files->prefix = S.subdir;
    snprintf(url, sizeof url, "%s/repos/%s/git/trees/%s?recursive=1", api && *api ? api : "https://api.github.com", S.repo, S.ref);
    code = curl_req(M_GET, url, TMP "/tree.json", NULL, 0, 60);
    if (code != 200 || !(json = read_file(TMP "/tree.json", NULL))) {
        b_fmt(err, "GitHub file list failed (HTTP %d, %s@%s)%s", code, S.repo, S.ref,
              code == 403 || code == 429 ? ": too many requests, try again later" : "");
        return -1;
    }
    each_path(json, 1, repo_cb, files);
    free(json);
    if (!files->n) {
        b_fmt(err, "no .cfg under %s in %s@%s", S.subdir, S.repo, S.ref);
        return -1;
    }
    for (i = 0; i < files->n && bad < 5; i++) {
        snprintf(url, sizeof url, "https://raw.githubusercontent.com/%s/%s/%s/%s", S.repo, S.ref, S.subdir, files->items[i]);
        snprintf(out, sizeof out, TMP "/new/%s", files->items[i]);
        code = curl_req(M_GET, url, out, NULL, 0, 60);
        if (code != 200)
            b_fmt(err, "%sdownload %s failed (HTTP %d)", bad++ ? "; " : "", files->items[i], code);
    }
    return bad ? -1 : 0;
}

static int fetch_machine(int side, split_t *new, buf_t *err)
{
    char out[700];
    int code, i, bad = 0;
    if (list_side(side, new, err) < 0)
        return -1;
    for (i = 0; i < new->files->n && bad < 5; i++) {
        snprintf(out, sizeof out, TMP "/new/%s", new->files->items[i]);
        code = get_file(side, new->files->items[i], out);
        if (code != 200)
            b_fmt(err, "%sdownload %s failed (HTTP %d)", bad++ ? "; " : "", new->files->items[i], code);
    }
    return bad ? -1 : 0;
}

static void forget(int side)
{
    char dir[64];
    snprintf(dir, sizeof dir, TMP "/%s", SIDE[side]);
    rm_rf(dir);
    list_free(&D[side].files);
    list_free(&D[side].others);
    D[side].loaded = 0;
}

static void fetch_side(int side, buf_t *err)
{
    list_t files = { 0 }, others = { 0 };
    split_t new = { &files, &others };
    buf_t why = { 0 };
    char dir[64];
    forget(side);
    rm_rf(TMP "/new");
    mkdir_p(TMP "/new");
    if ((side == REPO ? fetch_repo(&files, &why) : fetch_machine(side, &new, &why)) < 0) {
        b_fmt(err, "%s%s: %s", err->n ? "; " : "", NAME[side], why.s ? why.s : "failed");
        list_free(&files);
        list_free(&others);
        rm_rf(TMP "/new");
    } else {
        snprintf(dir, sizeof dir, TMP "/%s", SIDE[side]);
        rename(TMP "/new", dir);
        D[side].files = files;
        D[side].others = others;
        D[side].loaded = 1;
        if (side == REPO)
            snprintf(D[side].source, sizeof D[side].source, "%s@%s/%s", S.repo, S.ref, S.subdir);
        else
            snprintf(D[side].source, sizeof D[side].source, "%s", side == SOC ? "folder of this printer" : sbc_moonraker(0));
        logmsg("%s: %d files from %s", NAME[side], files.n, D[side].source);
    }
    free(why.s);
}

static void now_ts(char *ts, size_t sz)
{
    time_t now = time(NULL);
    strftime(ts, sz, "%Y%m%d-%H%M%S", localtime(&now));
}

static void list_add_unique(list_t *l, const char *s)
{
    int i;
    for (i = 0; i < l->n; i++)
        if (!strcmp(l->items[i], s))
            return;
    list_push(l, s);
}

static void list_remove(list_t *l, const char *s)
{
    int i;
    for (i = 0; i < l->n; i++)
        if (!strcmp(l->items[i], s)) {
            free(l->items[i]);
            l->items[i] = l->items[--l->n];
            return;
        }
}

/* ---- HTTP ---------------------------------------------------------------------------- */

typedef struct {
    char method[8], path[1024], query[1024];
    char *body;
    size_t body_len;
    int foreign;        /* asked by the page of another site */
} req_t;

static void send_all(int fd, const char *d, size_t n)
{
    while (n) {
        ssize_t w = send(fd, d, n, MSG_NOSIGNAL);
        if (w <= 0)
            return;
        d += w;
        n -= (size_t)w;
    }
}

static void respond(int fd, int code, const char *ctype, const char *body, size_t len)
{
    char hdr[512];
    const char *msg = code == 200 ? "OK" : code == 400 ? "Bad Request" : code == 404 ? "Not Found" :
                      code == 403 ? "Forbidden" : code == 409 ? "Conflict" : code == 413 ? "Too Large" : "Error";
    int n = snprintf(hdr, sizeof hdr,
                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                     code, msg, ctype, len);
    send_all(fd, hdr, (size_t)n);
    send_all(fd, body, len);
}

static void respond_json(int fd, int code, buf_t *b)
{
    respond(fd, code, "application/json", b->s ? b->s : "{}", b->s ? b->n : 2);
}

static void respond_err(int fd, int code, const char *msg)
{
    buf_t b = { 0 };
    b_str(&b, "{\"ok\":false,\"error\":");
    b_json_str(&b, msg);
    b_str(&b, "}");
    respond_json(fd, code, &b);
    free(b.s);
}

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static int query_get(const char *q, const char *key, char *out, size_t sz)
{
    size_t kl = strlen(key), n = 0;
    const char *p = q;
    while (p && *p) {
        if (!strncmp(p, key, kl) && p[kl] == '=') {
            p += kl + 1;
            while (*p && *p != '&' && n < sz - 1) {
                if (*p == '%' && hexval(p[1]) >= 0 && hexval(p[2]) >= 0) {
                    out[n++] = (char)(hexval(p[1]) * 16 + hexval(p[2]));
                    p += 3;
                } else {
                    out[n++] = *p == '+' ? ' ' : *p;
                    p++;
                }
            }
            out[n] = 0;
            return 1;
        }
        p = strchr(p, '&');
        if (p)
            p++;
    }
    out[0] = 0;
    return 0;
}

static int read_request(int fd, req_t *r)
{
    char hdr[MAX_HEADER + 1], *end, *line, *cl, *q;
    size_t got = 0, clen = 0, have;
    memset(r, 0, sizeof *r);
    for (;;) {
        ssize_t n;
        if (got >= MAX_HEADER)
            return -1;
        n = recv(fd, hdr + got, MAX_HEADER - got, 0);
        if (n <= 0)
            return -1;
        got += (size_t)n;
        hdr[got] = 0;
        if ((end = strstr(hdr, "\r\n\r\n")))
            break;
    }
    *end = 0;
    line = hdr;
    {
        char *o = strcasestr(hdr, "\r\nOrigin:"), *h = strcasestr(hdr, "\r\nHost:");
        if (o) {
            char org[300] = "", host[300] = "", *u;
            sscanf(o + 9, " %299s", org);
            if (h)
                sscanf(h + 7, " %299s", host);
            u = strstr(org, "://");
            r->foreign = !u || strcasecmp(u + 3, host);
        }
    }
    if (sscanf(line, "%7s %1023s", r->method, r->query) != 2)
        return -1;
    q = strchr(r->query, '?');
    if (q) {
        *q = 0;
        snprintf(r->path, sizeof r->path, "%s", r->query);
        memmove(r->query, q + 1, strlen(q + 1) + 1);
    } else {
        snprintf(r->path, sizeof r->path, "%s", r->query);
        r->query[0] = 0;
    }
    for (cl = hdr; (cl = strchr(cl, '\n'));) {
        cl++;
        if (!strncasecmp(cl, "Content-Length:", 15)) {
            clen = (size_t)strtoul(cl + 15, NULL, 10);
            break;
        }
    }
    if (clen > MAX_BODY)
        return -2;
    r->body = malloc(clen + 1);
    if (!r->body)
        return -1;
    have = got - (size_t)(end + 4 - hdr);
    if (have > clen)
        have = clen;
    memcpy(r->body, end + 4, have);
    while (have < clen) {
        ssize_t n = recv(fd, r->body + have, clen - have, 0);
        if (n <= 0)
            return -1;
        have += (size_t)n;
    }
    r->body[clen] = 0;
    r->body_len = clen;
    return 0;
}

/* ---- handlers ------------------------------------------------------------------------ */

/* side of the query: -1 if missing, or if it is the repo and it would be written */
static int side_of(const char *query, const char *key, int write)
{
    char v[8];
    int i;
    query_get(query, key, v, sizeof v);
    for (i = write ? SOC : REPO; i < NSIDES; i++)
        if (!strcmp(v, SIDE[i]))
            return i;
    return -1;
}

static void h_lists(int fd, req_t *r, int fetch)
{
    int side[2], i;
    char cached[4];
    buf_t b = { 0 }, err = { 0 };
    side[0] = side_of(r->query, "left", 0);
    side[1] = side_of(r->query, "right", 1);
    if (side[0] < 0 || side[1] < 0) {
        respond_err(fd, 400, "bad side");
        return;
    }
    query_get(r->query, "cached", cached, sizeof cached);
    if (fetch && !g_curl)
        b_str(&err, "curl not found (opkg install curl)");
    else if (fetch) {
        mkdir_p(TMP);
        for (i = 0; i < 2; i++)
            if (strcmp(cached, "1") || !D[side[i]].loaded)
                fetch_side(side[i], &err);
    }
    b_fmt(&b, "{\"ok\":%s,\"error\":", err.n ? "false" : "true");
    b_json_str(&b, err.s ? err.s : "");
    b_fmt(&b, ",\"mode\":\"%s\"", is_tunneled() ? "tunneled" : "soc");
    for (i = 0; i < 2; i++) {
        b_fmt(&b, ",\"source_%s\":", i ? "right" : "left");
        b_json_str(&b, D[side[i]].loaded ? D[side[i]].source : "-");
        b_str(&b, ",");
        json_list(&b, i ? "right" : "left", &D[side[i]].files, 0);
    }
    b_str(&b, ",");
    json_list(&b, "backups", &D[side[1]].others, 1);
    b_str(&b, ",");
    json_list(&b, "leftovers", &D[side[1]].others, 2);
    b_str(&b, "}");
    respond_json(fd, 200, &b);
    free(b.s);
    free(err.s);
}

static void h_file(int fd, req_t *r)
{
    char rel[400], path[600], *data;
    size_t len;
    int side = side_of(r->query, "side", 0);
    query_get(r->query, "path", rel, sizeof rel);
    if (side < 0 || !safe_rel(rel)) {
        respond_err(fd, 400, "bad side or path");
        return;
    }
    snprintf(path, sizeof path, TMP "/%s/%s", SIDE[side], rel);
    data = D[side].loaded ? read_file(path, &len) : NULL;
    if (!data) {
        respond_err(fd, 404, "not downloaded: run Check diff");
        return;
    }
    respond(fd, 200, "text/plain; charset=utf-8", data, len);
    free(data);
}

/* a file as it is now (backups, conflicts) */
static void h_get(int fd, req_t *r)
{
    char rel[400], *data;
    size_t len;
    int side = side_of(r->query, "side", 1), code;
    query_get(r->query, "path", rel, sizeof rel);
    if (side < 0 || !safe_rel(rel)) {
        respond_err(fd, 400, "bad side or path");
        return;
    }
    code = get_file(side, rel, TMP "/get.tmp");
    data = code == 200 ? read_file(TMP "/get.tmp", &len) : NULL;
    if (!data) {
        respond_err(fd, code == 404 ? 404 : 502, code == 404 ? "it is no longer there" : "download failed");
        return;
    }
    respond(fd, 200, "text/plain; charset=utf-8", data, len);
    free(data);
}

static int printer_state(char *state, size_t sz);

/* save (body = new content) and delete: only .cfg, with a backup of the file as it is now */
static void h_write(int fd, req_t *r, int delete)
{
    char rel[400], local[700], ts[32], bak[600] = "", state[64], *now = NULL, *known;
    size_t nlen = 0, klen = 0;
    buf_t err = { 0 }, b = { 0 };
    int side = side_of(r->query, "side", 1), code;
    query_get(r->query, "path", rel, sizeof rel);
    if (side < 0 || !safe_rel(rel) || !ends_with(rel, ".cfg") || !strncmp(rel, BACKUP_DIR "/", sizeof BACKUP_DIR)) {
        respond_err(fd, 400, "bad side or path");
        return;
    }
    if (!D[side].loaded) {
        respond_err(fd, 409, "run Check diff first");
        return;
    }
    if (side == (is_tunneled() ? SBC : SOC)) {
        printer_state(state, sizeof state);
        if (!strcmp(state, "printing") || !strcmp(state, "paused")) {
            respond_err(fd, 409, "the printer is printing: the config that Klipper is using is not changed now");
            return;
        }
    }
    code = get_file(side, rel, TMP "/now.tmp");
    if (code == 200)
        now = read_file(TMP "/now.tmp", &nlen);
    if (code != 404 && !now) {
        b_fmt(&err, "cannot read %s for its backup (HTTP %d): nothing was changed", rel, code);
        respond_err(fd, 502, err.s);
        free(err.s);
        return;
    }
    snprintf(local, sizeof local, TMP "/%s/%s", SIDE[side], rel);
    known = read_file(local, &klen);
    if (!now != !known || (now && (nlen != klen || memcmp(now, known, nlen)))) {
        b_fmt(&err, "%s has changed on the %s since the last check (SAVE_CONFIG?): nothing was written, run Check diff again", rel, NAME[side]);
        code = 409;
        goto fail;
    }
    code = 502;
    if (now) {
        now_ts(ts, sizeof ts);
        snprintf(bak, sizeof bak, BACKUP_DIR "/%s/%s.bak", ts, rel);
        if (put_file(side, bak, now, nlen, &err) < 0)
            goto fail;
        list_add_unique(&D[side].others, bak);
    }
    if ((delete ? del_file(side, rel, &err) : put_file(side, rel, r->body, r->body_len, &err)) < 0) {
        if (err.s && strstr(err.s, "HTTP 403"))
            code = 403;
        goto fail;
    }
    if (delete) {
        unlink(local);
        list_remove(&D[side].files, rel);
    } else {
        write_file(local, r->body, r->body_len);
        list_add_unique(&D[side].files, rel);
    }
    logmsg("%s %s on the %s%s%s", delete ? "deleted" : "saved", rel, NAME[side], bak[0] ? ", backup " : "", bak);
    b_str(&b, "{\"ok\":true,\"backup\":");
    b_json_str(&b, bak);
    b_str(&b, "}");
    respond_json(fd, 200, &b);
    free(b.s);
    goto end;
fail:
    respond_err(fd, code, err.s ? err.s : "failed");
end:
    free(err.s);
    free(now);
    free(known);
}

/* deletes for good: the backups (all, or those of a date), or what the updater of OpenCreator left (conflict / mine) */
static void h_clean(int fd, req_t *r)
{
    char what[16], date[32];
    list_t files = { 0 }, others = { 0 };
    split_t now = { &files, &others };
    buf_t err = { 0 }, b = { 0 };
    int side = side_of(r->query, "side", 1), kind, i, rc = 0;
    query_get(r->query, "what", what, sizeof what);
    query_get(r->query, "date", date, sizeof date);
    kind = !strcmp(what, "backups") ? 0 : !strcmp(what, "conflict") ? 1 : !strcmp(what, "mine") ? 2 : -1;
    if (side < 0 || kind < 0 || (date[0] && (strlen(date) != 15 || strspn(date, "0123456789") != 8 || date[8] != '-' ||
                                             strspn(date + 9, "0123456789") != 6))) {
        respond_err(fd, 400, "side: soc or sbc. what: backups, conflict or mine. date: of a backup");
        return;
    }
    if (kind == 0)
        rc = drop_backups(side, date, &err);
    else {
        rc = list_side(side, &now, &err);
        for (i = 0; !rc && i < others.n; i++)
            if (strncmp(others.items[i], BACKUP_DIR "/", sizeof BACKUP_DIR) && is_leftover(others.items[i]) == kind)
                rc = del_file(side, others.items[i], &err);
        list_free(&files);
        list_free(&others);
    }
    if (!rc)
        rc = list_side(side, &now, &err);
    if (rc)
        respond_err(fd, 502, err.s ? err.s : "failed");
    else {
        logmsg("cleaned on the %s: %s %s", NAME[side], what, date);
        b_str(&b, "{\"ok\":true,");
        json_list(&b, "backups", &others, 1);
        b_str(&b, ",");
        json_list(&b, "leftovers", &others, 2);
        b_str(&b, "}");
        respond_json(fd, 200, &b);
        free(b.s);
        list_free(&D[side].others);
        D[side].others = others;
        memset(&others, 0, sizeof others);
    }
    list_free(&files);
    list_free(&others);
    free(err.s);
}

static int printer_state(char *state, size_t sz)
{
    char url[600], *json, *p;
    int code;
    snprintf(state, sz, "unknown");
    moonraker_url(url, sizeof url, "/printer/objects/query?print_stats=state");
    code = curl_req(M_GET, url, TMP "/state.json", NULL, 1, 10);
    if (code != 200)
        return code;
    json = read_file(TMP "/state.json", NULL);
    if (json && (p = strstr(json, "\"state\""))) {
        p = strchr(p + 7, '"');
        if (p) {
            size_t n = strcspn(p + 1, "\"");
            snprintf(state, sz, "%.*s", (int)(n < sz ? n : sz - 1), p + 1);
        }
    }
    free(json);
    return code;
}

static void h_state(int fd)
{
    char state[64];
    buf_t b = { 0 };
    int code = printer_state(state, sizeof state);
    b_fmt(&b, "{\"ok\":%s,\"state\":", code == 200 ? "true" : "false");
    b_json_str(&b, state);
    b_str(&b, "}");
    respond_json(fd, 200, &b);
    free(b.s);
}

static void h_restart(int fd, req_t *r)
{
    char state[64], force[4], url[600];
    int code;
    query_get(r->query, "force", force, sizeof force);
    printer_state(state, sizeof state);
    if ((!strcmp(state, "printing") || !strcmp(state, "paused")) && strcmp(force, "1")) {
        respond_err(fd, 409, "the printer is printing: Klipper not restarted");
        return;
    }
    moonraker_url(url, sizeof url, "/printer/restart");
    code = curl_req(M_POST, url, TMP "/restart.json", NULL, 1, 20);
    if (code != 200) {
        respond_err(fd, 502, "restart failed");
        return;
    }
    logmsg("Klipper restart requested");
    respond(fd, 200, "application/json", "{\"ok\":true}", 11);
}

/* Klipper state after a restart: /server/info (klippy_state) and /printer/info (state_message) */
static void h_mr(int fd, req_t *r)
{
    char what[32], url[600], *data;
    size_t len;
    int code;
    query_get(r->query, "what", what, sizeof what);
    if (!strcmp(what, "server_info"))
        moonraker_url(url, sizeof url, "/server/info");
    else if (!strcmp(what, "printer_info"))
        moonraker_url(url, sizeof url, "/printer/info");
    else {
        respond_err(fd, 400, "what: server_info or printer_info");
        return;
    }
    code = curl_req(M_GET, url, TMP "/mr.json", NULL, 1, 10);
    data = code ? read_file(TMP "/mr.json", &len) : NULL;
    if (!data) {
        respond_err(fd, 502, "Moonraker not reachable");
        return;
    }
    respond(fd, code == 200 ? 200 : 502, "application/json", data, len);
    free(data);
}

static void h_rules(int fd)
{
    char path[600], *data;
    size_t len;
    snprintf(path, sizeof path, "%s/rules.json", g_data);
    data = read_file(path, &len);
    if (!data) {
        snprintf(path, sizeof path, "%s/rules.json", g_dir);
        data = read_file(path, &len);
    }
    if (!data) {
        respond_err(fd, 404, "rules.json missing");
        return;
    }
    respond(fd, 200, "application/json", data, len);
    free(data);
}

static void h_settings(int fd, req_t *r)
{
    buf_t b = { 0 };
    if (!strcmp(r->method, "POST")) {
        static char v[9][4096];
        char path[600];
        const char *keys[9] = { "repo", "ref", "subdir", "moonraker", "apikey", "ignore", "override", "paths", "readonly" };
        int i;
        for (i = 0; i < 9; i++) {
            query_get(r->body, keys[i], v[i], sizeof v[i]);
            if (!valid_setting(v[i])) {
                respond_err(fd, 400, "invalid characters in settings");
                return;
            }
        }
        if (!S.moonraker[0] && !strcmp(v[3], sbc_moonraker(0)))   /* what was found is not pinned in the file: it can change */
            v[3][0] = 0;
        if (v[6][0] && (!safe_rel(v[6]) || !ends_with(v[6], ".cfg"))) {
            respond_err(fd, 400, "override file: a .cfg name like my-printer.cfg");
            return;
        }
        if (!strcmp(v[4], "********"))   /* unchanged */
            snprintf(v[4], sizeof v[4], "%s", S.apikey);
        for (i = 0; i < 9; i++) {
            b_str(&b, keys[i]);
            b_str(&b, "=");
            b_str(&b, v[i]);
            b_str(&b, "\n");
        }
        settings_path(path, sizeof path);
        mkdir_p(g_data);
        if (write_file(path, b.s, b.n) < 0) {
            free(b.s);
            respond_err(fd, 500, "cannot save settings");
            return;
        }
        free(b.s);
        b.s = NULL;
        b.n = b.cap = 0;
        load_settings();
        logmsg("settings saved");
    }
    b_str(&b, "{\"ok\":true,\"repo\":");
    b_json_str(&b, S.repo);
    b_str(&b, ",\"ref\":");
    b_json_str(&b, S.ref);
    b_str(&b, ",\"subdir\":");
    b_json_str(&b, S.subdir);
    b_str(&b, ",\"moonraker\":");
    b_json_str(&b, sbc_moonraker(0));
    b_str(&b, ",\"apikey\":");
    b_json_str(&b, S.apikey[0] ? "********" : "");
    b_str(&b, ",\"ignore\":");
    b_json_str(&b, S.ignore);
    b_str(&b, ",\"override\":");
    b_json_str(&b, S.override);
    b_str(&b, ",\"paths\":");
    b_json_str(&b, S.paths);
    b_str(&b, ",\"readonly\":");
    b_json_str(&b, S.readonly);
    b_fmt(&b, ",\"mode\":\"%s\",\"target\":", is_tunneled() ? "tunneled" : "soc");
    b_json_str(&b, target_moonraker());
    b_fmt(&b, ",\"started\":%ld,\"version\":\"%s\",\"curl\":", g_started, VERSION);
    b_json_str(&b, g_curl ? g_curl : "");
    b_str(&b, "}");
    respond_json(fd, 200, &b);
    free(b.s);
}

static void h_index(int fd)
{
    char path[600], *data;
    size_t len;
    snprintf(path, sizeof path, "%s/web/index.html", g_dir);
    data = read_file(path, &len);
    if (!data) {
        respond(fd, 404, "text/plain", "web/index.html missing", 22);
        return;
    }
    respond(fd, 200, "text/html; charset=utf-8", data, len);
    free(data);
}

static void handle(int fd)
{
    req_t r;
    int rc = read_request(fd, &r);
    int post;
    if (rc == -2) {
        respond_err(fd, 413, "request too large");
        return;
    }
    if (rc < 0) {
        free(r.body);
        return;
    }
    post = !strcmp(r.method, "POST");
    if (post && r.foreign)
        respond_err(fd, 403, "request from another site refused");
    else if (!strcmp(r.path, "/") || !strcmp(r.path, "/index.html"))
        h_index(fd);
    else if (!strcmp(r.path, "/api/list"))
        h_lists(fd, &r, 0);
    else if (!strcmp(r.path, "/api/fetch") && post)
        h_lists(fd, &r, 1);
    else if (!strcmp(r.path, "/api/file"))
        h_file(fd, &r);
    else if (!strcmp(r.path, "/api/get"))
        h_get(fd, &r);
    else if (!strcmp(r.path, "/api/save") && post)
        h_write(fd, &r, 0);
    else if (!strcmp(r.path, "/api/delete") && post)
        h_write(fd, &r, 1);
    else if (!strcmp(r.path, "/api/clean") && post)
        h_clean(fd, &r);
    else if (!strcmp(r.path, "/api/state"))
        h_state(fd);
    else if (!strcmp(r.path, "/api/restart") && post)
        h_restart(fd, &r);
    else if (!strcmp(r.path, "/api/mr"))
        h_mr(fd, &r);
    else if (!strcmp(r.path, "/api/rules"))
        h_rules(fd);
    else if (!strcmp(r.path, "/api/settings"))
        h_settings(fd, &r);
    else
        respond_err(fd, 404, "not found");
    free(r.body);
}

static volatile sig_atomic_t g_stop;
static void on_signal(int s) { (void)s; g_stop = 1; }

int main(int argc, char **argv)
{
    g_started = (long)time(NULL) ^ (long)getpid();
    struct sockaddr_in addr;
    struct sigaction sa;
    const char *env;
    int srv, one = 1, i;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--port") && i + 1 < argc)
            g_port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--dir") && i + 1 < argc)
            snprintf(g_dir, sizeof g_dir, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--version")) {
            puts(VERSION);
            return 0;
        }
    }
    if ((env = getenv("OC_PLUGIN_DIR")) && *env && !strcmp(g_dir, "."))
        snprintf(g_dir, sizeof g_dir, "%s", env);
    env = getenv("OC_PLUGIN_DATA");
    snprintf(g_data, sizeof g_data, "%s", env && *env ? env : g_dir);
    for (i = 0; CURL_CANDIDATES[i]; i++)
        if (access(CURL_CANDIDATES[i], X_OK) == 0) {
            g_curl = CURL_CANDIDATES[i];
            break;
        }
    load_settings();
    rm_rf(TMP);         /* the copies of another version or of another run */
    mkdir_p(TMP);

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) {
        perror("socket");
        return 1;
    }
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)g_port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(srv, (struct sockaddr *)&addr, sizeof addr) < 0 || listen(srv, 8) < 0) {
        logmsg("ERROR: cannot listen on port %d: %s", g_port, strerror(errno));
        return 1;
    }
    logmsg("oc-cfg-sync %s on port %d, curl %s, moonraker %s", VERSION, g_port, g_curl ? g_curl : "MISSING",
           sbc_moonraker(0));
    while (!g_stop) {
        struct timeval tv = { 15, 0 };
        int c = accept(srv, NULL, NULL);
        if (c < 0) {
            if (errno == EINTR)
                continue;
            usleep(100000);
            continue;
        }
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        handle(c);
        close(c);
    }
    close(srv);
    logmsg("stopped");
    return 0;
}
