import { expect, test } from "bun:test"
import { agent, connect } from "./qodecomplete.agent.js"

test("declares where QodeComplete keeps its model", () => {
  expect(agent).toMatchObject({
    id: "qodecomplete",
    config: "~/.config/qodecomplete/magpie.json",
    model: "model",
  })
})

test("uses the icon the package gives it", async () => {
  const pkg = await Bun.file(new URL("./package.json", import.meta.url)).json()
  expect(agent.icon).toBe(pkg.magpie.icon)
})

test("points QodeComplete at the magpie gateway", () => {
  const out = connect({
    gateway: { url: "http://127.0.0.1:3425", v1: "http://127.0.0.1:3425/v1", key: "magpie-qodecomplete" },
    model: { id: "deepseek/deepseek-v4-flash" },
  })
  expect(out).toEqual({
    baseUrl: "http://127.0.0.1:3425/v1",
    apiKey: "magpie-qodecomplete",
    apiStyle: "chat",
  })
})

test("refuses to connect without a gateway", () => {
  expect(() => connect({})).toThrow()
})
