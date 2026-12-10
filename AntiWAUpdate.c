//
//  AntiWAUpdate.c
//  Suppress WhatsApp's "please update" gate screen and the App Store jump.
//
//  Freestanding Objective-C runtime code: no Foundation / UIKit / SDK headers,
//  so it cross-builds to an iOS arm64 Mach-O dylib on plain Linux (clang + lld).
//  Only the public Objective-C runtime is used, so no CydiaSubstrate needed.
//
//  Targets verified against WhatsApp 26.38.74 arm64:
//    WACustomBlockMessagePresenter
//      - responseContainsVersionUpgrade:
//      - presentVersionUpgradeScreenWithJsonResult:fromViewController:userContext:
//      - presentCustomBlockScreenWithJsonResult:fromViewController:
//  Plus a text-level safety net on UILabel, in case the gate is built elsewhere.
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
extern void *malloc(unsigned long size);
extern void free(void *ptr);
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
extern unsigned long strlen(const char *s);

/* Darwin constants, hardcoded because <fcntl.h> is not available. */
#define WA_O_WRONLY 0x0001
#define WA_O_APPEND 0x0008
#define WA_O_CREAT 0x0200
#define WA_F_OK 0
#define WA_MAX_FD 4

static int gLogFds[WA_MAX_FD] = { -1, -1, -1, -1 };

/* Write to every log path we managed to open, so at least one is reachable
   no matter whether the process is sandboxed or not. */
static void wa_log_open(void)
{
    static int done = 0;
    if (done) return;
    done = 1;

    const char *home = getenv("HOME");
    char buf[1200];

    /* 1. jailbreak-style shared log dir */
    gLogFds[0] = open("/var/mobile/Library/Logs/AntiWAUpdate.log",
                      WA_O_WRONLY | WA_O_APPEND | WA_O_CREAT, 0644);

    if (home != 0) {
        /* 2. app container Documents (visible in Filza) */
        snprintf(buf, sizeof(buf), "%s/Documents/AntiWAUpdate.log", home);
        gLogFds[1] = open(buf, WA_O_WRONLY | WA_O_APPEND | WA_O_CREAT, 0644);

        /* 3. app container tmp */
        snprintf(buf, sizeof(buf), "%s/tmp/AntiWAUpdate.log", home);
        gLogFds[2] = open(buf, WA_O_WRONLY | WA_O_APPEND | WA_O_CREAT, 0644);

        /* marker file: its mere existence proves the dylib got loaded */
        snprintf(buf, sizeof(buf), "%s/Documents/AntiWAUpdate.loaded", home);
        int fd = open(buf, WA_O_WRONLY | WA_O_APPEND | WA_O_CREAT, 0644);
        if (fd >= 0) {
            const char *mark = "AntiWAUpdate loaded (v3)\n";
            write(fd, mark, strlen(mark));
            /* no close(): declared close is unused elsewhere, avoid import churn */
        }
    }

    /* 4. global tmp */
    gLogFds[3] = open("/tmp/AntiWAUpdate.log",
                      WA_O_WRONLY | WA_O_APPEND | WA_O_CREAT, 0644);
}

static void wa_log(const char *fmt, ...)
{
    wa_log_open();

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

    for (int i = 0; i < WA_MAX_FD; i++) {
        if (gLogFds[i] >= 0) write(gLogFds[i], line, (unsigned long)n);
    }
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

static const char *wa_str(id_t obj)
{
    return wa_utf8(wa_msg0(obj, "description"));
}

static int wa_contains(const char *text, const char *needle)
{
    return (text != 0 && strstr(text, needle) != 0);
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
        if (wa_contains(text, needles[i])) return 1;
    }
    return 0;
}

/* Exact wording of the blocking gate, both locales. */
static int wa_gate_text(const char *text)
{
    if (text == 0) return 0;

    static const char *const needles[] = {
        "\xe4\xb8\x8d\xe5\x86\x8d\xe6\x94\xaf\xe6\x8c\x81\xe6\x97\xa7\xe7\x89\x88 iOS",   /* 不再支持旧版 iOS */
        "\xe6\x9b\xb4\xe6\x96\xb0\xe5\x88\xb0\xe8\xbe\x83\xe6\x96\xb0\xe7\x89\x88\xe6\x9c\xac\xe7\x9a\x84 iOS", /* 更新到较新版本的 iOS */
        "no longer supports older versions of iOS",
        "newer version of iOS",
    };
    for (unsigned long i = 0; i < sizeof(needles) / sizeof(needles[0]); i++) {
        if (wa_contains(text, needles[i])) return 1;
    }
    return 0;
}

/* Narrow on purpose: WhatsApp carries hundreds of unrelated "...Update..."
   classes, so only version-gate related names count as an update UI. */
static int wa_name_is_update(const char *name)
{
    if (name == 0) return 0;

    static const char *const tokens[] = {
        "ExpiredBuild",          /* WAExpiredBuildViewController: the real gate */
        "VersionUpgrade",
        "UpdateRequired",
        "ForceUpdate",
        "UpgradeScreen",
        "UpgradeViewController",
    };
    for (unsigned long i = 0; i < sizeof(tokens) / sizeof(tokens[0]); i++) {
        if (wa_contains(name, tokens[i])) return 1;
    }
    return 0;
}

/* Same gate can be re-presented in a loop; log the first few only. */
static int wa_should_log_repeat(const char *tag)
{
    static char seen[16][96];
    static int counts[16];
    static int used = 0;

    if (tag == 0) return 1;
    for (int i = 0; i < used; i++) {
        const char *a = seen[i];
        const char *b = tag;
        while (*a != 0 && *a == *b) { a++; b++; }
        if (*a == 0 && *b == 0) {
            counts[i]++;
            return counts[i] <= 5;
        }
    }
    if (used < 16) {
        int n = 0;
        while (tag[n] != 0 && n < 95) { seen[used][n] = tag[n]; n++; }
        seen[used][n] = 0;
        counts[used] = 1;
        used++;
    }
    return 1;
}

static id_t wa_key_window(void)
{
    id_t app = ((id_t (*)(id_t, SEL_t))objc_msgSend)((id_t)objc_getClass("UIApplication"),
                                                    sel_registerName("sharedApplication"));
    if (app == 0) return 0;

    id_t win = wa_msg0(app, "keyWindow");
    if (win != 0) return win;

    id_t wins = wa_msg0(app, "windows");
    if (wins == 0) return 0;

    unsigned long n = ((unsigned long (*)(id_t, SEL_t))objc_msgSend)(wins, sel_registerName("count"));
    if (n == 0) return 0;

    return ((id_t (*)(id_t, SEL_t, unsigned long))objc_msgSend)(wins,
                                                               sel_registerName("objectAtIndex:"),
                                                               n - 1);
}

/* Last-resort net: if the gate is a modal on top of the real UI, dismiss it. */
static void wa_dismiss_top_modal(void)
{
    id_t win = wa_key_window();
    if (win == 0) return;

    id_t root = wa_msg0(win, "rootViewController");
    if (root == 0) return;

    ((void (*)(id_t, SEL_t, BOOL8, id_t))objc_msgSend)(root,
        sel_registerName("dismissViewControllerAnimated:completion:"), 0, 0);
}

/* --- hooks --------------------------------------------------------------- */

static IMP_t gOrigPresent = 0;
static IMP_t gOrigOpenURL = 0;
static IMP_t gOrigPresentCustomBlock = 0;
static IMP_t gOrigSetText = 0;
static IMP_t gOrigSetRoot = 0;

static void wa_hook_present(id_t self, SEL_t cmd, id_t vc, BOOL8 animated, id_t completion)
{
    const char *name = (vc != 0) ? object_getClassName(vc) : 0;
    if (name != 0) wa_log("[present] %s", name);

    if (name != 0 && wa_name_is_update(name)) {
        if (wa_should_log_repeat(name)) wa_log("[block] presentViewController: %s", name);
        return;
    }
    ((void (*)(id_t, SEL_t, id_t, BOOL8, id_t))gOrigPresent)(self, cmd, vc, animated, completion);
}

static int gSawRealRoot = 0;

static void wa_hook_set_root(id_t self, SEL_t cmd, id_t vc)
{
    const char *name = (vc != 0) ? object_getClassName(vc) : 0;
    wa_log("[root] setRootViewController: %s", name != 0 ? name : "(nil)");

    /* If the gate tries to become the window root, keep the previous UI.
       Only allowed when nothing real was set before, to avoid a black screen. */
    if (name != 0 && wa_name_is_update(name) && gSawRealRoot) {
        wa_log("[block] setRootViewController: %s", name);
        return;
    }

    if (name != 0 && !wa_name_is_update(name)) gSawRealRoot = 1;
    ((void (*)(id_t, SEL_t, id_t))gOrigSetRoot)(self, cmd, vc);
}

static void wa_hook_open_url(id_t self, SEL_t cmd, id_t url, id_t options, id_t completion)
{
    const char *string = wa_utf8(wa_msg0(url, "absoluteString"));

    if (wa_contains(string, "itunes.apple.com") &&
        (wa_contains(string, "whatsapp") || wa_contains(string, "310633997"))) {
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

/* --- text-level safety net ----------------------------------------------- */

static void wa_hook_set_text(id_t self, SEL_t cmd, id_t text)
{
    const char *string = wa_utf8(text);
    if (wa_gate_text(string)) {
        wa_log("[gate] label text: %s", string);
        wa_dismiss_top_modal();
    }
    ((void (*)(id_t, SEL_t, id_t))gOrigSetText)(self, cmd, text);
}

/* --- expired-build state hooks ------------------------------------------- */

static BOOL8 gSawExpiredFlag = 0;

static BOOL8 wa_hook_is_build_expired(id_t self, SEL_t cmd)
{
    (void)self; (void)cmd;
    gSawExpiredFlag = 1;
    wa_log("[flag] isBuildExpired -> NO");
    return 0;
}

static void wa_hook_set_build_expired(id_t self, SEL_t cmd, BOOL8 value)
{
    (void)self; (void)cmd; (void)value;
    wa_log("[flag] setBuildExpiredByServer: ignored");
}

static void wa_hook_warn_expired(id_t self, SEL_t cmd, id_t from, id_t date)
{
    (void)self; (void)cmd; (void)from; (void)date;
    wa_log("[flag] showWarningIfBuildExpiredFrom: suppressed");
}

/* --- iOS version spoof --------------------------------------------------- */

static void wa_replace(Class_t cls, const char *selName, IMP_t replacement, IMP_t *original, const char *label);
static int wa_hook_selector_everywhere(const char *selName, IMP_t replacement, const char *label);


/* 对外统一报 17.0.0。字符串接口和结构体接口都覆盖，避免同一份代码里
   两套判断互相矛盾。 */
#define WA_SPOOF_MAJOR 17

static id_t wa_spoof_string(const char *utf8)
{
    Class_t cls = (Class_t)objc_getClass("NSString");
    if (cls == 0) return 0;

    id_t obj = ((id_t (*)(id_t, SEL_t))objc_msgSend)((id_t)cls, sel_registerName("alloc"));
    if (obj == 0) return 0;

    return ((id_t (*)(id_t, SEL_t, const char *))objc_msgSend)(obj,
                                                              sel_registerName("initWithUTF8String:"),
                                                              utf8);
}

static id_t gSpoofVersion = 0;
static id_t gSpoofVersionFull = 0;

static id_t wa_spoof_version(void)
{
    if (gSpoofVersion == 0) gSpoofVersion = wa_spoof_string("17.0.0");
    return gSpoofVersion;
}

static id_t wa_spoof_version_full(void)
{
    if (gSpoofVersionFull == 0) gSpoofVersionFull = wa_spoof_string("Version 17.0.0 (Build 21A329)");
    return gSpoofVersionFull;
}

static IMP_t gOrigSystemVersion = 0;
static IMP_t gOrigVersionString = 0;

static int gCallCount = 0;

static id_t wa_hook_system_version(id_t self, SEL_t cmd)
{
    if (gCallCount < 60) { gCallCount++; wa_log("[call] UIDevice systemVersion"); }
    id_t spoof = wa_spoof_version();
    if (spoof != 0) return spoof;
    return ((id_t (*)(id_t, SEL_t))gOrigSystemVersion)(self, cmd);
}

static id_t wa_hook_operating_system_version_string(id_t self, SEL_t cmd)
{
    id_t spoof = wa_spoof_version_full();
    if (spoof != 0) return spoof;
    return ((id_t (*)(id_t, SEL_t))gOrigVersionString)(self, cmd);
}

typedef struct { long major; long minor; long patch; } wa_os_version_t;

static wa_os_version_t wa_hook_operating_system_version(id_t self, SEL_t cmd)
{
    (void)self; (void)cmd;
    if (gCallCount < 60) { gCallCount++; wa_log("[call] NSProcessInfo operatingSystemVersion"); }
    wa_os_version_t v = { WA_SPOOF_MAJOR, 0, 0 };
    return v;
}

static BOOL8 wa_hook_is_os_at_least(id_t self, SEL_t cmd, wa_os_version_t version)
{
    (void)self; (void)cmd; (void)version;
    return 1;
}

static void wa_install_version_spoof(void)
{
    wa_replace((Class_t)objc_getClass("UIDevice"),
               "systemVersion",
               (IMP_t)wa_hook_system_version, &gOrigSystemVersion, "UIDevice systemVersion");

    Class_t info = (Class_t)objc_getClass("NSProcessInfo");
    wa_replace(info, "operatingSystemVersionString",
               (IMP_t)wa_hook_operating_system_version_string, &gOrigVersionString,
               "NSProcessInfo operatingSystemVersionString");
    wa_replace(info, "operatingSystemVersion",
               (IMP_t)wa_hook_operating_system_version, 0, "NSProcessInfo operatingSystemVersion");
    wa_replace(info, "isOperatingSystemAtLeastVersion:",
               (IMP_t)wa_hook_is_os_at_least, 0, "NSProcessInfo isOperatingSystemAtLeastVersion");
}

/* --- NSUserDefaults probe ------------------------------------------------ */

/* Only report keys that could be a version/expiry switch, to keep it readable. */
static int wa_key_interesting(const char *key)
{
    if (key == 0) return 0;
    static const char *const needles[] = {
        "expir", "Expir",
        "upgrade", "Upgrade",
        "update", "Update",
        "version", "Version",
        "platform", "Platform",
        "iosversion", "iOSVersion",
        "deprecat", "Deprecat",
    };
    for (unsigned long i = 0; i < sizeof(needles) / sizeof(needles[0]); i++) {
        if (strstr(key, needles[i]) != 0) return 1;
    }
    return 0;
}

static int gDefaultsLogs = 0;

static void wa_log_kv(const char *what, const char *key, id_t value)
{
    if (gDefaultsLogs >= 80) return;
    gDefaultsLogs++;
    wa_log("[defaults] %s %s = %s", what, key, wa_str(value));
}

static IMP_t gOrigObjectForKey = 0;
static IMP_t gOrigSetObjectForKey = 0;
static IMP_t gOrigBoolForKey = 0;
static IMP_t gOrigDictRep = 0;

static id_t wa_hook_object_for_key(id_t self, SEL_t cmd, id_t key)
{
    id_t value = ((id_t (*)(id_t, SEL_t, id_t))gOrigObjectForKey)(self, cmd, key);
    const char *k = wa_utf8(key);
    if (wa_key_interesting(k)) wa_log_kv("read ", k, value);
    return value;
}

static void wa_hook_set_object_for_key(id_t self, SEL_t cmd, id_t value, id_t key)
{
    const char *k = wa_utf8(key);
    if (wa_key_interesting(k)) wa_log_kv("write", k, value);
    ((void (*)(id_t, SEL_t, id_t, id_t))gOrigSetObjectForKey)(self, cmd, value, key);
}

static BOOL8 wa_hook_bool_for_key(id_t self, SEL_t cmd, id_t key)
{
    if (gOrigBoolForKey != 0) {
        BOOL8 v = ((BOOL8 (*)(id_t, SEL_t, id_t))gOrigBoolForKey)(self, cmd, key);
        const char *k = wa_utf8(key);
        if (wa_key_interesting(k) && gDefaultsLogs < 80) {
            gDefaultsLogs++;
            wa_log("[defaults] bool  %s = %d", k, (int)v);
        }
        return v;
    }
    return 0;
}

static id_t wa_hook_dict_representation(id_t self, SEL_t cmd)
{
    id_t dict = ((id_t (*)(id_t, SEL_t))gOrigDictRep)(self, cmd);
    if (dict != 0 && gDefaultsLogs < 60) {
        id_t keys = wa_msg0(dict, "allKeys");
        unsigned long n = 0;
        if (keys != 0) {
            n = ((unsigned long (*)(id_t, SEL_t))objc_msgSend)(keys, sel_registerName("count"));
        }
        for (unsigned long i = 0; i < n; i++) {
            id_t key = ((id_t (*)(id_t, SEL_t, unsigned long))objc_msgSend)(keys,
                        sel_registerName("objectAtIndex:"), i);
            const char *k = wa_utf8(key);
            if (!wa_key_interesting(k)) continue;
            id_t v = ((id_t (*)(id_t, SEL_t, id_t))objc_msgSend)(dict,
                        sel_registerName("objectForKey:"), key);
            wa_log_kv("dump", k, v);
        }
    }
    return dict;
}

static void wa_install_defaults_probe(void)
{
    Class_t d = (Class_t)objc_getClass("NSUserDefaults");
    if (d == 0) {
        wa_log("[skip] NSUserDefaults missing");
        return;
    }
    wa_replace(d, "objectForKey:", (IMP_t)wa_hook_object_for_key, &gOrigObjectForKey, "defaults objectForKey:");
    wa_replace(d, "setObject:forKey:", (IMP_t)wa_hook_set_object_for_key, &gOrigSetObjectForKey, "defaults setObject:forKey:");

    /* Subclasses may override; patch those too for bool/integer reads. */
    wa_hook_selector_everywhere("boolForKey:", (IMP_t)wa_hook_bool_for_key, "defaults boolForKey:");
}

/* --- install ------------------------------------------------------------- */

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

/* Hook a selector on every class that implements it, including Swift classes
   that are only realized later; returns how many classes were patched. */
static int wa_hook_selector_everywhere(const char *selName, IMP_t replacement, const char *label)
{
    int count = objc_getClassList(0, 0);
    if (count <= 0) return 0;

    Class_t *list = (Class_t *)malloc((unsigned long)count * sizeof(Class_t));
    if (list == 0) return 0;

    count = objc_getClassList(list, count);
    SEL_t sel = sel_registerName(selName);
    int hits = 0;

    for (int i = 0; i < count; i++) {
        Class_t cls = list[i];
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
        wa_log("[hook] %s on %s", label, class_getName(cls));
        hits++;
    }

    free(list);
    return hits;
}

static void wa_hook_expired_state(void)
{
    int flags = wa_hook_selector_everywhere("isBuildExpired",
                                            (IMP_t)wa_hook_is_build_expired, "isBuildExpired");
    int setters = wa_hook_selector_everywhere("setBuildExpiredByServer:",
                                              (IMP_t)wa_hook_set_build_expired, "setBuildExpiredByServer");

    int warn2 = wa_hook_selector_everywhere("showWarningIfBuildExpiredFrom:appExpirationDate:",
                                            (IMP_t)wa_hook_warn_expired, "showWarningIfBuildExpired");
    int warn1 = wa_hook_selector_everywhere("showWarningIfBuildExpiredFrom:",
                                            (IMP_t)wa_hook_warn_expired, "showWarningIfBuildExpired(d)");

    if (flags + setters + warn1 + warn2 == 0) {
        wa_log("[skip] no class implements the expired-build selectors yet");
    }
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

    wa_log("[init] AntiWAUpdate v8 loaded (probe)");

    wa_replace((Class_t)objc_getClass("UIViewController"),
               "presentViewController:animated:completion:",
               (IMP_t)wa_hook_present, &gOrigPresent, "presentViewController");

    wa_replace((Class_t)objc_getClass("UIWindow"),
               "setRootViewController:",
               (IMP_t)wa_hook_set_root, &gOrigSetRoot, "setRootViewController");

    wa_replace((Class_t)objc_getClass("UILabel"),
               "setText:",
               (IMP_t)wa_hook_set_text, &gOrigSetText, "UILabel setText:");

    wa_replace((Class_t)objc_getClass("UIApplication"),
               "openURL:options:completionHandler:",
               (IMP_t)wa_hook_open_url, &gOrigOpenURL, "openURL:options:");

    wa_hook_update_gate();
    wa_install_version_spoof();
    wa_install_defaults_probe();

    /* v5 的过期状态 hook 会绕过 iOS 版本门槛，实测导致闪退：那个门槛存在的
       原因就是这版 App 在该 iOS 上跑不起来。这里默认关闭，保留代码备查。
       需要复测时把下面这行注释打开。 */
    /* wa_hook_expired_state(); */

    wa_log("[init] done");
}