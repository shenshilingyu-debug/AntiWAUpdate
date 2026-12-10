//
//  AntiWAUpdate.c  (v9)
//  Keep WhatsApp usable on an iOS build that WhatsApp has marked as expired.
//
//  Freestanding Objective-C runtime code: no Foundation / UIKit / SDK headers,
//  cross-builds to an iOS arm64 Mach-O dylib on Linux with clang + lld.
//
//  Design rules learned from earlier crashes:
//    * never swizzle Foundation / UIKit methods that we do not need
//    * never patch a selector across "every class in the runtime"
//    * only touch classes whose name belongs to WhatsApp itself
//

typedef signed char BOOL8;

typedef struct objc_object *id_t;
typedef struct objc_class *Class_t;
typedef struct objc_selector *SEL_t;
typedef struct objc_method *Method_t;
typedef void (*IMP_t)(void);

extern id_t objc_getClass(const char *name);
extern SEL_t sel_registerName(const char *name);
extern Method_t class_getInstanceMethod(Class_t cls, SEL_t sel);
extern IMP_t method_getImplementation(Method_t method);
extern IMP_t method_setImplementation(Method_t method, IMP_t imp);
extern const char *object_getClassName(id_t obj);
extern const char *class_getName(Class_t cls);
extern Class_t class_getSuperclass(Class_t cls);
extern int objc_getClassList(Class_t *buffer, int maxCount);
extern id_t objc_msgSend(id_t self, SEL_t op, ...);

extern int open(const char *path, int oflag, ...);
extern long write(int fd, const void *buf, unsigned long nbyte);
extern int access(const char *path, int mode);
extern char *getenv(const char *name);
extern int snprintf(char *str, unsigned long size, const char *format, ...);
extern int vsnprintf(char *str, unsigned long size, const char *format, __builtin_va_list ap);
extern long time(long *tloc);
extern char *strstr(const char *haystack, const char *needle);

#define WA_O_WRONLY 0x0001
#define WA_O_APPEND 0x0008
#define WA_O_CREAT 0x0200
#define WA_F_OK 0

/* --- logging ------------------------------------------------------------- */

static int gLogFds[3] = { -1, -1, -1 };
static int gLogReady = 0;

static void wa_log_open(void)
{
    if (gLogReady) return;
    gLogReady = 1;

    const char *home = getenv("HOME");
    char buf[1024];

    gLogFds[0] = open("/var/mobile/Library/Logs/AntiWAUpdate.log",
                      WA_O_WRONLY | WA_O_APPEND | WA_O_CREAT, 0644);
    if (home != 0) {
        snprintf(buf, sizeof(buf), "%s/Documents/AntiWAUpdate.log", home);
        gLogFds[1] = open(buf, WA_O_WRONLY | WA_O_APPEND | WA_O_CREAT, 0644);
    }
    gLogFds[2] = open("/tmp/AntiWAUpdate.log",
                      WA_O_WRONLY | WA_O_APPEND | WA_O_CREAT, 0644);
}

static void wa_log(const char *fmt, ...)
{
    wa_log_open();

    char line[1024];
    int n = snprintf(line, sizeof(line), "[%ld] ", time((long *)0));

    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof(line) - (unsigned long)n - 1, fmt, ap);
    __builtin_va_end(ap);

    if (n < (int)sizeof(line) - 1) {
        line[n++] = '\n';
        line[n] = 0;
    }
    for (int i = 0; i < 3; i++) {
        if (gLogFds[i] >= 0) write(gLogFds[i], line, (unsigned long)n);
    }
}

static int wa_file_exists(const char *path)
{
    return path != 0 && access(path, WA_F_OK) == 0;
}

static int wa_disabled(void)
{
    if (wa_file_exists("/var/mobile/Documents/AntiWAUpdate.disabled")) return 1;

    const char *home = getenv("HOME");
    if (home == 0) return 0;

    char path[1024];
    snprintf(path, sizeof(path), "%s/Documents/AntiWAUpdate.disabled", home);
    return wa_file_exists(path);
}

/* Skip the state-level hooks (the risky ones) when this file exists. */
static int wa_state_hooks_off(void)
{
    if (wa_file_exists("/var/mobile/Documents/AntiWAUpdate.noflag")) return 1;

    const char *home = getenv("HOME");
    if (home == 0) return 0;

    char path[1024];
    snprintf(path, sizeof(path), "%s/Documents/AntiWAUpdate.noflag", home);
    return wa_file_exists(path);
}

/* --- tiny objc helpers --------------------------------------------------- */

static id_t wa_msg0(id_t obj, const char *sel)
{
    if (obj == 0) return 0;
    return ((id_t (*)(id_t, SEL_t))objc_msgSend)(obj, sel_registerName(sel));
}

static const char *wa_utf8(id_t obj)
{
    if (obj == 0) return 0;
    return ((const char *(*)(id_t, SEL_t))objc_msgSend)(obj, sel_registerName("UTF8String"));
}

static int wa_contains(const char *text, const char *needle)
{
    return (text != 0 && needle != 0 && strstr(text, needle) != 0);
}

/* --- which views belong to the version gate ------------------------------ */

static int wa_name_is_gate(const char *name)
{
    if (name == 0) return 0;

    static const char *const tokens[] = {
        "ExpiredBuild",       /* WAExpiredBuildViewController: the real gate */
        "VersionUpgrade",
        "UpdateRequired",
        "ForceUpdate",
        "UpgradeScreen",
    };
    for (unsigned long i = 0; i < sizeof(tokens) / sizeof(tokens[0]); i++) {
        if (wa_contains(name, tokens[i])) return 1;
    }
    return 0;
}

/* --- hook plumbing ------------------------------------------------------- */

static void wa_replace(Class_t cls, const char *selName, IMP_t replacement, IMP_t *original, const char *label)
{
    if (cls == 0) {
        wa_log("[skip] %s: class missing", label);
        return;
    }
    Method_t method = class_getInstanceMethod(cls, sel_registerName(selName));
    if (method == 0) {
        wa_log("[skip] %s: selector missing", label);
        return;
    }
    IMP_t previous = method_getImplementation(method);
    if (previous == replacement) return;

    method_setImplementation(method, replacement);
    if (original != 0) *original = previous;
    wa_log("[hook] %s", label);
}

/* Patch a selector only on classes owned by WhatsApp. Foundation and UIKit
   are never touched; the class buffer is static so it allocates nothing. */
static int wa_is_wa_class(const char *name)
{
    if (name == 0) return 0;
    if (name[0] == 'W' && name[1] == 'A') return 1;
    if (wa_contains(name, "WhatsApp")) return 1;
    if (wa_contains(name, "ExpiredBuild")) return 1;
    return 0;
}

static int wa_replace_scoped(const char *selName, IMP_t replacement, const char *label)
{
    int count = objc_getClassList(0, 0);
    if (count <= 0) return 0;

    static Class_t buffer[8192];
    int limit = count < 8192 ? count : 8192;
    count = objc_getClassList(buffer, limit);

    SEL_t sel = sel_registerName(selName);
    int hits = 0;

    for (int i = 0; i < count; i++) {
        Class_t cls = buffer[i];
        const char *name = class_getName(cls);
        if (!wa_is_wa_class(name)) continue;

        Method_t method = class_getInstanceMethod(cls, sel);
        if (method == 0) continue;

        IMP_t current = method_getImplementation(method);
        if (current == replacement) continue;

        Class_t super = class_getSuperclass(cls);
        if (super != 0) {
            Method_t inherited = class_getInstanceMethod(super, sel);
            if (inherited != 0 && method_getImplementation(inherited) == current) continue;
        }

        method_setImplementation(method, replacement);
        wa_log("[hook] %s on %s", label, name);
        hits++;
    }
    return hits;
}

/* --- UI level: never show the gate --------------------------------------- */

static IMP_t gOrigPresent = 0;
static IMP_t gOrigSetRoot = 0;
static IMP_t gOrigOpenURL = 0;

static void wa_hook_present(id_t self, SEL_t cmd, id_t vc, BOOL8 animated, id_t completion)
{
    const char *name = (vc != 0) ? object_getClassName(vc) : 0;
    if (name != 0 && wa_name_is_gate(name)) {
        wa_log("[block] present %s", name);
        return;
    }
    ((void (*)(id_t, SEL_t, id_t, BOOL8, id_t))gOrigPresent)(self, cmd, vc, animated, completion);
}

static void wa_hook_set_root(id_t self, SEL_t cmd, id_t vc)
{
    const char *name = (vc != 0) ? object_getClassName(vc) : 0;
    if (name != 0) wa_log("[root] %s", name);
    ((void (*)(id_t, SEL_t, id_t))gOrigSetRoot)(self, cmd, vc);
}

static void wa_hook_open_url(id_t self, SEL_t cmd, id_t url, id_t options, id_t completion)
{
    const char *string = wa_utf8(wa_msg0(url, "absoluteString"));
    if (wa_contains(string, "itunes.apple.com") &&
        (wa_contains(string, "whatsapp") || wa_contains(string, "310633997"))) {
        wa_log("[block] openURL %s", string);
        return;
    }
    ((void (*)(id_t, SEL_t, id_t, id_t, id_t))gOrigOpenURL)(self, cmd, url, options, completion);
}

/* --- state level: pretend the build never expires ------------------------ */

static id_t wa_far_future_date(void)
{
    static id_t cached = 0;
    if (cached != 0) return cached;

    Class_t cls = (Class_t)objc_getClass("NSDate");
    if (cls == 0) return 0;

    /* 4102444800 == 2100-01-01 */
    cached = ((id_t (*)(id_t, SEL_t, double))objc_msgSend)((id_t)cls,
                 sel_registerName("dateWithTimeIntervalSince1970:"), 4102444800.0);
    return cached;
}

static id_t wa_hook_expiration_date(id_t self, SEL_t cmd)
{
    (void)self; (void)cmd;
    id_t d = wa_far_future_date();
    if (d != 0) {
        wa_log("[state] appExpirationDate -> 2100");
        return d;
    }
    return 0;
}

static BOOL8 wa_hook_is_build_expired(id_t self, SEL_t cmd)
{
    (void)self; (void)cmd;
    wa_log("[state] isBuildExpired -> NO");
    return 0;
}

static void wa_hook_set_build_expired(id_t self, SEL_t cmd, BOOL8 value)
{
    (void)self; (void)cmd; (void)value;
    wa_log("[state] setBuildExpiredByServer ignored");
}

static void wa_hook_warn_expired(id_t self, SEL_t cmd, id_t from, id_t date)
{
    (void)self; (void)cmd; (void)from; (void)date;
    wa_log("[state] showWarningIfBuildExpired suppressed");
}

/* --- sysctl level: what WhatsApp actually reads ------------------------- */

/* Verified in the binary: WhatsApp reads the OS version through
   ReadStringSysctlByName("kern.osversion") / sysctlbyname, not UIDevice,
   which is why swizzling UIDevice changed nothing.
   Interposing the C symbol catches every caller regardless of language. */

extern void *dlsym(void *handle, const char *symbol);
extern int sysctlbyname(const char *name, void *oldp, unsigned long *oldlenp,
                        void *newp, unsigned long newlen);
extern int sysctl(int *name, unsigned int namelen, void *oldp, unsigned long *oldlenp,
                  void *newp, unsigned long newlen);

#define WA_RTLD_NEXT ((void *)-1)

static unsigned long wa_slen(const char *s)
{
    unsigned long n = 0;
    if (s == 0) return 0;
    while (s[n] != 0) n++;
    return n;
}

static int wa_scmp(const char *a, const char *b)
{
    while (*a != 0 && *a == *b) { a++; b++; }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static void wa_copy_out(const char *value, void *oldp, unsigned long *oldlenp)
{
    if (oldp == 0 || oldlenp == 0) { if (oldlenp) *oldlenp = 0; return; }

    unsigned long need = wa_slen(value) + 1;
    if (*oldlenp < need) { *oldlenp = need; return; }

    char *dst = (char *)oldp;
    for (unsigned long i = 0; i < need; i++) dst[i] = value[i];
    *oldlenp = need;
}

/* Values we claim: iOS 17.0 (build 21A329). */
#define WA_SPOOF_PRODUCT_VERSION "17.0"
#define WA_SPOOF_OS_VERSION      "21A329"

static int gSysctlLogs = 0;

static int wa_sysctlbyname(const char *name, void *oldp, unsigned long *oldlenp,
                           void *newp, unsigned long newlen)
{
    static int (*real)(const char *, void *, unsigned long *, void *, unsigned long) = 0;
    if (real == 0) real = (int (*)(const char *, void *, unsigned long *, void *, unsigned long))
                          dlsym(WA_RTLD_NEXT, "sysctlbyname");

    if (name != 0 && gSysctlLogs < 40) {
        gSysctlLogs++;
        wa_log("[sysctl] %s", name);
    }

    if (name != 0) {
        if (wa_scmp(name, "kern.osproductversion") == 0) {
            wa_copy_out(WA_SPOOF_PRODUCT_VERSION, oldp, oldlenp);
            return 0;
        }
        if (wa_scmp(name, "kern.osversion") == 0) {
            wa_copy_out(WA_SPOOF_OS_VERSION, oldp, oldlenp);
            return 0;
        }
    }

    if (real == 0) return -1;
    return real(name, oldp, oldlenp, newp, newlen);
}

/* CTL_KERN == 1, KERN_OSVERSION == 65, KERN_OSRELEASE == 2 */
static int wa_sysctl(int *name, unsigned int namelen, void *oldp, unsigned long *oldlenp,
                     void *newp, unsigned long newlen)
{
    static int (*real)(int *, unsigned int, void *, unsigned long *, void *, unsigned long) = 0;
    if (real == 0) real = (int (*)(int *, unsigned int, void *, unsigned long *, void *, unsigned long))
                          dlsym(WA_RTLD_NEXT, "sysctl");

    if (name != 0 && namelen >= 2 && name[0] == 1) {
        if (name[1] == 65) {   /* KERN_OSVERSION */
            wa_copy_out(WA_SPOOF_OS_VERSION, oldp, oldlenp);
            return 0;
        }
        if (name[1] == 2) {    /* KERN_OSRELEASE */
            wa_copy_out("23.0.0", oldp, oldlenp);
            return 0;
        }
    }

    if (real == 0) return -1;
    return real(name, namelen, oldp, oldlenp, newp, newlen);
}

struct wa_interpose_entry { const void *replacement; const void *replacee; };

__attribute__((used, section("__DATA,__interpose")))
static const struct wa_interpose_entry wa_interposers[] = {
    { (const void *)wa_sysctlbyname, (const void *)sysctlbyname },
    { (const void *)wa_sysctl,       (const void *)sysctl },
};

/* --- install ------------------------------------------------------------- */

__attribute__((constructor))
static void antiwa_init(void)
{
    if (wa_disabled()) return;

    wa_log("[init] AntiWAUpdate v11 loaded (sysctl spoof)");

    /* UI level first: known safe, and enough to keep the gate off screen. */
    wa_replace((Class_t)objc_getClass("UIViewController"),
               "presentViewController:animated:completion:",
               (IMP_t)wa_hook_present, &gOrigPresent, "presentViewController");
    wa_replace((Class_t)objc_getClass("UIWindow"),
               "setRootViewController:",
               (IMP_t)wa_hook_set_root, &gOrigSetRoot, "setRootViewController");
    wa_replace((Class_t)objc_getClass("UIApplication"),
               "openURL:options:completionHandler:",
               (IMP_t)wa_hook_open_url, &gOrigOpenURL, "openURL:options:");

    /* State level is disabled on purpose.
       Reality check after several device tests: patching the expiry getters
       either crashes inside the runtime scan (objc_getClassList on a
       freestanding build is not reliable) or, when it does take effect, the
       app proceeds into code paths that do not exist on iOS < 15.5 and dies
       anyway. The gate reflects a real incompatibility, so we only hide the
       screen and leave the rest untouched. */
    wa_log("[state] ui-only, sysctl interposed");

    wa_log("[init] done");
}
