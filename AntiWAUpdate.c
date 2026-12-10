//
//  AntiWAUpdate.c
//  Suppress WhatsApp's "please update" gate screen and the App Store jump.
//
//  Freestanding Objective-C runtime code: no Foundation / UIKit / SDK headers,
//  so it builds on macOS and cross-builds to a Mach-O dylib on Linux too.
//  Only the public Objective-C runtime is used, so no CydiaSubstrate needed.
//
//  Target class (verified against WhatsApp 26.38.74 arm64):
//    WACustomBlockMessagePresenter
//      - responseContainsVersionUpgrade:
//      - presentVersionUpgradeScreenWithJsonResult:fromViewController:userContext:
//      - responseContainsCustomBlockMessage:
//      - presentCustomBlockScreenWithJsonResult:fromViewController:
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

    char line[1400];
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

static const char *wa_str(id_t obj)
{
    if (obj == 0) return 0;
    id_t ns = ((id_t (*)(id_t, SEL_t))objc_msgSend)(obj, sel_registerName("description"));
    if (ns == 0) return 0;
    return ((const char *(*)(id_t, SEL_t))objc_msgSend)(ns, sel_registerName("UTF8String"));
}

/* The gate payload is server JSON; treat it as an update gate when it talks
   about the OS version / app version / updating. */
static int wa_payload_is_update(const char *text)
{
    if (text == 0) return 0;

    static const char *const needles[] = {
        "iOS", "IOS", "ios_version", "iOSVersion",
        "update", "Update", "UPDATE",
        "upgrade", "Upgrade", "UPGRADE",
        "\xe6\x9b\xb4\xe6\x96\xb0",   /* geng xin: update */
        "\xe7\x89\x88\xe6\x9c\xac",   /* ban ben: version  */
        "\xe5\x8d\x87\xe7\xba\xa7",   /* sheng ji: upgrade */
    };
    for (unsigned long i = 0; i < sizeof(needles) / sizeof(needles[0]); i++) {
        if (strstr(text, needles[i]) != 0) return 1;
    }
    return 0;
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
static IMP_t gOrigOpenURL = 0;
static IMP_t gOrigPresentCustomBlock = 0;

static void wa_hook_present(id_t self, SEL_t cmd, id_t vc, BOOL8 animated, id_t completion)
{
    const char *name = (vc != 0) ? object_getClassName(vc) : 0;
    if (name != 0) wa_log("[present] %s", name);

    if (name != 0 && wa_name_is_update(name)) {
        wa_log("[block] presentViewController: %s", name);
        return;
    }
    ((void (*)(id_t, SEL_t, id_t, BOOL8, id_t))gOrigPresent)(self, cmd, vc, animated, completion);
}

static void wa_hook_open_url(id_t self, SEL_t cmd, id_t url, id_t options, id_t completion)
{
    const char *string = 0;
    if (url != 0) {
        id_t absolute = ((id_t (*)(id_t, SEL_t))objc_msgSend)(url, sel_registerName("absoluteString"));
        if (absolute != 0) {
            string = ((const char *(*)(id_t, SEL_t))objc_msgSend)(absolute, sel_registerName("UTF8String"));
        }
    }

    if (string != 0 &&
        strstr(string, "itunes.apple.com") != 0 &&
        (strstr(string, "whatsapp") != 0 || strstr(string, "310633997") != 0)) {
        wa_log("[block] openURL: %s", string);
        return;
    }
    ((void (*)(id_t, SEL_t, id_t, id_t, id_t))gOrigOpenURL)(self, cmd, url, options, completion);
}

/* --- WACustomBlockMessagePresenter hooks --------------------------------- */

static BOOL8 wa_hook_response_contains_upgrade(id_t self, SEL_t cmd, id_t response)
{
    (void)self; (void)cmd; (void)response;
    wa_log("[block] responseContainsVersionUpgrade: -> NO");
    return 0;
}

static void wa_hook_present_upgrade(id_t self, SEL_t cmd, id_t json, id_t vc, id_t userContext)
{
    (void)self; (void)cmd; (void)vc; (void)userContext;
    wa_log("[block] version upgrade screen suppressed: %s", wa_str(json));
}

static void wa_hook_present_custom_block(id_t self, SEL_t cmd, id_t json, id_t vc)
{
    const char *text = wa_str(json);
    if (wa_payload_is_update(text)) {
        wa_log("[block] custom block (update) suppressed: %s", text);
        return;
    }
    ((void (*)(id_t, SEL_t, id_t, id_t))gOrigPresentCustomBlock)(self, cmd, json, vc);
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

static void wa_hook_update_gate(void)
{
    Class_t cls = (Class_t)objc_getClass("WACustomBlockMessagePresenter");
    if (cls == 0) {
        wa_log("[skip] WACustomBlockMessagePresenter not found");
        return;
    }

    wa_replace(cls, "responseContainsVersionUpgrade:",
               (IMP_t)wa_hook_response_contains_upgrade, 0, "responseContainsVersionUpgrade");

    wa_replace(cls, "presentVersionUpgradeScreenWithJsonResult:fromViewController:userContext:",
               (IMP_t)wa_hook_present_upgrade, 0, "presentVersionUpgradeScreen");

    wa_replace(cls, "presentCustomBlockScreenWithJsonResult:fromViewController:",
               (IMP_t)wa_hook_present_custom_block, &gOrigPresentCustomBlock, "presentCustomBlockScreen");
}

__attribute__((constructor))
static void antiwa_init(void)
{
    if (wa_disabled()) return;

    wa_log("[init] AntiWAUpdate loaded");

    wa_replace((Class_t)objc_getClass("UIViewController"),
               "presentViewController:animated:completion:",
               (IMP_t)wa_hook_present, &gOrigPresent, "presentViewController");

    wa_replace((Class_t)objc_getClass("UIApplication"),
               "openURL:options:completionHandler:",
               (IMP_t)wa_hook_open_url, &gOrigOpenURL, "openURL:options:");

    wa_hook_update_gate();

    wa_log("[init] done");
}