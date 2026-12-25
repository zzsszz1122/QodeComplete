# QodeComplete

Qt Creator 21 的 AI 代码补全插件：通过任意 **OpenAI 兼容 API** 在编辑器里给出灰色"幽灵文本"补全。

**关键词**：Qt Creator AI 补全 / Qt Creator AI 代码补全插件 / AI 补全工具 / AI code completion plugin for Qt Creator / Copilot alternative for Qt Creator（支持 OpenAI、DeepSeek、通义千问、Kimi、Ollama 等 OpenAI 兼容接口）。

| 项 | 值 |
|---|---|
| 适用环境 | Windows x64 + 官方 MSVC 版 Qt Creator **21.0.0** |
| 当前版本 | **1.2.0** |
| 下载 | [Releases](../../releases) → `QodeComplete-1.2.0-qtcreator21-win64.zip` |
| 许可 | GPL-3.0-or-later（含 GPLv3 §7(b) 附加署名条款） |

> 插件与 Qt Creator 版本、编译工具链绑定，不能装进 MinGW 版或其他 Qt Creator 版本。

## 功能

- 输入过程中自动请求模型，补全内容以灰色幽灵文本显示在光标后
- 手动触发 `Alt+\`；`Tab` 采纳整段，`Alt+→` 逐词采纳，`Esc` 取消
- 可配置 Base URL、API Key、模型名，支持任意 OpenAI 兼容服务（Chat Completions 与 Responses 两种协议）
- 一键从 `{Base URL}/models` 拉取模型列表并填入模型名
- 流式输出（SSE），同时兼容不支持流式的中转站
- 自动识别语言（C++ / QML / C / Python / JavaScript / Rust / Java / CMake 等）
- 可自定义系统提示词、上下文行数、最大输出 Token、Temperature、超时、附加请求头
- 设置页内置"测试连接"按钮
- 1.0.6 起可关闭思考型模型的思考过程，补全延迟从数秒降到约 1 秒
- 支持**注释行跳行补全**：光标在只含注释的行末时，补全写到下一行（1.1.7 起为避免 TextMark 悬空指针导致的堆损坏，行号旁绿色对勾图标已禁用，幽灵文本和 `Tab` 接受照常工作）
- 1.0.8 起支持**深度回退**：连续两次补全后代码行数没有变化时，下一次请求附带同目录相关文件并允许模型思考，响应约 10 秒
- 1.1.x 起支持**跨行补全**（一次补多行灰字，Tab 全收）、**NES 下一处联动修改**（`Alt+J` 发起/跳过，预览处 `Tab` 接受并自动跳到下一处，`Esc` 取消）、原生补全弹窗互斥防崩溃、HTTP/1.1 流式静默重试
- 1.0.9 起支持 **Magpie 接入**：Magpie 的 Agents 页面可直接给 QodeComplete 选模型（插件 `magpie-agent-qodecomplete`）；QodeComplete 读取 `~/.config/qodecomplete/magpie.json` 覆盖 Base URL / API Key / 模型，见 [docs/Magpie接入.md](docs/Magpie接入.md)

## 快速开始

1. 下载 `QodeComplete-1.2.0-qtcreator21-win64.zip`
2. Qt Creator → **帮助 → 关于插件（About Plugins）→ Install Plugin…** → 选择该 zip → 重启
3. **编辑 → Preferences（选项）→ QodeComplete**，填 Base URL、API Key、模型名，**思考模式选"强制关闭"**

- 1.2.0 起新增**真实项目索引 + 严格防幻觉 + `Alt+E` 结构化编辑**：
  - 每次请求默认附带从真实项目解析的 `.ui` XML 组件名（widget/layout/action）、CMake/.pro 目标与链接库、导出类（`Q_DECL_EXPORT` / `*_EXPORT`）、槽/信号/成员、QRC/qmldir 导出和 `文件:行号` 引用位置（读取未保存缓冲区）。
  - 严格拦截编造的 `ui->` 组件、不存在的本地引号 `#include` 和 `&项目类::不存在成员`；`.ui` 绑定多候选并列时不瞎猜。
  - 按 **`Alt+E`**（或选中代码后按 `Alt+\`；也可走工具菜单）执行跨文件 **insert / delete / replace**：删除/替换必须核对精确 `expected` 原文，只能改模型本次真正看到的行区间；模拟后若发现残留的 `ui->旧名` 或 `&类::旧槽` 引用，列出全部 `文件:行号` 并弹框请求确认后联动重试（最多 2 轮，被动打字从不弹模态框）。
  - 修改先出 diff 预览，确认后写入 Qt Creator **编辑器缓冲区**（每文件一个撤销块，`Ctrl+Z` 可撤销，**不自动保存磁盘**）。与 `Alt+J` NES、多行行内补全并存，互不影响。

详细步骤见 [docs/安装教程.md](docs/安装教程.md) 与 [docs/配置教程.md](docs/配置教程.md)。

## Magpie 插件（agent 分类）

本仓库同时是 Magpie 插件 **`magpie-agent-qodecomplete`** 的源码所在（`magpie/` 目录，根目录 `magpie-plugin.json` 指向它）。

- 安装：`magpie plugin add magpie-agent-qodecomplete`，或在 Magpie 的 **Plugins → Discover → Unofficial** 里找到 QodeComplete
- 使用：Magpie → **Agents** 页面 → QodeComplete 行 → 选一个 Magpie 模型 → Magpie 写 `~/.config/qodecomplete/magpie.json` → QodeComplete 1.0.9+ 的补全请求走 Magpie 网关
- 恢复：Magpie 里关闭 QodeComplete 开关（或删掉 `magpie.json`）即回到 Qt Creator 设置里的原配置
- 原理、字段与排查见 [docs/Magpie接入.md](docs/Magpie接入.md)

维护者发布：仓库需要 GitHub topic `magpie-plugin`（Discover → Unofficial 靠它发现），并发布 npm 包（`cd magpie && npm publish --access public`）；`magpie/package.json` 的 `repository` 必须指向本仓库。

## 文档

| 文档 | 内容 |
|---|---|
| [安装教程](docs/安装教程.md) | 三种安装方式、验证、卸载、安装失败排查 |
| [配置教程](docs/配置教程.md) | 全部设置项、推荐"最快配置"、常见服务商 Base URL、模型选择与实测延迟 |
| [常见问题](docs/常见问题.md) | 触发不补全、响应慢、自动触发失效、422 / 400 / 429 报错等 |
| [从源码构建](docs/从源码构建.md) | GitHub Actions 云端构建（推荐）与本地构建 |
| [项目结构](docs/项目结构.md) | 目录说明、请求链路、关键设计 |
| [跨文件与编辑](docs/跨文件与编辑.md) | 1.2.0 跨文件索引来源、`.ui` 绑定规则、insert/delete/replace JSON 协议、安全校验、确认重试与已知边界 |
| [Magpie 接入](docs/Magpie接入.md) | 用 Magpie（AI 网关）管理 QodeComplete 的地址、Key 与模型；JSON 覆盖文件 `~/.config/qodecomplete/magpie.json` 的字段与恢复方式 |

插件包内另附一份 `QodeComplete/README.md`，随 zip 一起分发。

## 仓库结构

```
.github/workflows/build.yml   云端构建 + 自动发布 release
QodeComplete/                 插件源码（CMake + Qt Creator 插件）
  CMakeLists.txt
  QodeComplete.json.in        插件元数据（版本号在这里）
  src/                        插件源码（含 projectindex.* 索引、editops.* 编辑校验、contextprovider.* 轻量上下文）
  README.md                   随 zip 分发的说明
  LICENSE / NOTICE.md         许可与派生声明
tests/                        跨文件索引与编辑核心 QtTest 单元测试（CI 先跑）
docs/                         教程
magpie-plugin.json            Magpie 插件入口（指向 magpie/）
magpie/                       Magpie agent 插件（npm 包 magpie-agent-qodecomplete）
```

## 从源码构建

推送到 `main` 即触发 GitHub Actions：windows-2022 + MSVC 2022 + Qt 6.8.3 + Qt Creator 21.0.0 源码，只编译 `Core` 与 `TextEditor`，产物打包为 zip 并自动创建 release（tag `v1.0.<run_number>`）。详见 [docs/从源码构建.md](docs/从源码构建.md)。

## 版本

| 版本 | 日期 | 变化 |
|---|---|---|
| 1.0.9 | 2026-12-22 | 新增 Magpie 接入：读取 `~/.config/qodecomplete/magpie.json` 覆盖 Base URL / API Key / 模型 / 协议；带 `provider/` 前缀的模型 id 也能正确识别推理/思考开关；测试连接、获取模型列表在覆盖生效时使用有效值 |
| 1.0.8 | 2026-12-21 | 新增深度回退：两次补全后行数未变时，下一次请求附带同目录相关文件并允许思考（响应约 10 秒） |
| 1.0.7 | 2026-12-21 | 新增"注释行跳行补全"：光标在只含注释的行末时，补全写到下一行，行号旁显示绿色对勾，点击或按 Tab 接受 |
| 1.0.6 | 2026-12-21 | 修复思考型模型"触发但不补全"与响应慢；新增"思考模式"设置；修复自动触发误判、幽灵文本阻塞、状态栏计数泄漏、SSE 末行丢失 |
| 1.0.5 | 2026-12-18 | 新增推理强度设置（o1 / o3 / gpt-5 系列） |
| 1.0.4 | 2026-12-18 | Base URL / 模型名可编辑；设置页改为纵向表单 |
| 1.0.3 | 2026-12-18 | 新增"获取模型列表"按钮；测试连接读取未保存的界面值 |
| 1.0.2 | 2026-12-18 | 流式测试、store=false、gpt-6 推理识别、token 下限 |
| 1.0.1 | 2026-12-18 | 修复设置页空白 |

## 许可与致谢

QodeComplete 是 [QodeAssist](https://github.com/Palm1r/QodeAssist)（作者 Petr Mironychev）的修改版本，遵循 GPL-3.0-or-later，并保留 GPLv3 §7(b) 规定的署名条款：分发或修改时必须保留原作者署名、版权声明与项目名 "QodeAssist"。

- 许可全文：[LICENSE](LICENSE)（GPLv3 全文 + 附加署名条款，与 `QodeComplete/LICENSE` 相同）、[COPYING](COPYING)（标准 GPLv3 全文）
- 派生关系与改动清单：[QodeComplete/NOTICE.md](QodeComplete/NOTICE.md)


## Next Edit Suggestions (NES / 下一处联动修改, 1.1.7+)

按 `Alt+J`（可在 工具 → 选项 → 环境 → 键盘 中搜索 `QodeComplete.NextEdit` 修改）：
根据你最近改过的代码（改类名、函数名、参数、字段等）预测文件里其他需要跟着改的位置，自动跳过去显示灰字预览。
- `Tab`：接受当前预览并自动跳到下一处
- `Alt+J`：跳到下一处（跳过当前处）/ 无预览时发起预测
- `Esc`：取消全部剩余预览

纯重命名类名/变量名推荐先用 Qt Creator 自带的 `Ctrl+Shift+R`（Rename Symbol Under Cursor）做语义级全项目替换，再用 `Alt+J` 处理参数变化、逻辑适配和字符串槽名等 AI 级联修改。
