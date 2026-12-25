# QodeComplete — Qt Creator 21 的 AI 代码补全插件

QodeComplete 是一个 Qt Creator 21 插件，在编辑器中通过 **OpenAI 兼容 API** 自动补全代码。
它基于 GitHub 开源项目 [QodeAssist](https://github.com/Palm1r/QodeAssist)（作者 Petr Mironychev）的补全架构修改开发，只保留了代码补全这一项核心功能，并针对 Qt Creator 21 做了适配。

> 更完整的教程（安装、配置、常见问题、从源码构建、项目结构）见仓库的 `docs/` 目录：
> <https://github.com/zzsszz1122/QodeComplete/tree/main/docs>

## 功能

- **自动补全**：输入过程中自动请求模型，补全内容以灰色"幽灵文本"显示在光标后
- **手动触发**：快捷键 `Alt+\`（可在 Qt Creator 的 键盘快捷键 设置中修改）
- **按 Tab 采纳整段补全，`Alt+→` 逐词采纳，`Esc` 取消**（Qt Creator 内置建议交互）
- **可配置 API Key、Base URL、模型名**，支持任意 OpenAI 兼容服务
- **获取模型列表**：一键从 `{Base URL}/models` 拉取可用模型，弹窗选择后自动填入模型名称（也可手动输入）
- **两种接口协议**：
  - `Chat Completions` — `POST {Base URL}/chat/completions`（OpenAI、DeepSeek、通义千问、Moonshot、Ollama、LM Studio、OpenRouter 等）
  - `Responses` — `POST {Base URL}/responses`（OpenAI 新版 Responses API）
- 流式输出（SSE），同时兼容不支持流式的中转站
- 自动识别语言（C++ / QML / C / Python / JavaScript / Rust / Java / CMake 等）
- 可自定义系统提示词、上下文行数、最大输出 Token、Temperature、超时、附加请求头
- 设置页内置 **测试连接** 按钮
- **注释行跳行补全（1.0.7）**：光标停在只含注释的行末时，补全内容写到**下一行**而不是光标处，并在该行行号旁显示一个绿色对勾；点击对勾或按 `Tab` 接受
- **深度回退（1.0.8）**：连续两次补全后代码行数没有变化时，下一次请求自动升级——附带同目录相关文件（优先 `#include` 到的文件）作为参考，并允许模型思考（不再关闭思考），响应约 10 秒
- **Magpie 接入 / 外部 JSON 覆盖（1.0.9）**：存在 `~/.config/qodecomplete/magpie.json` 时，`baseUrl` / `apiKey` / `model` / `apiStyle` 覆盖 Qt Creator 里保存的设置（每次请求实时读取，不用重启 Qt Creator）；供 Magpie 的 agent 插件 `magpie-agent-qodecomplete` 接入，见仓库 `docs/Magpie接入.md`
- **快速跨文件上下文（1.1.0，默认开启）**：每次补全（含普通自动触发）自动附带精准的跨文件信息——同名 `.ui` 文件中的全部交互控件名（`ui->xxx:类型`）、同名配对 `.h` 的类与槽函数声明、以及和当前光标代码最相关的代码片段。**完全在本地用缓存提取（实测 < 1ms），不发起额外网络请求、不开启模型思考**，因此速度与普通补全一致，同时解决 AI 瞎猜 `ui->` 组件名的问题
- **1.2.0 真实跨文件索引与严格符号校验**：从真实项目 XML/CMake/源码解析 `.ui` 组件名、构建目标与依赖库、导出类与槽/成员、引用行号（含未保存缓冲区）；幻觉 `ui->`、不存在的本地引号头文件和 `&项目类::成员` 在插入前本地硬拦截，绝不只靠提示词约束
- **1.2.0 `Alt+E` 插入 / 删除 / 替换结构化编辑**：支持跨文件删除、替换和插入；`delete`/`replace` 必须携带精确 `expected` 原文；只允许修改本次上下文真实展示的行区间；改完先查全项目残留引用，缺信息弹框确认重试（最多 2 轮，被动打字不弹窗）；diff 预览确认后写入编辑器缓冲区（不自动保存磁盘，`Ctrl+Z` 可撤销）
- **严格标识符约束 + 后缀重叠去重（1.1.0）**：系统提示词明确要求只使用上下文中真实存在的组件/成员名，并自动剔除补全尾部与光标后已有代码（如 `);`）重叠的部分，光标在句中补全不再多出括号

## 安装（Windows，官方 Qt Creator 21.0.0）

1. 下载 `QodeComplete-1.2.1-qtcreator21-win64.zip`。
2. 打开 **帮助 → 关于插件（About Plugins）→ Install Plugin…**。
3. 选择这个 zip，按向导完成安装并重启 Qt Creator。
4. 重启后在 **工具** 菜单中会出现 **请求 AI 代码补全**（`Alt+\`）、**AI 下一处联动修改 (NES)**（`Alt+J`）、**QodeComplete AI 编辑（插入/删除/替换）...**（`Alt+E`）与 **QodeComplete 设置...**。

> 此包只适用于 Windows x64 官方 MSVC 版 Qt Creator **21.0.0**。插件与 Qt Creator 版本及编译工具链绑定，不能装进 MinGW 版或其他 Qt Creator 版本。

也可以在解压后把 `QodeComplete.dll` 复制到 Qt Creator 安装目录下的 `lib\qtcreator\plugins`，然后重启。

## 配置

打开 **编辑 → Preferences（选项）→ QodeComplete**：

| 设置项 | 说明 | 示例 |
|---|---|---|
| 启用 QodeComplete 补全 | 总开关 | 开 |
| 接口协议 | Chat Completions / Responses | Chat Completions |
| Base URL | 接口根地址（不含 `/chat/completions`） | `https://api.deepseek.com/v1` |
| API Key | 以 `Authorization: Bearer` 发送，本地模型可留空 | `sk-...` |
| 模型名称 | 服务商提供的模型 ID；点“获取模型列表”可从接口拉取并选择 | `deepseek-chat` |
| 附加请求头 (JSON) | 中转站需要的额外请求头 | `{"X-Api-Version": "2024-06-01"}` |
| 触发方式 | 自动触发 / 仅手动触发 | 自动触发 |
| 连续输入字符数 | 输入多少个字符后自动请求 | 3 |
| 停止输入后延迟 (ms) | 防抖时间，避免频繁请求 | 300 |
| 光标前/后行数 | 发送给模型的上下文范围 | 80 / 20 |
| 最大输出 Token | 补全长度上限（含思考型模型的思考内容，思考内容也计入额度） | 256 |
| Temperature | 采样温度，推理模型自动忽略 | 0.2 |
| 思考模式（DeepSeek/GLM/Kimi 等） | 自动：只思考不出代码时自动关闭思考重试一次；强制关闭：直接发 `"thinking": {"type": "disabled"}`，最快，推荐补全场景 | 强制关闭 |
| 推理强度（仅 o1/o3/gpt-5 系列） | 只对 o1/o3/o4/gpt-5/gpt-6 生效（发送 `reasoning_effort`）；补全建议 Minimal/Low。DeepSeek-V4 等请用上面的“思考模式” | Minimal（最快） |
| 请求超时 (秒) | 连接/读取空闲超时；流式输出每收到一段数据重新计时。思考型模型首段可能超过 10 秒，建议 ≥ 30 | 60 |
| 注释行跳行补全 | 光标在只含注释的行末时，把补全写到下一行，并在行号旁显示绿色对勾；点击对勾或按 Tab 接受 | 开 |
| 两次补全无变化后启用跨文件检索 + 思考 | 连续两次补全后行数未变时，下一次请求附带相关文件并允许思考，响应约 10 秒 | 开 |
| 跨文件检索：最多文件数 | 深度回退时最多附带几个同目录文件（优先 `#include` 到的文件） | 5 |
| 跨文件检索：单文件字符上限 | 深度回退单文件字符上限（默认深度回退关闭） | 4000 |
| 行内补全附带已验证跨文件上下文 | 1.2.0 新增。用真实 `.ui` XML / 构建 / 导出 / 引用索引替换简单片段上下文；关闭后退回“快速跨文件” | 开 |
| 严格拦截不存在的组件与引用 | 1.2.0 新增。拦截幻觉 `ui->`、不存在的本地引号头文件和 `&项目类::成员` | 开 |
| 恢复推荐提示词（按钮） | 一键恢复默认行内提示词（不影响 `Alt+E` 独立编辑提示词） | — |

### 常见服务商 Base URL

| 服务商 | 接口协议 | Base URL | 模型示例 |
|---|---|---|---|
| OpenAI | Responses 或 Chat Completions | `https://api.openai.com/v1` | `gpt-4o-mini`、`gpt-5-mini` |
| 贾维斯公益站 (jarvisai.to) | **仅 Responses**（必须流式，本插件已默认流式） | `https://jarvisai.to/v1` | `gpt-6.1-sol`、`gpt-6.3-astra`、`gpt-6-astra` |
| DeepSeek | Chat Completions | `https://api.deepseek.com/v1` | `deepseek-chat`、`deepseek-v4.1-flash-1214` |
| 通义千问（阿里云百炼） | Chat Completions | `https://dashscope.aliyuncs.com/compatible-mode/v1` | `qwen-plus`、`qwen3-coder-plus` |
| Moonshot (Kimi) | Chat Completions | `https://api.moonshot.cn/v1` | `moonshot-v1-8k` |
| OpenRouter | Chat Completions | `https://openrouter.ai/api/v1` | `openai/gpt-4o-mini` |
| Ollama（本地） | Chat Completions | `http://localhost:11434/v1` | `qwen2.5-coder:7b` |
| LM Studio（本地） | Chat Completions | `http://localhost:1234/v1` | 已加载的模型 |

> 只有服务商文档明确支持 `/responses` 时才选择 Responses 协议，否则使用 Chat Completions。

### 思考型模型（DeepSeek-V4 / GLM / Kimi / MiniMax 等）

部分 OpenAI 兼容接口的模型默认会先输出一段"思考过程"（`delta.reasoning_content`），再输出代码。
补全场景下思考是纯浪费：既拖慢响应（数秒），又会在"最大输出 Token"较小时把额度全花光，
导致只思考、不输出代码，界面上看起来就是"触发了但没有补全"。

1.0.6 的处理方式：

- **思考模式 = 自动（默认）**：如果某次请求只返回思考、没有代码，插件记住该模型，立刻用
  `"thinking": {"type": "disabled"}` 重试一次；此后该模型直接关闭思考。
- **思考模式 = 强制关闭（推荐）**：从第一次请求起就关闭思考，补全延迟从 2–8 秒降到约 1 秒，
  且一定输出代码。
- `thinking` 开关只对 `deepseek / glm / kimi / moonshot / minimax / qwen / ling / step`
  前缀的模型发送；如果网关返回 HTTP 400，会自动去掉该字段重试一次，不会因此报错。
- 若模型仍返回空内容（例如额度确实太小），补全会自动提高 Token 上限重试一次，并在
  "定位/输出"面板给出明确的中文失败原因，不再静默无反应。

> 配置提示：`附加请求头 (JSON)` 必须是合法的 JSON 对象（如 `{"X-Api-Version": "2024-06-01"}`）；
> 写成 TOML 风格片段（`key = "value"`）会被忽略。`请求超时` 建议不低于 30 秒。

### Magpie / 外部 JSON 覆盖（1.0.9）

QodeComplete 1.0.9 支持一个可选的 JSON 覆盖文件 `~/.config/qodecomplete/magpie.json`（Windows 下为 `C://Users//<用户名>//.config//qodecomplete//magpie.json`）：

```json
{
  "baseUrl": "http://127.0.0.1:3425/v1",
  "apiKey": "magpie-qodecomplete",
  "model": "deepseek/deepseek-v4-flash",
  "apiStyle": "chat"
}
```

- 文件里**有值的键**优先于 Qt Creator 设置里的同名字段，其余字段仍取自 Qt Creator 设置
- 每次补全请求实时读取 → Magpie 里换模型后下一次补全即生效，无需重启 Qt Creator
- 文件不存在 / 非法 JSON → 与之前版本行为完全一致；`QtCreator.ini` 不会被修改
- Magpie 的 agent 插件 `magpie-agent-qodecomplete` 在 Agents 页面选模型时会写这个文件；关掉开关时 Magpie 会删掉它写的键，QodeComplete 自动回到原配置
- 模型 id 带 `provider/` 前缀（如 `deepseek/deepseek-v4-flash`、`openai/gpt-5`）时，推理模型 / 思考开关的识别会先去掉前缀再匹配

完整说明见 `docs/Magpie接入.md`。

### 1.0.6 修复记录

- 修复"自动补全已触发但不出代码、界面无任何提示"：思考型模型只输出思考内容时自动关闭思考重试，
  失败时在"定位"面板输出原因。
- 修复响应慢：新增"思考模式"设置，强制关闭思考后补全延迟约 1 秒。
- 修复"触发方式"判断用翻译文本比较导致自动触发被误判为手动触发。
- 修复旧的幽灵文本建议阻塞新请求（现在会先清掉旧建议再请求）。
- 修复请求被取消/覆盖时状态栏"正在生成"计数不回落。
- 修复 SSE 最后一行没有换行时被丢弃；请求超时下限提高到 15 秒。

## 使用

1. 打开任意源文件，正常输入代码；停顿片刻后出现灰色补全建议。
2. 按 `Tab` 采纳全部，按 `Alt+→` 逐词采纳，按 `Esc` 放弃。
3. 任何时候按 `Alt+\` 立即在光标处请求补全。
4. 换行、输入 `{ ( = ; : ,` 之后会立刻请求补全（触发方式为自动时）。
5. 选中代码按 `Alt+\` 或直接按 **`Alt+E`**：进入跨文件插入/删除/替换流程，先预览 diff 再写入缓冲区（不自动保存，`Ctrl+Z` 撤销）。
6. 按 `Alt+J`：预测并逐处预览其他位置的联动修改（NES），`Tab` 接受并跳下一处，`Esc` 取消。
7. 若补全或编辑因符号未核实/上下文缺失被拦截：手动触发会弹确认框（可输入正确 `.ui` 路径，最多重试 2 轮）；被动打字只在消息面板提示，不打断输入。
5. 状态栏右侧有 **QodeComplete** 指示器，显示请求状态，点击直达设置页。

## 从源码构建

### Windows（使用 Qt 在线安装器）

1. 在 **Qt 维护工具 / Qt Online Installer** 中勾选安装 **Qt Creator 21 → Plugin Development（插件开发）** 组件。
2. 安装 Qt 6.8.3 或更高版本的 Qt（例如 `msvc2022_64`），以及 CMake 和 Ninja。
3. 在 **Qt Creator** 中打开本目录的 `CMakeLists.txt`，在项目的 **CMake 配置** 中添加：
   - `CMAKE_PREFIX_PATH` = `C:/Qt/Tools/QtCreator`（Qt Creator 安装目录）
   - 或在 **Build & Run → Kits** 里勾选 Qt Creator 自带的 **Plugin Development** 专用 Kit（安装插件开发组件后自动出现）
4. 构建完成后，在 `build/.../plugins/QodeComplete/` 下得到 `QodeComplete.dll`。

命令行方式：

```bat
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release ^
  -DCMAKE_PREFIX_PATH="C:/Qt/Tools/QtCreator;C:/Qt/6.8.3/msvc2022_64"
cmake --build build
```

### Linux（自行编译 Qt Creator 时）

Qt Creator 21 要求 Qt ≥ 6.8.3。

```bash
# 1. 编译 Qt Creator 21（只需要 Core 与 TextEditor 插件即可链接本插件）
git clone --recursive https://code.qt.io/qt-creator/qt-creator.git
cd qt-creator && git checkout v21.0.0 && cd ..
cmake -S qt-creator -B qtc-build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=$HOME/Qt/6.8.3/gcc_64 \
  -DBUILD_PLUGINS=TextEditor -DBUILD_EXECUTABLES_BY_DEFAULT=OFF -DBUILD_TESTS_BY_DEFAULT=OFF
cmake --build qtc-build --parallel 8

# 2. 编译本插件（CMAKE_PREFIX_PATH 指向 Qt Creator 的构建目录）
cmake -S QodeComplete -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$PWD/qtc-build;$HOME/Qt/6.8.3/gcc_64"
cmake --build build
```

生成的 `libQodeComplete.so` 位于 `build/` 目录。

## 项目结构

```
QodeComplete/
├── CMakeLists.txt            # 插件工程，add_qtc_plugin
├── QodeComplete.json.in      # 插件元数据（名称、版本、CompatVersion）
├── QodeComplete.qrc          # 图标资源
├── LICENSE                   # GPL-3.0 + QodeAssist 的附加署名条款
├── NOTICE.md                 # 与 QodeAssist 的关系及修改说明
└── src/
    ├── qodecompleteplugin.*  # 插件入口：注册菜单、快捷键、状态栏
    ├── qodecompletesettings.*# 设置页（API Key / Base URL / 协议 / 模型 / 测试连接）
    ├── completionengine.*    # 网络请求、Chat Completions 与 Responses 的流式解析
    ├── completioncontroller.*# 自动触发、手动触发、把结果显示为幽灵文本
    ├── llmsuggestion.*       # 建议应用逻辑（按词 / 整段），源自 QodeAssist LLMSuggestion
    ├── textprocessor.*       # 清洗模型输出（去除代码围栏、重复前缀等）
    ├── buttonaspect.h        # 设置页按钮（源自 QodeAssist）
    └── tr.h                  # 翻译用声明
```

## 许可证与致谢

- 本插件以 **GPL-3.0-or-later** 发布，并保留 QodeAssist 的 GPLv3 §7(b) 附加署名条款，详见 `LICENSE`。
- 补全架构、`LLMSuggestion`、`ButtonAspect` 及设置结构均源自 **QodeAssist**，Copyright (C) 2024-2026 Petr Mironychev。
- QodeAssist 原仓库已被作者归档，本项目是在其 GPL 授权下进行的独立修改版本，与原作者无关联。
