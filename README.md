# SizeMB — 让 Windows 10 资源管理器的「大小」列自动显示 KB / MB / GB

Windows 10 的资源管理器「大小」列永远按 KB 显示：一个 2 GB 的文件写成 `2,097,152 KB`，大文件夹整列都是七八位数，很难一眼看出多大。系统设置里没有开关可改，微软直到 Windows 11 才在系统更新（KB5101684，24H2 26100.8973+ / 25H2 26200.8973+）里加入自动换算。

**SizeMB 把 Windows 10 的原生「大小」列直接变成自动换算的显示**，不改文件、不改系统文件，效果对比见 [docs/preview.svg](docs/preview.svg)：

![preview](docs/preview.svg)

| 实际字节数 | Windows 10 原生 | 安装 SizeMB 后 |
| --- | --- | --- |
| 5,242,880 | 5,120 KB | 5.00 MB |
| 268,435,456 | 262,144 KB | 256 MB |
| 819,200 | 800 KB | 800 KB |
| ≥ 1 GB | N,NNN,NNN KB | x.xx GB |

单位换算直接调用系统自带的 `shlwapi!StrFormatByteSizeW`，所以显示格式（小数位、单位、本地化）与 Windows 11 的新行为一致。

## 安装

1. 下载本仓库（`Code` → `Download ZIP`）并解压；或直接到 [Releases](../../releases/latest) 页面下载 `install.cmd`（想离线安装就再下载 `sizemb.dll`，两个文件放同一文件夹）。
2. 右键 **`install.cmd`** → **以管理员身份运行**。
3. 脚本会自动从 [Releases](../../releases/latest) 下载预编译的 `sizemb.dll`（仓库内不存二进制，由 GitHub Actions 从源码编译发布，可自行核对源码），然后：结束并重启资源管理器 → 把 `sizemb.dll` 复制到 `C:\Program Files\SizeMB\` → 写入注册表 → 启动资源管理器。
4. 打开任意文件夹（详细信息视图），「大小」列即显示 `1.80 MB`、`561 KB` 这样的值。新开的窗口若仍显示 KB，按一次 F5 或等 1 秒。

脚本末尾的“按任意键继续”在脚本化部署时可用环境变量 `SIZEMB_NOPAUSE=1` 跳过。无法联网时，先用 `build.cmd` 从源码生成 `dist\sizemb.dll`，安装脚本会优先使用它。

要求：**Windows 10 x64**（22H2 build 19045 实机验证通过），不需要安装 Windhawk 或任何运行库。

## 卸载

右键 **`uninstall.cmd`** → **以管理员身份运行**。删除两个 HKLM 注册表项、`HKCU\Software\SizeMB`、DLL 和日志目录，重启资源管理器，恢复原生 KB 显示。

## 开关与配置

`HKCU\Software\SizeMB`（用 `regedit` 或命令行修改，均为 DWORD）：

| 值 | 默认 | 说明 |
| --- | --- | --- |
| `Enabled` | `1` | `0` = 暂停换算、恢复原生 KB 显示（不用卸载/重启） |
| `Logging` | `0` | `1` = 写诊断日志 `C:\ProgramData\SizeMB\diag.log`（仅排查问题时打开） |

修改后最多约 30 秒被后台线程读到，然后按 F5 刷新当前窗口；想立刻生效就重启资源管理器。

命令行示例（普通用户权限即可）：

```bat
reg add "HKCU\Software\SizeMB" /v Enabled /t REG_DWORD /d 0 /f
```

## 原理

1. DLL 只对 `explorer.exe` 生效。它伪装成一个占位「图标覆盖」COM 扩展（`IShellIconOverlayIdentifier`，永远返回 `S_FALSE`，不显示任何图标），资源管理器启动时就会把它加载进自己的进程——不需要注入器或常驻服务。
2. 后台线程枚举本进程已加载的模块，改写 `shell32.dll`、`windows.storage.dll`、`explorerframe.dll` 等模块导入表（IAT）里指向
   `PROPSYS!PSFormatForDisplay` / `PSFormatForDisplayAlloc` / `PSFormatPropertyValue` 的指针，换成自己的函数。
   实测资源管理器「大小」列的文本走的是 `PSFormatForDisplayAlloc(PKEY_Size, …, flags=0x10000004, …)`。
3. 挂钩函数先调用原函数；若属性键是 `PKEY_Size` 且值是字节数，则改用 `StrFormatByteSizeW` 重新生成
   「256 MB / 5.00 MB / 800 KB」再返回；其他属性、其他值类型原样透传。
4. 刚启动时已打开的文件夹可能已缓存了 KB 字符串，修补完成后插件会向本进程每个资源管理器窗口的 `SHELLDLL_DefView` 发一条刷新命令（等价 F5），显示自动变为 MB（< 1 秒）。

## 兼容性与已知限制

- 仅在 **Windows 10 22H2 build 19045 x64** 上实测。Windows 11 新版本已原生支持自动换算，**不建议**在 Win11 上安装；旧版 Win11 / 其它 Win10 版本理论上可用但未测试。
- 依赖 `explorer.exe` 及其模块的导入表结构；系统大版本升级后若失效，请提 issue（打开 `Logging` 附带日志）。
- DLL **未签名**，部分杀毒软件可能对「改写 explorer 导入表」报可疑行为；介意就自己用 `build.cmd` 编译，或改用文末的 Windhawk 方案。
- 只改变显示文本，不改变排序、复制、属性对话框里的真实字节数。
- 与文件夹大小工具（如 DirSize for Explorer）可以共存，但请只让其中一个负责单位换算，避免两套钩子叠加。
- 已知现象：小于 1 KB 的文件显示为「xxx 字节」，1 KB ~ 1 MB 仍显示 `xxx KB`（与 Windows 11 一致）。

## 从源码构建

需要 64 位 MinGW-w64（`x86_64` 的 `g++`，UCRT 或 MSVCRT 均可）。

```bat
build.cmd
```

默认在 PATH 里找 `g++`，也可设置环境变量 `MINGW_HOME` 指向工具链根目录。产物在 `dist\sizemb.dll`，随后以管理员身份运行 `install.cmd` 即可（安装脚本会优先使用 `dist\sizemb.dll`）。

手动编译命令：

```bat
g++ -O2 -shared -static -DUNICODE -D_UNICODE -o dist\sizemb.dll src\sizemb.cpp -lole32 -lshlwapi -lpsapi -ladvapi32 -luser32 -luuid
```

## 仓库结构

```
install.cmd            安装脚本（管理员运行；优先用本地 dist\sizemb.dll，否则从 Releases 下载）
uninstall.cmd          卸载脚本（管理员运行）
build.cmd              从源码编译
src/sizemb.cpp         全部源码（单文件，无第三方依赖）
docs/preview.svg       效果对比图
.github/workflows/build.yml
                       GitHub Actions：用 MinGW-w64 编译并把 sizemb.dll 和 install.cmd 发布到 Release
```

## 替代方案

- 想要**文件夹大小**、按大小排序时文件与文件夹混排、IEC 单位（KiB / MiB），或需要 Windows 11 支持：推荐 Windhawk 模组 [Better file sizes in Explorer details](https://windhawk.net/mods/explorer-details-better-file-sizes)（需先安装 Windhawk）。两者功能重叠，选一个即可。

## English

**SizeMB** makes the native "Size" column of Windows 10 File Explorer show human-readable units (`1.80 MB`, `561 KB`, `x.xx GB`) instead of always-KB (`1,854 KB`). Grab `install.cmd` from the latest Release (optionally with `sizemb.dll` in the same folder, for offline installs), right-click `install.cmd` → *Run as administrator*. Tested on Windows 10 22H2 (19045) x64 only; Windows 11 already has this natively. Uninstall with `uninstall.cmd`. MIT licensed.

## License

[MIT](LICENSE)
