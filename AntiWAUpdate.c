//
//  AntiWAUpdate.c
//  Suppress WhatsApp's "please update" screen and its App Store jump.
//
//  Freestanding Objective-C runtime code: no Foundation / UIKit / SDK headers,
//  so it builds both on macOS (Xcode SDK) and on any host with clang + Mach-O
//  lld. Only the public Objective-C runtime is used, so no CydiaSubstrate.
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
extern id_t objc_msgSend(id_t self, SEL_t op, ...);

/* libc, declared by hand: no host headers are used at compile time. */
extern int open(const char *path, int oflag, ...);
extern long write(int fd, const void *buf, unsigned long nbyte);
extern int close(int fd);
extern int access(const char *path, int mode);
extern char *getenv(const char *name);
extern int snprintf(char *str, unsigned long size, const char *format, ...);
extern int vsnprintf(char *str, unsigned long size, const char *format, __builtin_va_list ap);
extern long time(long *tloc);
extern char *strstr(const char *haystack, const char *needle);

/* Darwin constants, hardcoded because <fcntl.h> is not available. */
#define WA_O_WRONLY 0x0001
#define WA_O_APPEND 0x0008
#define WA_O_CREAT 0x0200
#define WA_F_OK 0

#define WA_MSG0(type, obj, name) ((type (*)(id_t, SEL_t))objc_msgSend)((obj), sel_registerName(name))
#define WA_MSG1(type, obj, name, arg1) ((type (*)(id_t, SEL_t, id_t))objc_msgSend)((obj), sel_registerName(name), (id_t)(arg1))

static int gLogFd = -1;

static void wa_log_open(void)
{
    if (gLogFd >= 0) return;

    gLogFd = open("/var/mobile/Library/Logs/AntiWAUpdate.log",
                  WA_O_WRONLY | WA_O_APPEND | WA_O_CREAT, 0644);
    if (gLogFd >= 0) return;

    const char *home = getenv("HOME");
    if (home == 0) return;

    char path[1024];
    snprintf(path, sizeof(path), "%s/Documents/AntiWAUpdate.log", home);
    gLogFd = open(path, WA_O_WRONLY | WA_O_APPEND | WA_O_CREAT, 0644);
}

static void wa_log(const char *fmt, ...)
{
    wa_log_open();
    if (gLogFd < 0) return;

    char line[1200];
    int n = snprintf(line, sizeof(line), "[%ld] ", time((long *)0));

    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof(line) - (unsigned long)n - 1, fmt, ap);
    __builtin_va_end(ap);

    if (n < (int)sizeof(line) - 1) {
        line[n++] = '\n';
        line[n] = 0;
    }
    write(gLogFd, line, (unsigned long)n);
}

static int wa_disabled(void)
{
    static int cached = -1;
    if (cached >= 0) return cached;

    int disabled = (access("/var/mobile/Documents/AntiWAUpdate.disabled", WA_F_OK) == 0);
    if (!disabled) {
        const char *home = getenv("HOME");
        if (home != 0) {
            char path[1024];
            snprintf(path, sizeof(path), "%s/Documents/AntiWAUpdate.disabled", home);
            disabled = (access(path, WA_F_OK) == 0);
        }
    }

    cached = disabled;
    if (disabled) wa_log("[init] disabled by AntiWAUpdate.disabled");
    return cached;
}

/* Narrow on purpose: WhatsApp carries hundreds of unrelated "...Update..."
   classes, so only version-gate related names count as an update UI. */
static int wa_name_is_update(const char *name)
{
    if (name == 0) return 0;

    static const char *const tokens[] = {
        "VersionUpgrade",
        "UpdateRequired",
        "ForceUpdate",
        "UpgradeScreen",
        "UpgradeViewController",
    };
    for (unsigned long i = 0; i < sizeof(tokens) / sizeof(tokens[0]); i++) {
        if (strstr(name, tokens[i]) != 0) return 1;
    }
    return 0;
}

static IMP_t gOrigPresent = 0;
static IMP_t gOrigAddSubview = 0;
static IMP_t gOrigInsertBelow = 0;
static IMP_t gOrigOpenURL = 0;

static void wa_hook_present(id_t self, SEL_t cmd, id_t vc, BOOL8 animated, id_t completion)
{
    if (vc != 0 && wa_name_is_update(object_getClassName(vc))) {
        wa_log("[block] presentViewController: %s", object_getClassName(vc));
        return;
    }
    ((void (*)(id_t, SEL_t, id_t, BOOL8, id_t))gOrigPresent)(self, cmd, vc, animated, completion);
}

static void wa_hook_add_subview(id_t self, SEL_t cmd, id_t view)
{
    if (view != 0 && wa_name_is_update(object_getClassName(view))) {
        ((void (*)(id_t, SEL_t, BOOL8))objc_msgSend)(view, sel_registerName("setHidden:"), (BOOL8)1);
        wa_log("[block] addSubview: %s", object_getClassName(view));
    }
    ((void (*)(id_t, SEL_t, id_t))gOrigAddSubview)(self, cmd, view);
}

static void wa_hook_insert_below(id_t self, SEL_t cmd, id_t view, id_t sibling)
{
    if (view != 0 && wa_name_is_update(object_getClassName(view))) {
        ((void (*)(id_t, SEL_t, BOOL8))objc_msgSend)(view, sel_registerName("setHidden:"), (BOOL8)1);
        wa_log("[block] insertSubview:belowSubview: %s", object_getClassName(view));
    }
    ((void (*)(id_t, SEL_t, id_t, id_t))gOrigInsertBelow)(self, cmd, view, sibling);
}

static void wa_hook_open_url(id_t self, SEL_t cmd, id_t url, id_t options, id_t completion)
{
    const char *string = 0;
    if (url != 0) {
        id_t absolute = WA_MSG0(id_t, url, "absoluteString");
        if (absolute != 0) string = WA_MSG0(const char *, absolute, "UTF8String");
    }

    if (string != 0 &&
        strstr(string, "itunes.apple.com") != 0 &&
        (strstr(string, "whatsapp") != 0 || strstr(string, "310633997") != 0)) {
        wa_log("[block] openURL: %s", string);
        return;
    }
    ((void (*)(id_t, SEL_t, id_t, id_t, id_t))gOrigOpenURL)(self, cmd, url, options, completion);
}

/* Primary target: the presenter that shows the "you must update" screen. */
static void wa_noop_upgrade_screen(id_t self, SEL_t cmd, id_t json, id_t vc, id_t userContext)
{
    (void)self; (void)cmd; (void)json; (void)vc; (void)userContext;
    wa_log("[block] version upgrade screen suppressed");
}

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
    method_setImplementation(method, replacement);
    if (original != 0) *original = previous;
    wa_log("[hook] %s installed", label);
}

static void wa_hook_version_upgrade(void)
{
    Class_t cls = (Class_t)objc_getClass("WAVersionUpgradePresenter");
    if (cls == 0) {
        wa_log("[wait] WAVersionUpgradePresenter not loaded yet");
        return;
    }
    wa_replace(cls,
               "presentVersionUpgradeScreenWithJsonResult:fromViewController:userContext:",
               (IMP_t)wa_noop_upgrade_screen, 0, "version upgrade screen");
}

__attribute__((constructor))
static void antiwa_init(void)
{
    if (wa_disabled()) return;

    wa_log("[init] AntiWAUpdate loaded");

    wa_replace((Class_t)objc_getClass("UIViewController"),
               "presentViewController:animated:completion:",
               (IMP_t)wa_hook_present, &gOrigPresent, "presentViewController");

    Class_t viewClass = (Class_t)objc_getClass("UIView");
    wa_replace(viewClass, "addSubview:",
               (IMP_t)wa_hook_add_subview, &gOrigAddSubview, "addSubview");
    wa_replace(viewClass, "insertSubview:belowSubview:",
               (IMP_t)wa_hook_insert_below, &gOrigInsertBelow, "insertSubview:belowSubview");

    wa_replace((Class_t)objc_getClass("UIApplication"),
               "openURL:options:completionHandler:",
               (IMP_t)wa_hook_open_url, &gOrigOpenURL, "openURL:options:");

    wa_hook_version_upgrade();

    wa_log("[init] done");
}