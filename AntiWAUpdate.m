//
//  AntiWAUpdate.m
//  Suppress WhatsApp's "please update" screen and its App Store jump.
//
//  Loaded through TrollFools style injection into WhatsApp.app. Uses only the
//  public Objective-C runtime, so no CydiaSubstrate / libhooker is required.
//

#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>
#import <objc/runtime.h>
#import <objc/message.h>
#import <unistd.h>
#import <fcntl.h>
#import <stdarg.h>
#import <string.h>
#import <sys/stat.h>

static const char *kLogPath = "/var/mobile/Library/Logs/AntiWAUpdate.log";
static const char *kDisabledPath = "/var/mobile/Documents/AntiWAUpdate.disabled";

#pragma mark - Logging

static int gLogFd = -1;

static void wa_log_open(void)
{
    if (gLogFd >= 0) return;

    gLogFd = open(kLogPath, O_WRONLY | O_APPEND | O_CREAT, 0644);
    if (gLogFd >= 0) return;

    // Sandboxed install: fall back to the app container.
    const char *home = getenv("HOME");
    if (!home) return;

    char path[1024];
    snprintf(path, sizeof(path), "%s/Documents/AntiWAUpdate.log", home);
    gLogFd = open(path, O_WRONLY | O_APPEND | O_CREAT, 0644);
}

static void wa_log(const char *fmt, ...)
{
    wa_log_open();
    if (gLogFd < 0) return;

    char line[1200];
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);

    int n = snprintf(line, sizeof(line), "%04d-%02d-%02d %02d:%02d:%02d ",
                     tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                     tmv.tm_hour, tmv.tm_min, tmv.tm_sec);

    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof(line) - (size_t)n - 1, fmt, ap);
    va_end(ap);

    if (n < (int)sizeof(line) - 1) {
        line[n++] = '\n';
        line[n] = '\0';
    }
    write(gLogFd, line, (size_t)n);
}

#pragma mark - Kill switch

static BOOL wa_disabled(void)
{
    static int cached = -1;
    if (cached >= 0) return cached == 1;

    BOOL disabled = (access(kDisabledPath, F_OK) == 0);
    if (!disabled) {
        const char *home = getenv("HOME");
        if (home) {
            char path[1024];
            snprintf(path, sizeof(path), "%s/Documents/AntiWAUpdate.disabled", home);
            disabled = (access(path, F_OK) == 0);
        }
    }

    cached = disabled ? 1 : 0;
    if (disabled) wa_log("[init] disabled by AntiWAUpdate.disabled");
    return disabled;
}

#pragma mark - Name matching

/// Deliberately narrow: WhatsApp has hundreds of unrelated "…Update…" classes,
/// so only version-gate related names are treated as an update UI.
static BOOL wa_name_is_update(NSString *name)
{
    if (name.length == 0) return NO;

    static NSString * const tokens[] = {
        @"VersionUpgrade",
        @"UpdateRequired",
        @"ForceUpdate",
        @"UpgradeScreen",
        @"UpgradeViewController",
    };
    for (size_t i = 0; i < sizeof(tokens) / sizeof(tokens[0]); i++) {
        if ([name rangeOfString:tokens[i]].location != NSNotFound) return YES;
    }
    return NO;
}

static BOOL wa_view_belongs_to_update_ui(UIView *view)
{
    id node = view;
    int depth = 0;
    while (node && depth < 12) {
        if ([node isKindOfClass:[UIViewController class]]) {
            NSString *name = NSStringFromClass([(UIViewController *)node class]);
            if (wa_name_is_update(name)) {
                wa_log("[match] controller: %s", name.UTF8String);
                return YES;
            }
        }
        node = [node nextResponder];
        depth++;
    }
    return NO;
}

#pragma mark - Hooks

static IMP gOrigPresent = NULL;
static IMP gOrigAddSubview = NULL;
static IMP gOrigInsertBelow = NULL;
static IMP gOrigOpenURL = NULL;

static void wa_hook_present(id self, SEL _cmd, UIViewController *vc, BOOL animated, void (^completion)(void))
{
    if (vc) {
        NSString *name = NSStringFromClass([vc class]);
        if (wa_name_is_update(name)) {
            wa_log("[block] presentViewController: %s", name.UTF8String);
            if (completion) completion();
            return;
        }
    }
    ((void (*)(id, SEL, UIViewController *, BOOL, void (^)(void)))gOrigPresent)(self, _cmd, vc, animated, completion);
}

static void wa_hook_addSubview(id self, SEL _cmd, UIView *view)
{
    if (view && wa_view_belongs_to_update_ui(view)) {
        [view setHidden:YES];
        wa_log("[block] addSubview: hidden");
    }
    ((void (*)(id, SEL, UIView *))gOrigAddSubview)(self, _cmd, view);
}

static void wa_hook_insert_below(id self, SEL _cmd, UIView *view, UIView *sibling)
{
    if (view && wa_view_belongs_to_update_ui(view)) {
        [view setHidden:YES];
        wa_log("[block] insertSubview:belowSubview: hidden");
    }
    ((void (*)(id, SEL, UIView *, UIView *))gOrigInsertBelow)(self, _cmd, view, sibling);
}

static void wa_hook_open_url(id self, SEL _cmd, NSURL *url, NSDictionary *options, void (^completion)(BOOL))
{
    NSString *string = [url absoluteString];
    if (string.length > 0 &&
        [string rangeOfString:@"itunes.apple.com"].location != NSNotFound &&
        ([string rangeOfString:@"whatsapp"].location != NSNotFound ||
         [string rangeOfString:@"310633997"].location != NSNotFound)) {
        wa_log("[block] openURL: %s", string.UTF8String);
        if (completion) completion(NO);
        return;
    }
    ((void (*)(id, SEL, NSURL *, NSDictionary *, void (^)(BOOL)))gOrigOpenURL)(self, _cmd, url, options, completion);
}

static void wa_replace_method(Class cls, SEL sel, IMP replacement, IMP *originalOut, const char *label)
{
    if (!cls) {
        wa_log("[skip] %s: class missing", label);
        return;
    }
    Method method = class_getInstanceMethod(cls, sel);
    if (!method) {
        wa_log("[skip] %s: selector missing", label);
        return;
    }
    IMP original = method_getImplementation(method);
    method_setImplementation(method, replacement);
    if (originalOut) *originalOut = original;
    wa_log("[hook] %s installed", label);
}

static void wa_hook_version_upgrade_presenter(void)
{
    Class cls = objc_getClass("WAVersionUpgradePresenter");
    if (!cls) {
        wa_log("[wait] WAVersionUpgradePresenter not loaded yet");
        return;
    }

    SEL sel = sel_registerName("presentVersionUpgradeScreenWithJsonResult:fromViewController:userContext:");
    Method method = class_getInstanceMethod(cls, sel);
    if (!method) {
        wa_log("[skip] version upgrade screen selector missing");
        return;
    }

    IMP noop = imp_implementationWithBlock(^(id _self, id json, id vc, id context) {
        wa_log("[block] version upgrade screen suppressed");
    });
    method_setImplementation(method, noop);
    wa_log("[hook] version upgrade screen installed");
}

static void wa_install_global_hooks(void)
{
    Class vcClass = [UIViewController class];
    wa_replace_method(vcClass, sel_registerName("presentViewController:animated:completion:"),
                      (IMP)wa_hook_present, &gOrigPresent, "presentViewController");

    Class viewClass = [UIView class];
    wa_replace_method(viewClass, sel_registerName("addSubview:"),
                      (IMP)wa_hook_addSubview, &gOrigAddSubview, "addSubview");
    wa_replace_method(viewClass, sel_registerName("insertSubview:belowSubview:"),
                      (IMP)wa_hook_insert_below, &gOrigInsertBelow, "insertSubview:belowSubview");

    Class appClass = [UIApplication class];
    wa_replace_method(appClass, sel_registerName("openURL:options:completionHandler:"),
                      (IMP)wa_hook_open_url, &gOrigOpenURL, "openURL:options:");
}

__attribute__((constructor))
static void antiwa_init(void)
{
    if (wa_disabled()) return;

    wa_log("[init] AntiWAUpdate loaded");

    wa_install_global_hooks();
    wa_hook_version_upgrade_presenter();

    // The presenter may be realised later; retry a few times without polling forever.
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(2 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        wa_hook_version_upgrade_presenter();
    });
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(6 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        wa_hook_version_upgrade_presenter();
    });

    wa_log("[init] done");
}