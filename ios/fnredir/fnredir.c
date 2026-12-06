// fnredir (iOS): dylib that redirects Fortnite 3.6's HTTP/HTTPS, WebView and DNS/XMPP connections
// to your local Fortnite-Offline-Server PC backend.
// Part of Fortnite-Offline-Server (GPL-3.0).
//
// Reads settings from Documents/fnredir.ini (visible in the iOS Files app); on first run it copies
// the default fnredir.ini from the app bundle into Documents/fnredir.ini.
// Writes connection logs to Documents/fnredir.log.
//
// Pure C with explicit arm64 ObjC runtime calls so it cross-compiles cleanly with zero Apple SDK
// headers (via Zig/Clang + .tbd stubs on Windows/Linux, or natively with Xcode on macOS).

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* ---- Minimal C / POSIX / Darwin / ObjC declarations ---- */

typedef struct __sFILE FILE;
extern FILE *fopen(const char *path, const char *mode);
extern int fclose(FILE *stream);
extern size_t fread(void *ptr, size_t size, size_t nmemb, FILE *stream);
extern size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream);
extern int fputs(const char *s, FILE *stream);
extern int fputc(int c, FILE *stream);
extern int fflush(FILE *stream);
extern int snprintf(char *str, size_t size, const char *fmt, ...);
extern size_t strlen(const char *s);
extern int strcmp(const char *s1, const char *s2);
extern int strncmp(const char *s1, const char *s2, size_t n);
extern size_t strcspn(const char *s, const char *reject);
extern char *strstr(const char *haystack, const char *needle);
extern char *strpbrk(const char *s, const char *accept);
extern unsigned long strtoul(const char *nptr, char **endptr, int base);
extern void *memcpy(void *dst, const void *src, size_t n);
extern void *memset(void *b, int c, size_t len);

extern int getaddrinfo(const char *hostname, const char *servname, const void *hints, void **res);
extern uint32_t _dyld_image_count(void);
extern const void *_dyld_get_image_header(uint32_t image_index);
extern intptr_t _dyld_get_image_vmaddr_slide(uint32_t image_index);

typedef void *id;
typedef void *Class;
typedef void *SEL;
typedef void *Method;
typedef void *IMP;

extern Class objc_getClass(const char *name);
extern Class class_getSuperclass(Class cls);
extern SEL sel_registerName(const char *str);
extern Method class_getInstanceMethod(Class cls, SEL name);
extern IMP method_getImplementation(Method m);
extern IMP method_setImplementation(Method m, IMP imp);
extern void objc_msgSend(void);
extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *pool);
extern id NSHomeDirectory(void);

/* ---- Configuration & logging state ---- */

#ifndef FNREDIR_DEFAULT_TARGET
#define FNREDIR_DEFAULT_TARGET "http://192.168.1.222:5595"
#endif

#define MAX_HOSTS 24
#define MAX_SEEN  128
#define URL_MAX   4096

static char target_scheme[8] = "http";
static char target_host[128] = "192.168.1.222";
static uint16_t target_port = 5595;
static char hosts[MAX_HOSTS][128];
static int n_hosts = 0;
static char seen[MAX_SEEN][128];
static int n_seen = 0;
static char g_log_path[1024];
static volatile int g_lock = 0;

static void lock_acquire(void) {
    while (__atomic_test_and_set(&g_lock, __ATOMIC_ACQUIRE)) {}
}

static void lock_release(void) {
    __atomic_clear(&g_lock, __ATOMIC_RELEASE);
}

static void log_line_unlocked(const char *a, const char *b, const char *c) {
    if (!g_log_path[0]) return;
    FILE *f = fopen(g_log_path, "a");
    if (!f) return;
    const char *parts[3] = { a, b, c };
    for (int i = 0; i < 3; i++) {
        if (!parts[i]) continue;
        if (i) fputc(' ', f);
        fputs(parts[i], f);
    }
    fputc('\n', f);
    fflush(f);
    fclose(f);
}

static void log_line(const char *a, const char *b, const char *c) {
    lock_acquire();
    log_line_unlocked(a, b, c);
    lock_release();
}

static char lower_ch(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int same_n(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (lower_ch(a[i]) != lower_ch(b[i])) return 0;
    }
    return 1;
}

static int redirected(const char *host, size_t n) {
    for (int i = 0; i < n_hosts; i++) {
        const char *h = hosts[i];
        size_t l = strlen(h);
        if (l == 0) continue;
        if (h[0] == '.') {
            if ((n == l - 1 && same_n(host, h + 1, n)) ||
                (n > l && same_n(host + n - l, h, l))) {
                return 1;
            }
        } else if (n == l && same_n(host, h, n)) {
            return 1;
        }
    }
    return 0;
}

static void note_seen(const char *host, size_t n, int was_redirected) {
    if (n == 0 || n >= sizeof(seen[0])) return;
    lock_acquire();
    for (int i = 0; i < n_seen; i++) {
        if (strlen(seen[i]) == n && same_n(seen[i], host, n)) {
            lock_release();
            return;
        }
    }
    if (n_seen < MAX_SEEN) {
        memcpy(seen[n_seen], host, n);
        seen[n_seen][n] = 0;
        log_line_unlocked(was_redirected ? "REDIRECTED" : "untouched", seen[n_seen], NULL);
        n_seen++;
    }
    lock_release();
}

static int rewrite_url_cstr(const char *url, char *out, size_t size) {
    if (!url || !target_host[0]) return 0;
    const char *p = strstr(url, "://");
    if (!p) return 0;
    size_t scheme_len = (size_t)(p - url);
    if (scheme_len < 2 || scheme_len > 6) return 0;
    // Only rewrite http/https/ws/wss URLs
    int is_ws = (scheme_len == 2 && same_n(url, "ws", 2)) ||
                (scheme_len == 3 && same_n(url, "wss", 3));
    int is_http = (scheme_len == 4 && same_n(url, "http", 4)) ||
                  (scheme_len == 5 && same_n(url, "https", 5));
    if (!is_http && !is_ws) return 0;

    const char *host = p + 3;
    size_t n = strcspn(host, ":/?#");
    const char *rest = host + n;
    if (*rest == ':') {
        rest += strcspn(rest, "/?#");
    }
    int yes = redirected(host, n);
    note_seen(host, n, yes);
    if (!yes) return 0;

    const char *scheme = is_ws ? "ws" : target_scheme;
    int r = snprintf(out, size, "%s://%s:%u%s", scheme, target_host, (unsigned)target_port, rest);
    return r > 0 && (size_t)r < size;
}

static void copy_str(char *dst, size_t size, const char *src, size_t n) {
    if (n >= size) n = size - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

static void read_target(const char *v) {
    const char *p = strstr(v, "://");
    if (p) {
        copy_str(target_scheme, sizeof(target_scheme), v, (size_t)(p - v));
        v = p + 3;
    }
    size_t n = strcspn(v, ":/ \t\r\n");
    copy_str(target_host, sizeof(target_host), v, n);
    target_port = strcmp(target_scheme, "https") == 0 ? 443 : 80;
    if (v[n] == ':') {
        target_port = (uint16_t)strtoul(v + n + 1, NULL, 10);
    }
}

static void add_host(const char *h) {
    if (!h || !h[0] || n_hosts >= MAX_HOSTS) return;
    size_t len = strcspn(h, " \t\r\n");
    if (len == 0) return;
    copy_str(hosts[n_hosts++], sizeof(hosts[0]), h, len);
}

static void parse_ini_buf(char *buf) {
    n_hosts = 0;
    for (char *l = buf; l && *l;) {
        char *end = strpbrk(l, "\r\n");
        if (end) *end++ = 0;
        while (*l == ' ' || *l == '\t') l++;
        if (l[0] == '#' || l[0] == ';' || l[0] == 0) {
            l = end;
            continue;
        }
        if (strncmp(l, "target=", 7) == 0) {
            read_target(l + 7);
        } else if (strncmp(l, "host=", 5) == 0) {
            add_host(l + 5);
        }
        l = end;
    }
}

static int read_file_to_buf(const char *path, char *buf, size_t max_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    size_t n = fread(buf, 1, max_len - 1, f);
    fclose(f);
    buf[n] = 0;
    return (int)n;
}

static void load_config(void) {
    static char buf[4096];
    char docs_ini[1024];
    char bundle_ini[1024];
    docs_ini[0] = 0;
    bundle_ini[0] = 0;

    SEL sel_UTF8String = sel_registerName("UTF8String");
    id home = NSHomeDirectory();
    if (home) {
        const char *home_c = ((const char *(*)(id, SEL))objc_msgSend)(home, sel_UTF8String);
        if (home_c && home_c[0]) {
            snprintf(g_log_path, sizeof(g_log_path), "%s/Documents/fnredir.log", home_c);
            snprintf(docs_ini, sizeof(docs_ini), "%s/Documents/fnredir.ini", home_c);
        }
    }

    Class cls_NSBundle = objc_getClass("NSBundle");
    if (cls_NSBundle) {
        id mainBundle = ((id (*)(id, SEL))objc_msgSend)(cls_NSBundle, sel_registerName("mainBundle"));
        if (mainBundle) {
            id bpath = ((id (*)(id, SEL))objc_msgSend)(mainBundle, sel_registerName("bundlePath"));
            if (bpath) {
                const char *bp_c = ((const char *(*)(id, SEL))objc_msgSend)(bpath, sel_UTF8String);
                if (bp_c && bp_c[0]) {
                    snprintf(bundle_ini, sizeof(bundle_ini), "%s/fnredir.ini", bp_c);
                }
            }
        }
    }

    int loaded = 0;
    if (docs_ini[0] && read_file_to_buf(docs_ini, buf, sizeof(buf)) > 0) {
        parse_ini_buf(buf);
        loaded = 1;
    } else if (bundle_ini[0] && read_file_to_buf(bundle_ini, buf, sizeof(buf)) > 0) {
        // Copy default bundle ini into Documents so user can edit it in the iOS Files app
        if (docs_ini[0]) {
            FILE *out = fopen(docs_ini, "wb");
            if (out) {
                fwrite(buf, 1, strlen(buf), out);
                fclose(out);
            }
        }
        parse_ini_buf(buf);
        loaded = 1;
    }

    if (!loaded || n_hosts == 0) {
        read_target(FNREDIR_DEFAULT_TARGET);
        n_hosts = 0;
        add_host(".epicgames.com");
        add_host(".epicgames.net");
        add_host(".fortnite.com");
        add_host(".unrealengine.com");
    }

    char port_s[16];
    snprintf(port_s, sizeof(port_s), "%u", (unsigned)target_port);
    log_line("LOADED fnredir-ios v1, target", target_host, port_s);
}

/* ---- ObjC helpers & cached selectors ---- */

static Class cls_NSString = NULL;
static Class cls_NSURL = NULL;
static SEL sel_absoluteString = NULL;
static SEL sel_UTF8String = NULL;
static SEL sel_stringWithUTF8String = NULL;
static SEL sel_URLWithString = NULL;
static SEL sel_URL = NULL;
static SEL sel_mutableCopy = NULL;
static SEL sel_setURL = NULL;
static SEL sel_autorelease = NULL;

static id rewrite_nsurl(id nsurl) {
    if (!nsurl || !cls_NSString || !cls_NSURL) return nsurl;
    id absStr = ((id (*)(id, SEL))objc_msgSend)(nsurl, sel_absoluteString);
    if (!absStr) return nsurl;
    const char *cstr = ((const char *(*)(id, SEL))objc_msgSend)(absStr, sel_UTF8String);
    if (!cstr) return nsurl;
    char changed[URL_MAX];
    if (!rewrite_url_cstr(cstr, changed, sizeof(changed))) return nsurl;
    id newStr = ((id (*)(id, SEL, const char *))objc_msgSend)(cls_NSString, sel_stringWithUTF8String, changed);
    if (!newStr) return nsurl;
    id newUrl = ((id (*)(id, SEL, id))objc_msgSend)(cls_NSURL, sel_URLWithString, newStr);
    return newUrl ? newUrl : nsurl;
}

static id rewrite_nsrequest(id req) {
    if (!req) return req;
    id url = ((id (*)(id, SEL))objc_msgSend)(req, sel_URL);
    id newUrl = rewrite_nsurl(url);
    if (newUrl == url) return req;
    id mut = ((id (*)(id, SEL))objc_msgSend)(req, sel_mutableCopy);
    if (!mut) return req;
    ((void (*)(id, SEL, id))objc_msgSend)(mut, sel_setURL, newUrl);
    ((id (*)(id, SEL))objc_msgSend)(mut, sel_autorelease);
    return mut;
}

/* ---- Swizzled IMPs ---- */

static IMP orig_NSURLRequest_initWithURL3 = NULL;
static id hook_NSURLRequest_initWithURL3(id self, SEL _cmd, id url, unsigned long policy, double timeout) {
    url = rewrite_nsurl(url);
    return ((id (*)(id, SEL, id, unsigned long, double))orig_NSURLRequest_initWithURL3)(self, _cmd, url, policy, timeout);
}

static IMP orig_NSMutableURLRequest_setURL = NULL;
static void hook_NSMutableURLRequest_setURL(id self, SEL _cmd, id url) {
    url = rewrite_nsurl(url);
    ((void (*)(id, SEL, id))orig_NSMutableURLRequest_setURL)(self, _cmd, url);
}

// NSURLSession hooks (base class)
static IMP orig_sess_dataReq = NULL;
static id hook_sess_dataReq(id self, SEL _cmd, id req) {
    return ((id (*)(id, SEL, id))orig_sess_dataReq)(self, _cmd, rewrite_nsrequest(req));
}

static IMP orig_sess_dataReqCH = NULL;
static id hook_sess_dataReqCH(id self, SEL _cmd, id req, id ch) {
    return ((id (*)(id, SEL, id, id))orig_sess_dataReqCH)(self, _cmd, rewrite_nsrequest(req), ch);
}

static IMP orig_sess_dataURL = NULL;
static id hook_sess_dataURL(id self, SEL _cmd, id url) {
    return ((id (*)(id, SEL, id))orig_sess_dataURL)(self, _cmd, rewrite_nsurl(url));
}

static IMP orig_sess_dataURLCH = NULL;
static id hook_sess_dataURLCH(id self, SEL _cmd, id url, id ch) {
    return ((id (*)(id, SEL, id, id))orig_sess_dataURLCH)(self, _cmd, rewrite_nsurl(url), ch);
}

static IMP orig_sess_uploadReqData = NULL;
static id hook_sess_uploadReqData(id self, SEL _cmd, id req, id data) {
    return ((id (*)(id, SEL, id, id))orig_sess_uploadReqData)(self, _cmd, rewrite_nsrequest(req), data);
}

static IMP orig_sess_uploadReqDataCH = NULL;
static id hook_sess_uploadReqDataCH(id self, SEL _cmd, id req, id data, id ch) {
    return ((id (*)(id, SEL, id, id, id))orig_sess_uploadReqDataCH)(self, _cmd, rewrite_nsrequest(req), data, ch);
}

static IMP orig_sess_dlReq = NULL;
static id hook_sess_dlReq(id self, SEL _cmd, id req) {
    return ((id (*)(id, SEL, id))orig_sess_dlReq)(self, _cmd, rewrite_nsrequest(req));
}

static IMP orig_sess_dlReqCH = NULL;
static id hook_sess_dlReqCH(id self, SEL _cmd, id req, id ch) {
    return ((id (*)(id, SEL, id, id))orig_sess_dlReqCH)(self, _cmd, rewrite_nsrequest(req), ch);
}

// __NSURLSessionLocal hooks (private concrete subclass on iOS)
static IMP orig_loc_dataReq = NULL;
static id hook_loc_dataReq(id self, SEL _cmd, id req) {
    return ((id (*)(id, SEL, id))orig_loc_dataReq)(self, _cmd, rewrite_nsrequest(req));
}

static IMP orig_loc_dataReqCH = NULL;
static id hook_loc_dataReqCH(id self, SEL _cmd, id req, id ch) {
    return ((id (*)(id, SEL, id, id))orig_loc_dataReqCH)(self, _cmd, rewrite_nsrequest(req), ch);
}

static IMP orig_loc_uploadReqData = NULL;
static id hook_loc_uploadReqData(id self, SEL _cmd, id req, id data) {
    return ((id (*)(id, SEL, id, id))orig_loc_uploadReqData)(self, _cmd, rewrite_nsrequest(req), data);
}

static IMP orig_loc_uploadReqDataCH = NULL;
static id hook_loc_uploadReqDataCH(id self, SEL _cmd, id req, id data, id ch) {
    return ((id (*)(id, SEL, id, id, id))orig_loc_uploadReqDataCH)(self, _cmd, rewrite_nsrequest(req), data, ch);
}

static IMP orig_loc_dlReq = NULL;
static id hook_loc_dlReq(id self, SEL _cmd, id req) {
    return ((id (*)(id, SEL, id))orig_loc_dlReq)(self, _cmd, rewrite_nsrequest(req));
}

static IMP orig_loc_dlReqCH = NULL;
static id hook_loc_dlReqCH(id self, SEL _cmd, id req, id ch) {
    return ((id (*)(id, SEL, id, id))orig_loc_dlReqCH)(self, _cmd, rewrite_nsrequest(req), ch);
}

// Safari / Auth web login sheets -> redirect Epic web login to our local server portal
static IMP orig_sfvc_initCfg = NULL;
static id hook_sfvc_initCfg(id self, SEL _cmd, id url, id cfg) {
    return ((id (*)(id, SEL, id, id))orig_sfvc_initCfg)(self, _cmd, rewrite_nsurl(url), cfg);
}

static IMP orig_sfvc_initReader = NULL;
static id hook_sfvc_initReader(id self, SEL _cmd, id url, signed char reader) {
    return ((id (*)(id, SEL, id, signed char))orig_sfvc_initReader)(self, _cmd, rewrite_nsurl(url), reader);
}

static IMP orig_sfauth_init = NULL;
static id hook_sfauth_init(id self, SEL _cmd, id url, id scheme, id ch) {
    return ((id (*)(id, SEL, id, id, id))orig_sfauth_init)(self, _cmd, rewrite_nsurl(url), scheme, ch);
}

static void swizzle_own_method(Class cls, const char *sel_name, IMP replacement, IMP *out_orig) {
    if (!cls) return;
    SEL sel = sel_registerName(sel_name);
    Method m = class_getInstanceMethod(cls, sel);
    if (!m) return;
    Class super_cls = class_getSuperclass(cls);
    if (super_cls && class_getInstanceMethod(super_cls, sel) == m) {
        return; // Inherited from superclass, do not double-hook
    }
    *out_orig = method_getImplementation(m);
    method_setImplementation(m, replacement);
}

/* ---- Minimal Mach-O lazy/non-lazy symbol pointer rebind for getaddrinfo (XMPP/BSD sockets) ---- */

struct mach_header_64 {
    uint32_t magic;
    int32_t  cputype;
    int32_t  cpusubtype;
    uint32_t filetype;
    uint32_t ncmds;
    uint32_t sizeofcmds;
    uint32_t flags;
    uint32_t reserved;
};

struct load_command {
    uint32_t cmd;
    uint32_t cmdsize;
};

struct segment_command_64 {
    uint32_t cmd;
    uint32_t cmdsize;
    char     segname[16];
    uint64_t vmaddr;
    uint64_t vmsize;
    uint64_t fileoff;
    uint64_t filesize;
    int32_t  maxprot;
    int32_t  initprot;
    uint32_t nsects;
    uint32_t flags;
};

struct section_64 {
    char     sectname[16];
    char     segname[16];
    uint64_t addr;
    uint64_t size;
    uint32_t offset;
    uint32_t align;
    uint32_t reloff;
    uint32_t nreloc;
    uint32_t flags;
    uint32_t reserved1;
    uint32_t reserved2;
    uint32_t reserved3;
};

struct symtab_command {
    uint32_t cmd;
    uint32_t cmdsize;
    uint32_t symoff;
    uint32_t nsyms;
    uint32_t stroff;
    uint32_t strsize;
};

struct dysymtab_command {
    uint32_t cmd;
    uint32_t cmdsize;
    uint32_t ilocalsym;
    uint32_t nlocalsym;
    uint32_t iextdefsym;
    uint32_t nextdefsym;
    uint32_t iundefsym;
    uint32_t nundefsym;
    uint32_t tocoff;
    uint32_t ntoc;
    uint32_t modtaboff;
    uint32_t nmodtab;
    uint32_t extrefsymoff;
    uint32_t nextrefsyms;
    uint32_t indirectsymoff;
    uint32_t nindirectsyms;
    uint32_t extreloff;
    uint32_t nextrel;
    uint32_t locreloff;
    uint32_t nlocrel;
};

struct nlist_64 {
    uint32_t n_strx;
    uint8_t  n_type;
    uint8_t  n_sect;
    uint16_t n_desc;
    uint64_t n_value;
};

static int fnredir_getaddrinfo(const char *hostname, const char *servname, const void *hints, void **res) {
    if (hostname && target_host[0]) {
        size_t n = strlen(hostname);
        int yes = redirected(hostname, n);
        note_seen(hostname, n, yes);
        if (yes) {
            hostname = target_host;
        }
    }
    return getaddrinfo(hostname, servname, hints, res);
}

static void rebind_getaddrinfo_in_main_image(void) {
    if (_dyld_image_count() == 0) return;
    const struct mach_header_64 *hdr = (const struct mach_header_64 *)_dyld_get_image_header(0);
    if (!hdr || hdr->magic != 0xfeedfacfU) return;
    intptr_t slide = _dyld_get_image_vmaddr_slide(0);

    const struct segment_command_64 *linkedit = NULL;
    const struct segment_command_64 *data_seg = NULL;
    const struct symtab_command *symtab_cmd = NULL;
    const struct dysymtab_command *dysymtab_cmd = NULL;

    uintptr_t cur = (uintptr_t)hdr + sizeof(struct mach_header_64);
    for (uint32_t i = 0; i < hdr->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)cur;
        if (lc->cmd == 0x19U) { // LC_SEGMENT_64
            const struct segment_command_64 *seg = (const struct segment_command_64 *)cur;
            if (strcmp(seg->segname, "__LINKEDIT") == 0) linkedit = seg;
            else if (strcmp(seg->segname, "__DATA") == 0) data_seg = seg;
        } else if (lc->cmd == 0x2U) { // LC_SYMTAB
            symtab_cmd = (const struct symtab_command *)cur;
        } else if (lc->cmd == 0xbU) { // LC_DYSYMTAB
            dysymtab_cmd = (const struct dysymtab_command *)cur;
        }
        cur += lc->cmdsize;
    }

    if (!linkedit || !data_seg || !symtab_cmd || !dysymtab_cmd) return;

    uintptr_t linkedit_base = (uintptr_t)slide + (uintptr_t)linkedit->vmaddr - (uintptr_t)linkedit->fileoff;
    const struct nlist_64 *symtab = (const struct nlist_64 *)(linkedit_base + symtab_cmd->symoff);
    const char *strtab = (const char *)(linkedit_base + symtab_cmd->stroff);
    const uint32_t *indirect_symtab = (const uint32_t *)(linkedit_base + dysymtab_cmd->indirectsymoff);

    const struct section_64 *sects = (const struct section_64 *)((uintptr_t)data_seg + sizeof(struct segment_command_64));
    int patched = 0;
    for (uint32_t s = 0; s < data_seg->nsects; s++) {
        uint32_t stype = sects[s].flags & 0xffU;
        if (stype != 0x6U && stype != 0x7U) continue; // S_NON_LAZY_SYMBOL_POINTERS / S_LAZY_SYMBOL_POINTERS
        uint32_t count = (uint32_t)(sects[s].size / sizeof(void *));
        uint32_t start_idx = sects[s].reserved1;
        void **ptrs = (void **)((uintptr_t)sects[s].addr + (uintptr_t)slide);
        for (uint32_t i = 0; i < count; i++) {
            if (start_idx + i >= dysymtab_cmd->nindirectsyms) break;
            uint32_t sym_idx = indirect_symtab[start_idx + i];
            if (sym_idx == 0x40000000U || sym_idx == 0x80000000U || sym_idx == 0xc0000000U) continue;
            if (sym_idx >= symtab_cmd->nsyms) continue;
            uint32_t strx = symtab[sym_idx].n_strx;
            if (strx >= symtab_cmd->strsize) continue;
            if (strcmp(strtab + strx, "_getaddrinfo") == 0) {
                ptrs[i] = (void *)&fnredir_getaddrinfo;
                patched++;
            }
        }
    }
    if (patched > 0) {
        log_line("HOOKED getaddrinfo", "ok", NULL);
    }
}

/* ---- Library constructor ---- */

__attribute__((constructor))
static void fnredir_init(void) {
    void *pool = objc_autoreleasePoolPush();

    cls_NSString = objc_getClass("NSString");
    cls_NSURL = objc_getClass("NSURL");
    sel_absoluteString = sel_registerName("absoluteString");
    sel_UTF8String = sel_registerName("UTF8String");
    sel_stringWithUTF8String = sel_registerName("stringWithUTF8String:");
    sel_URLWithString = sel_registerName("URLWithString:");
    sel_URL = sel_registerName("URL");
    sel_mutableCopy = sel_registerName("mutableCopy");
    sel_setURL = sel_registerName("setURL:");
    sel_autorelease = sel_registerName("autorelease");

    load_config();

    swizzle_own_method(objc_getClass("NSURLRequest"),
                       "initWithURL:cachePolicy:timeoutInterval:",
                       (IMP)&hook_NSURLRequest_initWithURL3, &orig_NSURLRequest_initWithURL3);
    swizzle_own_method(objc_getClass("NSMutableURLRequest"),
                       "setURL:",
                       (IMP)&hook_NSMutableURLRequest_setURL, &orig_NSMutableURLRequest_setURL);

    Class cls_sess = objc_getClass("NSURLSession");
    swizzle_own_method(cls_sess, "dataTaskWithRequest:", (IMP)&hook_sess_dataReq, &orig_sess_dataReq);
    swizzle_own_method(cls_sess, "dataTaskWithRequest:completionHandler:", (IMP)&hook_sess_dataReqCH, &orig_sess_dataReqCH);
    swizzle_own_method(cls_sess, "dataTaskWithURL:", (IMP)&hook_sess_dataURL, &orig_sess_dataURL);
    swizzle_own_method(cls_sess, "dataTaskWithURL:completionHandler:", (IMP)&hook_sess_dataURLCH, &orig_sess_dataURLCH);
    swizzle_own_method(cls_sess, "uploadTaskWithRequest:fromData:", (IMP)&hook_sess_uploadReqData, &orig_sess_uploadReqData);
    swizzle_own_method(cls_sess, "uploadTaskWithRequest:fromData:completionHandler:", (IMP)&hook_sess_uploadReqDataCH, &orig_sess_uploadReqDataCH);
    swizzle_own_method(cls_sess, "downloadTaskWithRequest:", (IMP)&hook_sess_dlReq, &orig_sess_dlReq);
    swizzle_own_method(cls_sess, "downloadTaskWithRequest:completionHandler:", (IMP)&hook_sess_dlReqCH, &orig_sess_dlReqCH);

    Class cls_loc = objc_getClass("__NSURLSessionLocal");
    swizzle_own_method(cls_loc, "dataTaskWithRequest:", (IMP)&hook_loc_dataReq, &orig_loc_dataReq);
    swizzle_own_method(cls_loc, "dataTaskWithRequest:completionHandler:", (IMP)&hook_loc_dataReqCH, &orig_loc_dataReqCH);
    swizzle_own_method(cls_loc, "uploadTaskWithRequest:fromData:", (IMP)&hook_loc_uploadReqData, &orig_loc_uploadReqData);
    swizzle_own_method(cls_loc, "uploadTaskWithRequest:fromData:completionHandler:", (IMP)&hook_loc_uploadReqDataCH, &orig_loc_uploadReqDataCH);
    swizzle_own_method(cls_loc, "downloadTaskWithRequest:", (IMP)&hook_loc_dlReq, &orig_loc_dlReq);
    swizzle_own_method(cls_loc, "downloadTaskWithRequest:completionHandler:", (IMP)&hook_loc_dlReqCH, &orig_loc_dlReqCH);

    Class cls_sfvc = objc_getClass("SFSafariViewController");
    swizzle_own_method(cls_sfvc, "initWithURL:configuration:", (IMP)&hook_sfvc_initCfg, &orig_sfvc_initCfg);
    swizzle_own_method(cls_sfvc, "initWithURL:entersReaderIfAvailable:", (IMP)&hook_sfvc_initReader, &orig_sfvc_initReader);

    Class cls_sfauth = objc_getClass("SFAuthenticationSession");
    swizzle_own_method(cls_sfauth, "initWithURL:callbackURLScheme:completionHandler:", (IMP)&hook_sfauth_init, &orig_sfauth_init);

    rebind_getaddrinfo_in_main_image();

    objc_autoreleasePoolPop(pool);
}
