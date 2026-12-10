# AntiWAUpdate

屏蔽 WhatsApp iOS 的版本更新提示与 App Store 跳转。

## 它做什么

落点已按 `WhatsApp 26.38.74` 的二进制核对过，实际承担版本门槛的是 `WACustomBlockMessagePresenter`（不是 `WAVersionUpgradePresenter`，那个名字在包里不存在）：

- `-responseContainsVersionUpgrade:` → 直接返回 `NO`，调用方认为这次响应里没有版本升级要求
- `-presentVersionUpgradeScreenWithJsonResult:fromViewController:userContext:` → 空实现，不弹「请更新 / iOS 版本过低」页
- `-presentCustomBlockScreenWithJsonResult:fromViewController:` → 只有 JSON 里出现 update / upgrade / version / iOS / 更新 / 版本 / 升级 这类字眼时才拦，避免把正常的账号封禁提示也吞掉
- 兜底：`presentViewController:animated:completion:` 里类名带 `VersionUpgrade` / `UpdateRequired` / `ForceUpdate` / `UpgradeScreen` 的控制器不呈现
- 兜底：指向 `itunes.apple.com` 且与 WhatsApp 相关的 `openURL:` 直接丢弃

只使用公开 Objective-C runtime，不依赖 CydiaSubstrate / libhooker，可用 TrollFools 之类工具注入。

## 它不做什么

不修改版本号，不绕过服务端版本门槛。如果服务端已判定该版本不再支持并限制收发消息，本插件只能阻止提示，不能让消息恢复。

## 安装

1. 取 workflow 产出的 `AntiWAUpdate.dylib`
2. 用 TrollFools 等注入器注入 `net.whatsapp.WhatsApp`
3. 重启 App

## 开关与日志

- 禁用：在 `/var/mobile/Documents/` 或 App 沙盒 `Documents/` 放一个空文件 `AntiWAUpdate.disabled`，重启 App 后整体不生效
- 日志：`/var/mobile/Library/Logs/AntiWAUpdate.log`，沙盒内不可写时回落到 `Documents/AntiWAUpdate.log`

日志里能看到每次命中：

```
[init] AntiWAUpdate loaded
[hook] presentViewController installed
[hook] version upgrade screen installed
[block] version upgrade screen suppressed
```

如果日志里只有 `[wait] WAVersionUpgradePresenter not loaded yet` 而没有任何 `[block]`，说明落点需要调整，把日志发出来。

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