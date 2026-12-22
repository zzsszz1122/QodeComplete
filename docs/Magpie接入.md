# Magpie 接入（1.0.9）

从 1.0.9 起，QodeComplete 支持由 [Magpie](https://usemagpie.ai)（AI 网关）管理 Base URL / API Key / 模型：
在 Magpie 的 **Agents** 页面给 QodeComplete 选一个 Magpie 模型，Magpie 把地址、key 和模型写进一个 JSON 文件，
QodeComplete 每次补全请求都会读取这个文件，**不需要改 `QtCreator.ini`，也不需要重启 Qt Creator**。

## 原理

QodeComplete 把配置存在 Qt Creator 的设置库里（`%APPDATA%\QtProject\QtCreator.ini` 的 `[QodeComplete]` 段，INI 格式）。
Magpie 的 agent 插件只会写 JSON / YAML / TOML / env 文件，不会写 INI，所以 QodeComplete 额外支持一个 **JSON 覆盖文件**：

```
~/.config/qodecomplete/magpie.json
```

Windows 下即 `C:\Users\<用户名>\.config\qodecomplete\magpie.json`。

| 键 | 含义 | 由谁写入 |
|---|---|---|
| `model` | Magpie 模型 id（如 `deepseek/deepseek-v4-flash`） | Magpie（Agents 页面选择） |
| `baseUrl` | Magpie 网关地址（`gateway.v1`，如 `http://127.0.0.1:3425/v1`） | Magpie（`connect` 返回） |
| `apiKey` | Magpie 给这个 agent 的专属 key（`magpie-qodecomplete`） | Magpie（`connect` 返回） |
| `apiStyle` | `"chat"` 或 `"responses"`；Magpie 写 `"chat"` | Magpie（`connect` 返回） |

规则：

- 文件里**有值的键**优先于 Qt Creator 设置里的同名字段；没有出现的键回落到 Qt Creator 设置。
- 文件不存在、为空、或不是合法 JSON 对象 → 完全按 Qt Creator 设置工作（与 1.0.8 行为一致）。
- Magpie 在 Agents 页面关闭 QodeComplete、或把模型选回原来的值时，会把它写进去的键删掉 → QodeComplete 自动回到原来的配置。
- `QtCreator.ini` 在整个过程中**不会被修改**。
- 「启用 QodeComplete 补全」开关不在覆盖范围内：在 Qt Creator 里关掉它就仍然不补全。

## 安装 Magpie 插件

Magpie 的「agent」分类插件是 `magpie-agent-qodecomplete`：

```sh
magpie plugin add magpie-agent-qodecomplete
```

也可以在 Magpie 的 **Plugins → Discover → Unofficial** 里找到 QodeComplete 后点安装。

> 需要 QodeComplete **1.0.9 或更新版本**；旧版不读 `magpie.json`，在 Magpie 里选了模型也不会生效。

## 使用步骤

1. 安装 QodeComplete 1.0.9 并确认插件可用（见 [安装教程](安装教程.md)）。
2. 在 Magpie 的 **Agents** 页面找到 **QodeComplete** 一行，选择一个 Magpie 模型。
3. 检查 `~/.config/qodecomplete/magpie.json` 已生成，包含上表四个键。
4. 打开 Qt Creator → **编辑 → Preferences → QodeComplete**，确认：
   - 「启用 QodeComplete 补全」已勾选
   - 「思考模式」建议选 **强制关闭**（最快，且避免部分模型只思考不出代码）
5. 在任意源文件里写代码触发补全。请求会发到 `{baseUrl}/chat/completions`，`Authorization: Bearer {apiKey}`，`model` 为 `{model}`。
6. 在 Magpie 的 Usage 里可以看到 `qodecomplete` 的请求记录（key 为 `magpie-qodecomplete`）。

## 恢复 / 卸载

- 在 Magpie 的 Agents 页面把 QodeComplete 的模型选回原来的（或关掉开关）→ `~/.config/qodecomplete/magpie.json` 里 Magpie 写的键被删除 → QodeComplete 回到 Qt Creator 设置里的 Base URL / API Key / 模型。
- `magpie plugin remove magpie-agent-qodecomplete` 卸载 Magpie 插件；`magpie.json` 里残留的键可以手动删除，或直接删掉整个文件。
- 之后 QodeComplete 设置页里原来的配置仍然完好。

## 手动配置（不用 Magpie 插件也能用）

自己创建 `~/.config/qodecomplete/magpie.json` 即可，例如：

```json
{
  "baseUrl": "http://127.0.0.1:3425/v1",
  "apiKey": "sk-xxx",
  "model": "deepseek/deepseek-v4-flash",
  "apiStyle": "chat"
}
```

只写部分键也可以（其余字段仍取自 Qt Creator 设置）。删除该文件即恢复。

## 设置页与覆盖文件的关系

覆盖文件生效时，Qt Creator 的 QodeComplete 设置页显示的是 `QtCreator.ini` 里**保存的值**（不是覆盖值），
这是正常的：设置页管的是保存值，「测试连接」「获取模型列表」在覆盖文件生效时会使用覆盖后的有效值。
要在设置页里修改生效的配置，请先在 Magpie 里关闭 QodeComplete 或删除 `magpie.json`。

## 常见问题

**Magpie 里选了模型，补全没变化**

- 确认 QodeComplete 版本 ≥ 1.0.9（1.0.8 不读 `magpie.json`）
- 确认 `~/.config/qodecomplete/magpie.json` 存在且是合法 JSON
- 确认 Qt Creator 里「启用 QodeComplete 补全」已勾选
- 确认 Magpie 正在运行、`baseUrl` 里的端口可达：浏览器/curl 访问 `{baseUrl}/models` 应返回 JSON
- 确认模型 id 在 Magpie 里可用（在 Magpie 的 Agents 页面重新选一次）

**补全很慢 / 只思考不出代码**

- 把 Qt Creator 里「思考模式」设为 **强制关闭**
- Magpie 网关是否透传 `thinking: {"type": "disabled"}` 取决于上游；不生效时请换非思考型模型或使用 Magpie 的 middleware 处理

**只想用 Magpie 但不装它的 agent 插件**

按上面「手动配置」写 `magpie.json` 即可。

## 另见

- Magpie 插件开发文档（agent 章节）：<https://usemagpie.ai/docs/plugins>
- QodeComplete 仓库里的 Magpie 插件包：`magpie/`
