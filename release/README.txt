hoi4_plugin_doctor —— 钢铁雄心4 插件状态（独立 DLL）
作者：海藻怡

============================================================
一、安装
============================================================
把压缩包里的 plugins 文件夹合并到游戏目录：
  ...\Hearts of Iron IV\plugins\hoi4_plugin_doctor.dll
  ...\Hearts of Iron IV\plugins\hoi4_plugin_doctor\config.ini
  ...\Hearts of Iron IV\plugins\hoi4_plugin_doctor\loc\zh_cn.ini

不需要修改 version.dll。
现有 version.dll 会自动加载 plugins\ 下的 *.dll，本插件随之载入。

============================================================
二、功能
============================================================
游戏进程启动约 19.5 秒后（等插件加载/初始化结束）自动检查状态：
  1. 动态扫描 plugins\*.dll，统计 DLL 总数
  2. 判断每个 DLL 是否已载入当前游戏进程
  3. 读取 PE 信息：是否 x64、是否 DLL、导出函数列表
  4. 计算每个 DLL 的 SHA256，并记录当前 hoi4.exe 大小、SHA256、
     hoi4_branch.txt 版本
  5. 优先调用插件导出 Hoi4Plugin_GetStatus 获取真实自检结果
  6. 没有导出时读取插件自己的日志做启发式判断：
     - 未成功加载 -> 失败
     - 已加载但有 FAIL / prologue mismatch -> 警告，并在该插件名后空三格显示（N 项错误）
     - 已加载且有 OK / [READY] / init done / active -> 正常
     - 已加载但日志存在无标记 -> 警告
     - 已加载但无自检接口/日志（如输入法修复）-> 正常
     - 自检导出返回失败/异常（已加载）-> 警告（自检报告异常）
  7. 写入日志后，在右上角弹出黑底状态面板（默认停留 10 秒）
     正常=绿色，警告=黄色，失败=红色，汇总行白色

本插件不 Hook 游戏或 ImGui，也不会主动 LoadLibrary 其他插件，
不会造成重复加载；更新 hoi4.exe 后自身一般不受影响。

============================================================
三、日志文件
============================================================
目录：
  plugins\hoi4_plugin_doctor\logs\

每个 DLL 单独一个日志（DLL 文件名 + .log）：
  hoi4_imgui_loc.dll.log
  hoi4_console_loc.dll.log
  hoi4_ime_ui.dll.log
  hoi4_perf_accel.dll.log
  hoi4_plugin_toast.dll.log
  hoi4_plugin_doctor.dll.log

汇总日志：
  summary.log       本次状态检查总数、加载数、正常/警告/失败数量及每项详情
  doctor.log        本插件自身运行日志（启动、耗时、弹窗位置）

单个 DLL 日志内容示例：
  dll=hoi4_imgui_loc.dll
  display=ImGui汉化
  loaded=1
  size=263680
  sha256=...
  pe_machine=x64
  exports_count=...
  has_self_check=1
  status=正常
  status_code=OK
  source=export:Hoi4Plugin_GetStatus
  detail=...
  game_version=1.20.2.1/develop
  exe_sha256=...

============================================================
四、统一的插件自检导出规范（可选）
============================================================
任意插件 DLL 可以导出：
  __declspec(dllexport) int __cdecl Hoi4Plugin_GetStatus(char *buf, int cap);

返回值：
  0 = 正常（OK）
  1 = 警告（WARN）
  2 = 失败（FAIL）
buf 写入 UTF-8 格式的说明文字，cap 是缓冲区字节数。
没有这个导出的插件仍然可以通过日志检查状态，不影响兼容性。
本插件和 hoi4_plugin_toast.dll 已按此规范导出。

============================================================
五、配置
============================================================
编辑：
  plugins\hoi4_plugin_doctor\config.ini

[doctor]
delay_ms=19500    ; 游戏进程启动后延迟检查/弹窗时间（毫秒）
hold_ms=10000     ; 状态弹窗完整显示时间（毫秒，默认 10 秒）
fade_in_ms=500    ; 淡入（毫秒）
fade_out_ms=500   ; 淡出（毫秒）
show_toast=1      ; 1=弹状态窗；0=只写日志
margin=24         ; 距游戏窗口右上角的边距（96 DPI 像素）

============================================================
六、显示名称本地化
============================================================
编辑：
  plugins\hoi4_plugin_doctor\loc\zh_cn.ini
格式：
  hoi4_imgui_loc.dll=ImGui汉化
没写条目的 DLL 直接显示 DLL 文件名。
