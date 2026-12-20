# hoi4-plugin-doctor

《钢铁雄心4》（Hearts of Iron IV）**插件状态**（独立 DLL）。

作者：**海藻怡**

本插件放在游戏目录的 `plugins\` 下，由现有的 `version.dll` 代理加载器自动载入。它不修改 `version.dll`，不 Hook 游戏或 ImGui，在游戏启动约 19.5 秒后对 `plugins\` 里的全部 DLL 做一次状态检查，为每个 DLL 生成独立日志，并在右上角弹出黑底状态面板。

## 功能

游戏进程启动约 19.5 秒后自动执行：

1. 动态扫描 `plugins\*.dll`，统计 DLL 总数
2. 通过当前进程模块列表判断每个 DLL 是否加载成功
3. 读取 PE 信息：是否 x64、是否 DLL、导出函数列表
4. 计算每个 DLL 的 SHA256，并记录 `hoi4.exe` 大小、SHA256、`hoi4_branch.txt` 版本
5. 优先调用插件导出的 `Hoi4Plugin_GetStatus` 获取真实自检状态
6. 没有自检导出时读取插件日志做启发式判断
7. 写入独立日志、`summary.log`、`doctor.log` 后弹出状态面板

状态显示（弹窗与摘要日志均为中文）：`正常` 绿色、`警告` 黄色、`失败` 红色，汇总行白色；默认停留 10 秒。

> 说明：中文状态“正常/警告/失败”对应代码里的 `OK/WARN/FAIL`。加载状态、PE、SHA256 为直接检测结果；**插件未能加载才判为 `失败`；能加载但检测到报错（日志有失败项或自检返回失败）归为 `警告`，并在弹窗该插件名后空三格显示 `（N 项错误）` 之类的简短括号说明**；有成功/ready 标记或能成功加载但无自检接口/日志的插件（例如输入法修复 `hoi4_ime_ui.dll`）判为 `正常`；日志存在但没有自检标记时判为警告。

## 安装

把 `release\plugins` 合并到游戏根目录：

```text
<游戏目录>\
└─ plugins\
   ├─ hoi4_plugin_doctor.dll
   └─ hoi4_plugin_doctor\
      ├─ config.ini
      └─ loc\
         └─ zh_cn.ini
```

前置条件：游戏根目录已有 `version.dll` 代理加载器。本仓库不包含 `version.dll`。

## 配置

编辑 `plugins\hoi4_plugin_doctor\config.ini`：

```ini
[doctor]
delay_ms=19500
hold_ms=10000
fade_in_ms=500
fade_out_ms=500
show_toast=1
margin=24
```

- `delay_ms`：启动后延迟多少毫秒检查并弹窗（默认 19500，等插件初始化和加载提示结束）
- `hold_ms`：状态弹窗完整显示时间（默认 10000，即 10 秒）
- `fade_in_ms` / `fade_out_ms`：淡入、淡出时间
- `show_toast`：`1` 显示弹窗；`0` 只写日志不弹窗
- `margin`：距游戏窗口右上角边距（96 DPI 下像素）

## 日志

目录：

```text
plugins\hoi4_plugin_doctor\logs\
```

- 每个 DLL 一个独立日志：`<dll文件名>.log`，例如 `hoi4_imgui_loc.dll.log`
- `summary.log`：本次状态检查总数、加载数、正常/警告/失败数量及每项详情
- `doctor.log`：doctor 自身运行日志（启动、检查结果、弹窗位置、退出）

单个 DLL 日志会记录：DLL 名称、显示名、完整路径、是否加载、模块路径、大小、SHA256、PE 架构、导出函数数、是否带自检导出、中文状态（`status=正常`）、英文状态码（`status_code=OK`）、判断来源、详情、日志标记数、游戏版本、exe SHA256。

## 显示名称本地化

编辑 `plugins\hoi4_plugin_doctor\loc\zh_cn.ini`：

```ini
hoi4_imgui_loc.dll=ImGui汉化
hoi4_console_loc.dll=控制台本地化
```

没写条目的 DLL 直接显示 DLL 文件名。

## 统一插件自检导出（可选）

任意插件 DLL 可以导出：

```c
__declspec(dllexport) int __cdecl Hoi4Plugin_GetStatus(char *buf, int cap);
```

- 返回值：`0=正常(OK)`、`1=警告(WARN)`、`2=失败(FAIL)`
- `buf` 写入 UTF-8 格式说明文字，`cap` 为缓冲区字节数
- 没有这个导出的插件仍可通过日志检查状态

本插件和 `hoi4_plugin_toast.dll` 均按该规范导出。

## 兼容性与注意

- 不改 `version.dll`，不主动 `LoadLibrary` 其他插件，不 Hook 游戏
- 运行在游戏进程内，异常会影响游戏进程；插件只做文件读取、日志写入和一个临时提示窗口
- 固定在启动约 19.5 秒检查一次；如果加载较慢或插件初始化较晚，可把 `delay_ms` 调大
- 如果游戏处于独占全屏，普通置顶窗口可能被游戏画面遮挡；遇到看不到弹窗时可改用无边框窗口或设置 `show_toast=0` 只看日志

## 从源码构建

```bash
python3 -m ziglang cc -target x86_64-windows-gnu -shared -O2 \
  -o release/plugins/hoi4_plugin_doctor.dll src/hoi4_plugin_doctor.c \
  -luser32 -lgdi32 -lbcrypt
```

## 目录结构

```text
hoi4-plugin-doctor/
├─ src/hoi4_plugin_doctor.c
├─ release/
│  ├─ README.txt
│  └─ plugins/
│     ├─ hoi4_plugin_doctor.dll
│     └─ hoi4_plugin_doctor/
│        ├─ config.ini
│        └─ loc/zh_cn.ini
├─ LICENSE
└─ README.md
```

## 许可证

MIT License（见 [LICENSE](LICENSE)）。
