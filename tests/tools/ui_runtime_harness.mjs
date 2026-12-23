// Runs the generated game page runtime or preview mock in a tiny Node sandbox.
// No browser libraries: the runtime only needs a handful of DOM hooks here.
import { readFileSync } from 'node:fs'
import vm from 'node:vm'

const mode = process.argv[2]
const extra = process.argv[3] ? JSON.parse(process.argv[3]) : null
const html = readFileSync(0, 'utf8')

function lastScript() {
  const scripts = [...html.matchAll(/<script(?:\s[^>]*)?>([\s\S]*?)<\/script>/g)]
  if (scripts.length === 0) throw new Error('generated page has no script')
  return scripts[scripts.length - 1][1]
}

function scriptById(id) {
  const pattern = new RegExp(`<script id="${id}">([\\s\\S]*?)<\\/script>`)
  const match = html.match(pattern)
  if (!match) throw new Error(`missing script ${id}`)
  return match[1]
}

async function tick() {
  for (let index = 0; index < 12; index += 1) await Promise.resolve()
}

async function runtime() {
  const slots = extra?.slots ?? []
  const malformedFirst = extra?.malformedFirst === true
  const warnings = []
  const timers = []
  const slotNodes = slots.map((entry) => ({
    textContent: entry.text,
    style: {},
    getAttribute(name) {
      return name === 'data-slot' ? entry.slot : null
    },
    addEventListener() {},
  }))
  const stage = { style: {} }
  let requestCount = 0
  let hud = [{ slot: slots[0].slot, text: '运行时文本' }]
  const sandbox = {
    console: malformedFirst
      ? {
          log: console.log,
          error: console.error,
          warn: (...args) => warnings.push(args.map(String).join(' ')),
        }
      : console,
    innerWidth: 1280,
    innerHeight: 720,
    setInterval(callback, ms) {
      timers.push({ callback, ms })
      return timers.length
    },
    clearInterval() {},
    setTimeout,
    clearTimeout,
    addEventListener() {},
    document: {
      getElementById(id) {
        return id === 'stage' ? stage : null
      },
      querySelectorAll(selector) {
        return selector === '[data-slot]' ? slotNodes : []
      },
    },
    setTimeout, clearTimeout,
    coronaNative: { __rpcEndpoint: () => '23456:test-token' },
    WebSocket: class {
      constructor(url) {
        if (url !== 'ws://127.0.0.1:23456') throw new Error('wrong endpoint')
        this.readyState = 0
        queueMicrotask(() => { this.readyState = 1; this.onopen() })
      }
      send(frame) {
        if (!this.authenticated) {
          if (frame !== 'test-token') throw new Error('missing authentication')
          this.authenticated = true
          return
        }
        const { jsonrpc, id, method } = JSON.parse(frame)
        if (jsonrpc !== '2.0' || method !== 'game.info') throw new Error('invalid request')
        requestCount += 1
        const result = { state: 'playing', ui: false, hud }
        const data = malformedFirst && requestCount === 1
          ? '{bad json' : JSON.stringify({ jsonrpc, id, result })
        queueMicrotask(() => this.onmessage({ data }))
      }
      close() { this.readyState = 3 }
    },
  }
  sandbox.window = sandbox
  vm.runInNewContext(lastScript(), sandbox)

  const runTimer = async (ms) => {
    for (const timer of timers) {
      if (timer.ms === ms) timer.callback()
    }
    await tick()
  }

  await tick()
  const afterPresent = slotNodes[0].textContent
  if (malformedFirst) {
    hud = [{ slot: slots[0].slot, text: '恢复文本' }]
    await runTimer(250)
    return {
      warnings,
      beforeRecovery: afterPresent,
      afterRecovery: slotNodes[0].textContent,
    }
  }
  hud = []
  await runTimer(250)
  const afterAbsent = slotNodes[0].textContent
  return { afterPresent, afterAbsent }
}

async function mock() {
  const messages = []
  const listeners = []
  const sandbox = {
    console,
    parent: {
      postMessage(message) {
        messages.push(message)
      },
    },
    addEventListener(type, callback) {
      if (type === 'message') listeners.push(callback)
    },
  }
  sandbox.window = sandbox
  vm.runInNewContext(scriptById('corona-ui-preview-mock'), sandbox)
  const result = await sandbox.__previewRequest('game.menu', { open: true })
  return { messages, result }
}

let output
if (mode === 'runtime') output = await runtime()
else if (mode === 'mock') output = await mock()
else throw new Error(`unknown mode: ${mode}`)
console.log(JSON.stringify(output))
