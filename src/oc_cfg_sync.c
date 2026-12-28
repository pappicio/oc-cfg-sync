/*
 * oc-cfg-sync: compare/align the SBC's Klipper config with the SoC config from GitHub.
 *
 * Small native daemon for the Creator 5 (oc-plugin startup item). It only moves files:
 *   - downloads <repo>/<subdir>/ *.cfg from GitHub into /tmp/oc-cfg-sync/soc   (via /opt/bin/curl)
 *   - downloads the SBC's config/ *.cfg through Moonraker into /tmp/oc-cfg-sync/sbc
 *   - uploads / deletes SBC files through Moonraker, backing them up first
 *     (config/oc-cfg-sync-backup/<date>/<file>.bak on the SBC)
 * Parsing, rules, section compare and merge run in the browser (web/index.html).
 *
 *   oc-cfg-sync [--port N] [--dir PLUGIN_DIR]
 *
 * Settings: $OC_PLUGIN_DATA/settings.conf (key=value): repo, ref, subdir, moonraker, apikey.
 * Moonraker defaults to $OC_MOONRAKER_URL (the SBC's Moonraker on a tunneled printer).
 *
 * Target: decided at every check by the tunnel marker, like oc-plugin does (tunneled.sh executable =
 * tunneled). Tunneled: the SBC's config, through its Moonraker (setting "moonraker"). SoC: the Creator's own
 * config, through its local Moonraker (127.0.0.1:7125); the page then compares 1:1, without tunnel rules.
 *
 * This file may be distributed under the terms of the GNU GPLv3 license.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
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

#define VERSION     "1.5.1"
#define TUNNEL_MARK "/usr/data/opencreator/tunneled/tunneled.sh"
#define SOC_MOON    "http://127.0.0.1:7125"
#define TMP         "/tmp/oc-cfg-sync"
#define BACKUP_DIR  "oc-cfg-sync-backup"
#define MAX_HEADER  16384
#define MAX_BODY    (4 * 1024 * 1024)
#define MAX_FILES   512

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

/* the Moonraker whose config is compared: the SBC's when tunneled, the Creator's own in SoC mode */
static const char *target_moonraker(void)
{
    const char *soc = getenv("OC_CFG_SOC_MOONRAKER");   /* tests */
    if (is_tunneled()) return S.moonraker;
    return soc && *soc ? soc : SOC_MOON;
}

static void moonraker_url(char *out, size_t sz, const char *path)
{
    size_t n;
    snprintf(out, sz, "%s", target_moonraker());
    n = strlen(out);
    while (n && out[n - 1] == '/')
        out[--n] = 0;
    snprintf(out + n, sz - n, "%s", path);
}

/* ---- settings ----------------------------------------------------------------------- */

static void settings_path(char *out, size_t sz) { snprintf(out, sz, "%s/settings.conf", g_data); }

static void load_settings(void)
{
    char path[600], line[4400];
    const char *env = getenv("OC_MOONRAKER_URL");
    FILE *f;
    snprintf(S.repo, sizeof S.repo, "FlashForge-C5-Modding-Group/opencreator-fs");
    snprintf(S.ref, sizeof S.ref, "main");
    snprintf(S.subdir, sizeof S.subdir, "fs/usr/data/config");
    snprintf(S.moonraker, sizeof S.moonraker, "%s", env && *env ? env : "http://127.0.0.1:7125");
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

typedef struct { char *items[MAX_FILES]; int n; const char *prefix; int backups; } list_t;

static void list_free(list_t *l)
{
    int i;
    for (i = 0; i < l->n; i++)
        free(l->items[i]);
    l->n = 0;
}

/* api-server/ (printer) and mode-monitor/ (SBC): sections of the plugins, never the same on the two machines */
static int hidden(const char *rel)
{
    return rel[0] == '.' || strstr(rel, "/.") != NULL || !strncmp(rel, "api-server/", 11) || !strncmp(rel, "mode-monitor/", 13);
}

static void soc_cb(const char *path, void *ctx)
{
    list_t *l = ctx;
    size_t pl = strlen(l->prefix);
    const char *rel;
    if (strncmp(path, l->prefix, pl) || path[pl] != '/')
        return;
    rel = path + pl + 1;
    if (!ends_with(rel, ".cfg") || !safe_rel(rel) || hidden(rel) || l->n >= MAX_FILES)
        return;
    l->items[l->n++] = strdup(rel);
}

static void sbc_cb(const char *path, void *ctx)
{
    list_t *l = ctx;
    int is_backup = strncmp(path, BACKUP_DIR "/", sizeof BACKUP_DIR) == 0;
    if (!safe_rel(path) || l->n >= MAX_FILES)
        return;
    if (!l->backups && hidden(path))
        return;
    if (l->backups ? (!is_backup || !ends_with(path, ".bak")) : (is_backup || !ends_with(path, ".cfg")))
        return;
    l->items[l->n++] = strdup(path);
}

static void save_list(const char *name, list_t *l)
{
    char path[256];
    buf_t b = { 0 };
    int i;
    snprintf(path, sizeof path, TMP "/%s", name);
    for (i = 0; i < l->n; i++) {
        b_str(&b, l->items[i]);
        b_str(&b, "\n");
    }
    write_file(path, b.s ? b.s : "", b.n);
    free(b.s);
}

static void load_list(const char *name, list_t *l)
{
    char path[256], *data, *line, *save = NULL;
    snprintf(path, sizeof path, TMP "/%s", name);
    l->n = 0;
    data = read_file(path, NULL);
    if (!data)
        return;
    for (line = strtok_r(data, "\n", &save); line && l->n < MAX_FILES; line = strtok_r(NULL, "\n", &save))
        if (*line)
            l->items[l->n++] = strdup(line);
    free(data);
}

static void json_list(buf_t *b, const char *key, list_t *l)
{
    int i;
    b_json_str(b, key);
    b_str(b, ":[");
    for (i = 0; i < l->n; i++) {
        if (i)
            b_str(b, ",");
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

/* ---- fetching ----------------------------------------------------------------------- */

static void fetch_soc(buf_t *err, list_t *soc)
{
    char url[700], out[700], *json;
    int code, i, ok = 0;
    list_t found = { .prefix = S.subdir };
    const char *api = getenv("OC_GITHUB_API");   /* test override only */
    snprintf(url, sizeof url, "%s/repos/%s/git/trees/%s?recursive=1", api && *api ? api : "https://api.github.com",
             S.repo, S.ref);
    code = curl_req(M_GET, url, TMP "/tree.json", NULL, 0, 60);
    if (code != 200) {
        b_fmt(err, "GitHub file list failed (HTTP %d, %s@%s)", code, S.repo, S.ref);
        return;
    }
    json = read_file(TMP "/tree.json", NULL);
    if (!json) {
        b_str(err, "cannot read GitHub file list");
        return;
    }
    each_path(json, 1, soc_cb, &found);
    free(json);
    if (!found.n) {
        b_fmt(err, "no .cfg under %s in %s@%s", S.subdir, S.repo, S.ref);
        return;
    }
    rm_rf(TMP "/soc.new");
    for (i = 0; i < found.n; i++) {
        snprintf(url, sizeof url, "https://raw.githubusercontent.com/%s/%s/%s/%s", S.repo, S.ref, S.subdir,
                 found.items[i]);
        snprintf(out, sizeof out, TMP "/soc.new/%s", found.items[i]);
        code = curl_req(M_GET, url, out, NULL, 0, 60);
        if (code != 200) {
            b_fmt(err, "%sdownload %s failed (HTTP %d)", err->n ? "; " : "", found.items[i], code);
            continue;
        }
        ok++;
    }
    if (ok == found.n) {
        rm_rf(TMP "/soc");
        rename(TMP "/soc.new", TMP "/soc");
        list_free(soc);
        *soc = found;
        soc->prefix = NULL;
        save_list("soc.txt", soc);
        logmsg("SoC: %d files from %s@%s", ok, S.repo, S.ref);
    } else {
        rm_rf(TMP "/soc.new");
        list_free(&found);
    }
}

static void fetch_sbc(buf_t *err, list_t *sbc, list_t *backups)
{
    char url[700], out[700], *json;
    int code, i, ok = 0;
    list_t found = { 0 }, bak = { .backups = 1 };
    moonraker_url(url, sizeof url, "/server/files/list?root=config");
    code = curl_req(M_GET, url, TMP "/sbclist.json", NULL, 1, 20);
    if (code != 200) {
        b_fmt(err, "%sMoonraker %s: file list failed (HTTP %d%s)", err->n ? "; " : "", target_moonraker(), code,
              code == 401 ? ", set the API key" : code == 0 ? ", not reachable" : "");
        return;
    }
    json = read_file(TMP "/sbclist.json", NULL);
    if (!json)
        return;
    each_path(json, 0, sbc_cb, &found);
    each_path(json, 0, sbc_cb, &bak);
    free(json);
    rm_rf(TMP "/sbc.new");
    for (i = 0; i < found.n; i++) {
        moonraker_url(url, sizeof url, "/server/files/config/");
        strncat(url, found.items[i], sizeof url - strlen(url) - 1);
        snprintf(out, sizeof out, TMP "/sbc.new/%s", found.items[i]);
        code = curl_req(M_GET, url, out, NULL, 1, 30);
        if (code != 200) {
            b_fmt(err, "%sSBC download %s failed (HTTP %d)", err->n ? "; " : "", found.items[i], code);
            continue;
        }
        ok++;
    }
    if (ok == found.n) {
        rm_rf(TMP "/sbc");
        rename(TMP "/sbc.new", TMP "/sbc");
        list_free(sbc);
        *sbc = found;
        save_list("sbc.txt", sbc);
        list_free(backups);
        *backups = bak;
        save_list("backups.txt", backups);
        logmsg("%s: %d files from %s", is_tunneled() ? "SBC" : "Creator", ok, target_moonraker());
    } else {
        rm_rf(TMP "/sbc.new");
        list_free(&found);
        list_free(&bak);
    }
}

/* ---- SBC writes -------------------------------------------------------------------- */

static int upload(const char *local, const char *rel, buf_t *err)
{
    char url[600], dir[400], base[300], fpath[700], fdir[420];
    const char *form[5];
    const char *slash = strrchr(rel, '/');
    int code, f = 0;
    if (slash) {
        snprintf(dir, sizeof dir, "%.*s", (int)(slash - rel), rel);
        snprintf(base, sizeof base, "%s", slash + 1);
    } else {
        dir[0] = 0;
        snprintf(base, sizeof base, "%s", rel);
    }
    form[f++] = "root=config";
    if (dir[0]) {
        snprintf(fdir, sizeof fdir, "path=%s", dir);
        form[f++] = fdir;
    }
    snprintf(fpath, sizeof fpath, "file=@%s;filename=%s", local, base);
    form[f++] = fpath;
    form[f] = NULL;
    moonraker_url(url, sizeof url, "/server/files/upload");
    code = curl_req(M_POST, url, TMP "/upload.json", form, 1, 30);
    if (code < 200 || code > 299) {
        b_fmt(err, "upload %s failed (HTTP %d)", rel, code);
        return -1;
    }
    return 0;
}

/* Backs up the SBC copy of rel (the one downloaded at the last check) as BACKUP_DIR/<ts>/rel.bak */
static int backup(const char *rel, const char *ts, buf_t *err, char *bak_rel, size_t bsz)
{
    char local[700];
    struct stat st;
    snprintf(local, sizeof local, TMP "/sbc/%s", rel);
    if (stat(local, &st) < 0) {
        bak_rel[0] = 0;
        return 0; /* new file: nothing to back up */
    }
    snprintf(bak_rel, bsz, BACKUP_DIR "/%s/%s.bak", ts, rel);
    return upload(local, bak_rel, err);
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
    if (l->n < MAX_FILES)
        l->items[l->n++] = strdup(s);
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
                      code == 409 ? "Conflict" : code == 413 ? "Too Large" : "Error";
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

static list_t L_soc, L_sbc, L_bak;

static void reply_lists(int fd, buf_t *err)
{
    buf_t b = { 0 };
    b_fmt(&b, "{\"ok\":%s,\"error\":", err && err->n ? "false" : "true");
    b_json_str(&b, err && err->s ? err->s : "");
    b_str(&b, ",\"source\":");
    {
        char src[600];
        snprintf(src, sizeof src, "%s@%s/%s", S.repo, S.ref, S.subdir);
        b_json_str(&b, src);
    }
    b_str(&b, ",\"moonraker\":");
    b_json_str(&b, target_moonraker());
    b_fmt(&b, ",\"mode\":\"%s\",", is_tunneled() ? "tunneled" : "soc");
    json_list(&b, "soc", &L_soc);
    b_str(&b, ",");
    json_list(&b, "sbc", &L_sbc);
    b_str(&b, ",");
    json_list(&b, "backups", &L_bak);
    b_str(&b, "}");
    respond_json(fd, 200, &b);
    free(b.s);
}

static void h_file(int fd, req_t *r)
{
    char side[8], rel[400], path[600], *data;
    size_t len;
    query_get(r->query, "side", side, sizeof side);
    query_get(r->query, "path", rel, sizeof rel);
    if ((strcmp(side, "soc") && strcmp(side, "sbc")) || !safe_rel(rel)) {
        respond_err(fd, 400, "bad side or path");
        return;
    }
    snprintf(path, sizeof path, TMP "/%s/%s", side, rel);
    data = read_file(path, &len);
    if (!data) {
        respond_err(fd, 404, "not downloaded: run Check diff");
        return;
    }
    respond(fd, 200, "text/plain; charset=utf-8", data, len);
    free(data);
}

/* live download of any SBC config file (used for backups / restore) */
static void h_sbc_get(int fd, req_t *r)
{
    char rel[400], url[900], *data;
    size_t len;
    int code;
    query_get(r->query, "path", rel, sizeof rel);
    if (!safe_rel(rel)) {
        respond_err(fd, 400, "bad path");
        return;
    }
    moonraker_url(url, sizeof url, "/server/files/config/");
    strncat(url, rel, sizeof url - strlen(url) - 1);
    code = curl_req(M_GET, url, TMP "/get.tmp", NULL, 1, 30);
    data = code == 200 ? read_file(TMP "/get.tmp", &len) : NULL;
    if (!data) {
        respond_err(fd, 502, "download failed");
        return;
    }
    respond(fd, 200, "text/plain; charset=utf-8", data, len);
    free(data);
}

static void h_save(int fd, req_t *r)
{
    char rel[400], local[700], ts[32], bak[600];
    buf_t err = { 0 }, b = { 0 };
    query_get(r->query, "path", rel, sizeof rel);
    if (!safe_rel(rel) || !ends_with(rel, ".cfg") || !strncmp(rel, BACKUP_DIR "/", sizeof BACKUP_DIR)) {
        respond_err(fd, 400, "bad path");
        return;
    }
    now_ts(ts, sizeof ts);
    if (backup(rel, ts, &err, bak, sizeof bak) < 0) {
        respond_err(fd, 502, err.s);
        free(err.s);
        return;
    }
    snprintf(local, sizeof local, TMP "/out/%s", rel);
    if (write_file(local, r->body, r->body_len) < 0 || upload(local, rel, &err) < 0) {
        respond_err(fd, 502, err.n ? err.s : "cannot write temp file");
        free(err.s);
        return;
    }
    /* the SBC copy is now what we uploaded */
    snprintf(local, sizeof local, TMP "/sbc/%s", rel);
    write_file(local, r->body, r->body_len);
    list_add_unique(&L_sbc, rel);
    save_list("sbc.txt", &L_sbc);
    if (bak[0]) {
        list_add_unique(&L_bak, bak);
        save_list("backups.txt", &L_bak);
    }
    logmsg("saved %s on the SBC%s%s", rel, bak[0] ? ", backup " : "", bak);
    b_str(&b, "{\"ok\":true,\"backup\":");
    b_json_str(&b, bak);
    b_str(&b, "}");
    respond_json(fd, 200, &b);
    free(b.s);
    free(err.s);
}

static void h_delete(int fd, req_t *r)
{
    char rel[400], url[900], ts[32], bak[600], local[700];
    buf_t err = { 0 }, b = { 0 };
    int code;
    query_get(r->query, "path", rel, sizeof rel);
    if (!safe_rel(rel) || !ends_with(rel, ".cfg") || !strncmp(rel, BACKUP_DIR "/", sizeof BACKUP_DIR)) {
        respond_err(fd, 400, "bad path");
        return;
    }
    now_ts(ts, sizeof ts);
    if (backup(rel, ts, &err, bak, sizeof bak) < 0) {
        respond_err(fd, 502, err.s);
        free(err.s);
        return;
    }
    moonraker_url(url, sizeof url, "/server/files/config/");
    strncat(url, rel, sizeof url - strlen(url) - 1);
    code = curl_req(M_DELETE, url, TMP "/delete.json", NULL, 1, 20);
    if (code < 200 || code > 299) {
        b_fmt(&err, "delete failed (HTTP %d)", code);
        respond_err(fd, 502, err.s);
        free(err.s);
        return;
    }
    snprintf(local, sizeof local, TMP "/sbc/%s", rel);
    unlink(local);
    list_remove(&L_sbc, rel);
    save_list("sbc.txt", &L_sbc);
    if (bak[0]) {
        list_add_unique(&L_bak, bak);
        save_list("backups.txt", &L_bak);
    }
    logmsg("deleted %s on the SBC, backup %s", rel, bak);
    b_str(&b, "{\"ok\":true,\"backup\":");
    b_json_str(&b, bak);
    b_str(&b, "}");
    respond_json(fd, 200, &b);
    free(b.s);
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
        {   /* the default (OC_MOONRAKER_URL) is not pinned in the file: it can change */
            const char *env = getenv("OC_MOONRAKER_URL");
            if (env && !strcmp(v[3], env))
                v[3][0] = 0;
        }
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
    b_json_str(&b, S.moonraker);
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
    if (!strcmp(r.path, "/") || !strcmp(r.path, "/index.html"))
        h_index(fd);
    else if (!strcmp(r.path, "/api/list"))
        reply_lists(fd, NULL);
    else if (!strcmp(r.path, "/api/fetch") && post) {
        buf_t err = { 0 };
        mkdir_p(TMP);
        if (!g_curl)
            b_str(&err, "curl not found (opkg install curl)");
        else {
            fetch_soc(&err, &L_soc);
            fetch_sbc(&err, &L_sbc, &L_bak);
        }
        reply_lists(fd, &err);
        free(err.s);
    } else if (!strcmp(r.path, "/api/file"))
        h_file(fd, &r);
    else if (!strcmp(r.path, "/api/sbc_get"))
        h_sbc_get(fd, &r);
    else if (!strcmp(r.path, "/api/save") && post)
        h_save(fd, &r);
    else if (!strcmp(r.path, "/api/delete") && post)
        h_delete(fd, &r);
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
    mkdir_p(TMP);
    load_list("soc.txt", &L_soc);
    load_list("sbc.txt", &L_sbc);
    load_list("backups.txt", &L_bak);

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
           S.moonraker);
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
