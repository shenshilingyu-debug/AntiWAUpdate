# AntiWAUpdate

屏蔽 WhatsApp iOS 的版本更新提示与 App Store 跳转。

## 它做什么

落点已按 `WhatsApp 26.38.74` 的二进制核对过，实际承担版本门槛的是 `WACustomBlockMessagePresenter`（不是 `WAVersionUpgradePresenter`，那个名字在包里不存在）：

- `-responseContainsVersionUpgrade:` → 直接返回 `NO`，调用方认为这次响应里没有版本升级要求
- `-presentVersionUpgradeScreenWithJsonResult:fromViewController:userContext:` → 空实现，不弹「请更新 / iOS 版本过低」页
- `-presentCustomBlockScreenWithJsonResult:fromViewController:` → 只有 JSON 里出现 update / upgrade / version / iOS / 更新 / 版本 / 升级 这类字眼时才拦，避免把正常的账号封禁提示也吞掉
- 兜底：`presentViewController:animated:completion:` 里类名带 `ExpiredBuild` / `VersionUpgrade` / `UpdateRequired` / `ForceUpdate` / `UpgradeScreen` 的控制器不呈现
  - `WAExpiredBuildViewController`（Swift 类，模块 `WAExpiredBuildScreenMain`）就是那个「不再支持旧版 iOS」的拦截页，按类名直接不放行
- 兜底：指向 `itunes.apple.com` 且与 WhatsApp 相关的 `openURL:` 直接丢弃

只使用公开 Objective-C runtime，不依赖 CydiaSubstrate / libhooker，可用 TrollFools 之类工具注入。

## 它不做什么

不修改版本号，不绕过服务端版本门槛。如果服务端已判定该版本不再支持并限制收发消息，本插件只能阻止提示，不能让消息恢复。

## 安装

1. 取 workflow 产出的 `AntiWAUpdate.dylib`
2. 用 TrollFools 等注入器注入 `net.whatsapp.WhatsApp`
3. 重启 App

## 开关与日志

- 禁用：在 App 容器 `Documents/` 或 `/var/mobile/Documents/` 放一个空文件 `AntiWAUpdate.disabled`，重启 App 后整体不生效
- 日志会同时往下面四个位置写，能写哪个写哪个：
  1. `/var/mobile/Library/Logs/AntiWAUpdate.log`（越狱/可写共享目录）
  2. `<App 容器>/Documents/AntiWAUpdate.log`（Filza 里最常见的位置）
  3. `<App 容器>/tmp/AntiWAUpdate.log`
  4. `/tmp/AntiWAUpdate.log`
- 同时会在 `<App 容器>/Documents/` 写一个 `AntiWAUpdate.loaded`。**这个文件存在，就说明 dylib 被加载过；四个日志一个都没有、`AntiWAUpdate.loaded` 也没有，就说明插件根本没进进程，是注入问题而不是 hook 问题。**

App 容器路径形如 `/var/mobile/Containers/Data/Application/<一串 UUID>/`。Filza 里直接搜 `AntiWAUpdate.log` 或 `AntiWAUpdate.loaded` 最快。

日志里能看到每次命中：

```
[init] AntiWAUpdate v3 loaded
[hook] presentViewController installed
[hook] responseContainsVersionUpgrade installed
[present] SomeViewController
[block] responseContainsVersionUpgrade: -> NO
[gate] label text: WhatsApp 不再支持旧版 iOS
```

## 构建

源码是无 SDK 依赖的 freestanding 实现（只用公开 ObjC runtime 与手写 libc 声明），所以本机 Linux 就能直出 iOS 的 arm64 dylib，不用等 macOS：

```bash
sudo apt-get install -y clang lld   # 一次性
./build.sh                          # 秒级出包
```

产物 66 KB，`LC_ID_DYLIB = @executable_path/AntiWAUpdate.dylib`，`minos 15.1`，构造器走 `__mod_init_func`，导入符号只有 libSystem/libobjc 的常规项。

备用流水线（GitHub Actions）：

- `macOS arm64`：`macos-15` runner，clang 直编（该 runner 目前长期排队，可能很久不出包）
- `Linux cross-compile (Mach-O)`：`ubuntu-latest` + clang/lld 直接交叉编译出 arm64 Mach-O dylib，秒级出包，日常用这条

产物 install_name 为 `@executable_path/AntiWAUpdate.dylib`，未做 ldid 签名（TrollFools 等注入器在注入时会整体重签，无需预签）。