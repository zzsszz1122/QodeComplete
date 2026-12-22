// QodeComplete is the AI code completion plugin for Qt Creator 21. It keeps
// BaseUrl / ApiKey / Model in Qt Creator's settings store (QtCreator.ini,
// INI format) which Magpie cannot edit. Since 1.0.9 QodeComplete reads an
// optional JSON overlay at ~/.config/qodecomplete/magpie.json: keys present
// there win over the Qt Creator settings, and removing them brings the
// previous settings back. Magpie writes this overlay.
const icon = "data:image/svg+xml;base64,PHN2ZyB4bWxucz0iaHR0cDovL3d3dy53My5vcmcvMjAwMC9zdmciIHZpZXdCb3g9IjAgMCAzMiAzMiIgd2lkdGg9IjMyIiBoZWlnaHQ9IjMyIj4KICA8cmVjdCB4PSIyIiB5PSI0IiB3aWR0aD0iMjgiIGhlaWdodD0iMjQiIHJ4PSI0IiBmaWxsPSIjM2MzZjQxIi8+CiAgPHBhdGggZD0iTTEyIDExbC01IDUgNSA1IiBmaWxsPSJub25lIiBzdHJva2U9IiM3ZmQxZmYiIHN0cm9rZS13aWR0aD0iMi41IiBzdHJva2UtbGluZWNhcD0icm91bmQiIHN0cm9rZS1saW5lam9pbj0icm91bmQiLz4KICA8cGF0aCBkPSJNMjAgMTFsNSA1LTUgNSIgZmlsbD0ibm9uZSIgc3Ryb2tlPSIjN2ZkMWZmIiBzdHJva2Utd2lkdGg9IjIuNSIgc3Ryb2tlLWxpbmVjYXA9InJvdW5kIiBzdHJva2UtbGluZWpvaW49InJvdW5kIi8+CiAgPHBhdGggZD0iTTE3LjUgOWwtMyAxNCIgZmlsbD0ibm9uZSIgc3Ryb2tlPSIjZmZjZjZlIiBzdHJva2Utd2lkdGg9IjIuNSIgc3Ryb2tlLWxpbmVjYXA9InJvdW5kIi8+Cjwvc3ZnPgo="

export const agent = {
  id: "qodecomplete",
  name: "QodeComplete",
  icon,
  config: "~/.config/qodecomplete/magpie.json",
  format: "json",
  model: "model",
  ua: ["QodeComplete"],
  notice: "Needs QodeComplete 1.0.9 or later. Restart Qt Creator after connecting; completions pick up model changes on the next request. 需要 QodeComplete 1.0.9 或更新版本；连接后重启 Qt Creator，补全在下次请求即会用新模型。",
}

export function connect({ gateway } = {}) {
  if (!gateway?.v1 || !gateway?.key) {
    throw new Error("Magpie gateway is not available")
  }
  return {
    baseUrl: gateway.v1,
    apiKey: gateway.key,
    apiStyle: "chat",
  }
}
