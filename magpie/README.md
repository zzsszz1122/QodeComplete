# magpie-agent-qodecomplete

[QodeComplete](https://github.com/zzsszz1122/QodeComplete)（Qt Creator 21 的 AI 代码补全插件）的 Magpie **agent** 插件：
在 Magpie 的 **Agents** 页面给 QodeComplete 选一个 Magpie 模型，Magpie 会把网关地址、专属 key 和模型写进
`~/.config/qodecomplete/magpie.json`，QodeComplete 的补全请求随即走 Magpie 网关。

## 要求

- **QodeComplete 1.0.9 或更新版本**（旧版不读 `magpie.json`，选了模型也不会生效）
- Magpie（支持 agent 插件的版本）

## 安装

```sh
magpie plugin add magpie-agent-qodecomplete
```

或在 Magpie 的 **Plugins → Discover → Unofficial** 里找到 QodeComplete 后点安装。

## 使用

1. 打开 Magpie → **Agents** 页面，找到 **QodeComplete** 一行。
2. 在它的模型选择器里选一个 Magpie 模型。
3. Magpie 写入 `~/.config/qodecomplete/magpie.json`：

   ```json
   {
     "model": "deepseek/deepseek-v4-flash",
     "baseUrl": "http://127.0.0.1:3425/v1",
     "apiKey": "magpie-qodecomplete",
     "apiStyle": "chat"
   }
   ```

   | 键 | 含义 |
   |---|---|
   | `model` | 选中的 Magpie 模型 id |
   | `baseUrl` | Magpie 网关的 OpenAI 兼容地址（`gateway.v1`） |
   | `apiKey` | Magpie 给 QodeComplete 的专属 key（按 agent id 计入 Usage） |
   | `apiStyle` | 固定 `"chat"`：QodeComplete 走 Chat Completions |

4. 重启 Qt Creator（之后 Magpie 里换模型，QodeComplete 在下一次补全请求就会使用新值，无需再重启）。
5. Qt Creator → **编辑 → Preferences → QodeComplete**：确认「启用 QodeComplete 补全」已勾选；
   「思考模式」建议选 **强制关闭**（补全场景最快，也避免部分模型只思考不出代码）。

## 它改了什么、怎么恢复

- QodeComplete 的原始配置在 `QtCreator.ini` 的 `[QodeComplete]` 段（Qt Creator 自己的设置文件）。
  **Magpie 不会改这个文件。** 它只写 `~/.config/qodecomplete/magpie.json`；
  QodeComplete 1.0.9 每次请求读取这个文件，文件里有的键（`baseUrl` / `apiKey` / `model` / `apiStyle`）覆盖 Qt Creator 设置里的同名字段，
  其余字段仍取自 Qt Creator 设置。
- 在 Magpie 里把 QodeComplete 的模型选回原来的、或关掉 QodeComplete 的开关 → Magpie 把它写进 `magpie.json` 的键删掉 → QodeComplete 自动回到 Qt Creator 设置里的原配置。
- 删除 `magpie.json` 同样会恢复原配置。`QtCreator.ini` 全程不会被修改。
- 「启用 QodeComplete 补全」开关不被覆盖：在 Qt Creator 里关掉它就仍然不补全。

## 说明

- 模型 id 带 `provider/` 前缀（如 `deepseek/deepseek-v4-flash`、`openai/gpt-5`）时，QodeComplete 1.0.9 会先去掉前缀再做推理模型 / 思考开关判定。
- Magpie 网关是否透传 `thinking: {"type": "disabled"}` 取决于上游；不生效时请在 Qt Creator 里把「思考模式」设为强制关闭，或换非思考型模型。
- 不需要了：先关 Magpie 里的开关，再 `magpie plugin remove magpie-agent-qodecomplete`。

Magpie 插件开发文档（agent 章节）：<https://usemagpie.ai/docs/plugins#agents>
QodeComplete 仓库：<https://github.com/zzsszz1122/QodeComplete>
