// One whole start against a fake browser: the sequence wires the decisions together as the contract says.
import { test } from "node:test";
import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { boot } from "../../../../Web/page/boot.ts";
import type { Host } from "../../../../Web/page/host.ts";
import type { EngineModule } from "../../../../Web/page/module-loader.ts";
import { PageLog } from "../../../../Web/page/page-wiring.ts";
import { PAGE_SETTINGS } from "../../../../Web/shared/contract.gen.ts";
import { UA } from "./fixtures.ts";

const GLUE = "var createUEModule;";
const sha = (s: string) => createHash("sha256").update(s).digest("hex");
const FILES: Record<string, unknown> = {
  "wasm-manifest.json": [{ path: "/Lyra/Content/Paks/a.pak", url: "Lyra/Content/Paks/a.pak", size: 10 }],
  "wasm-cache.json": [
    { url: "Lyra/Binaries/Wasm/LyraGame.js", size: GLUE.length, sha256: sha(GLUE), pieces: [sha(GLUE)] },
  ],
  "wasm-tiers.json": { shaderPlatforms: ["ES3_1"] },
};

function fakeHost(search: string) {
  const lines: string[] = [];
  const listeners: Record<string, ((d: unknown) => void)[]> = {};
  const view: string[] = [];
  let module: EngineModule | null = null;
  const store = () => {
    const m = new Map<string, string>();
    return {
      get: (k: string) => m.get(k) ?? null,
      set: (k: string, v: string) => (m.set(k, v), true),
      remove: (k: string) => void m.delete(k),
    };
  };
  const metas: Record<string, string> = { "ue-project": "Lyra", "ue-game": "LyraGame" };
  const recordView = new Proxy(
    {},
    {
      get: (_t, name: string) =>
        name === "cardText"
          ? ""
          : (...args: unknown[]) => {
              view.push(`${name} ${JSON.stringify(args[0] ?? "")}`);
            },
    },
  );
  const host = {
    config: { meta: (n: string) => metas[n] ?? (n in PAGE_SETTINGS ? null : null), search, title: "Lyra" },
    facts: {
      ua: { userAgent: UA.chromeWin, maxTouchPoints: 0 },
      language: "en-US",
      href: "https://e.com/g/index.html",
      scope: "https://e.com/g/",
      folder: "g",
      secureContext: true,
      crossOriginIsolated: true,
      frame: { framed: false, parent: "" },
      webAssembly: true,
      webgpu: true,
      webkitBefore27: false,
      deviceMemoryGb: 16,
      cpus: 8,
      devicePixelRatio: 1,
      canvasCss: { width: 1280, height: 720 },
      timeOrigin: 1000.5,
    },
    view: recordView,
    session: store(),
    local: store(),
    container: null,
    fetch: async (url: string) => {
      if (url in FILES) return new Response(JSON.stringify(FILES[url]));
      if (url === "Lyra/Binaries/Wasm/LyraGame.js") return new Response(GLUE);
      if (url === "UECommandLine.txt") return new Response("/Game/Maps/Start -project=x");
      return new Response("", { status: 404 });
    },
    loads: new AbortController(),
    now: () => 5,
    after: () => () => undefined,
    every: () => () => undefined,
    log: (l: string) => lines.push(l),
    validate: () => true,
    digest: async (alg: string, bytes: ArrayBuffer) => {
      const d = createHash(alg.replace("-", "").toLowerCase()).update(new Uint8Array(bytes)).digest();
      return d.buffer.slice(d.byteOffset, d.byteOffset + d.length);
    },
    random: (n: number) => new Uint8Array(n),
    deflate: async () => null,
    requestAdapter: async () => ({
      info: { vendor: "nvidia" },
      features: new Set(["texture-compression-bc"]),
      limits: { maxStorageBuffersPerShaderStage: 10 },
    }),
    probeWebGl: () => ({ renderer: null, fastContext: null }),
    reload: () => lines.push("RELOAD"),
    on: (e: string, l: (d: unknown) => void) => {
      (listeners[e] ??= []).push(l);
    },
    dispatch: (e: string, d: object) => listeners[e]?.forEach((l) => l(d)),
    gestures: () => () => undefined,
    onVisibility: () => undefined,
    onKeyDown: () => undefined,
    onUncaught: () => undefined,
    visible: () => true,
    focused: () => true,
    activated: () => false,
    standalone: () => false,
    compileStreaming: async () => {
      throw new Error("no wasm here");
    },
    compile: async () => {
      throw new Error("no");
    },
    instantiate: async () => {
      throw new Error("no");
    },
    startEngine: async (_glue: string, m: EngineModule) => {
      module = m;
    },
    sizeCanvas: () => undefined,
    publish: () => undefined,
    engine: () => module,
    engineLogFile: () => undefined,
    extraArgs: () => undefined,
    watchWorkers: () => undefined,
    loadScript: async () => true,
    persistStorage: async () => true,
    readOpfs: async () => "",
    saveText: () => undefined,
    copy: async () => undefined,
    post: async () => ({ status: 200, requestId: null }),
    releaseInput: () => undefined,
    mediaState: () => undefined,
  };
  return {
    host: host as unknown as Host,
    lines,
    view,
    module: () => module,
    fire: (e: string, d: unknown = {}) => listeners[e]?.forEach((l) => l(d)),
  };
}

test("a forward-only stage starts the engine with the staged map and the page's switches, and no renderer switch", async () => {
  const f = fakeHost("");
  await boot(f.host, new PageLog());
  const m = f.module();
  assert.ok(m, f.lines.join("\n"));
  assert.equal(m.arguments[0], "/Game/Maps/Start");
  assert.deepEqual(
    m.arguments.filter((a) => /^-WebGPU(No)?(SM5|MobileDeferred)$/i.test(a)),
    [],
  );
  const settings = f.lines.find((l) => l.startsWith("LOADSTEP settings done")) ?? "no settings step";
  assert.ok(!settings.includes("renderer"), settings);
  for (const a of [
    "-NoLogThread",
    "-WebWorkerThreads=2",
    "-resx=1280",
    "-UERunTimeOrigin=1000.500",
    "-WebBrowserLang=en-US",
    "-WebBrowserProfile=Wasm_Windows",
  ])
    assert.ok(m.arguments.includes(a), a);
  assert.ok(!m.arguments.includes("-project=x"));
  assert.deepEqual(m.wasmManifest, [{ path: "/Lyra/Content/Paks/a.pak", url: "Lyra/Content/Paks/a.pak", size: 10 }]);
  assert.ok(f.lines.includes("UE_RUN BOOT page 5"));
});

test("the ready line and the first canvas frame lift the cover", async () => {
  const f = fakeHost("");
  await boot(f.host, new PageLog());
  f.module()?.print("UE_RUN READY");
  f.fire("ue-first-canvas-frame");
  const covers = f.lines.filter((l) => l.startsWith("PAGE COVER")).map((l) => l.split(" ")[2]);
  assert.deepEqual(covers, ["engine", "ready", "lifted"]);
});

test("the ready line and the engine's first frame lift the cover without the frame wait", async () => {
  const f = fakeHost("");
  await boot(f.host, new PageLog());
  f.fire("ue-first-frame");
  f.module()?.print("UE_RUN READY");
  const covers = f.lines.filter((l) => l.startsWith("PAGE COVER")).map((l) => l.split(" ")[2]);
  assert.deepEqual(covers, ["engine", "ready", "lifted"]);
});

test("an engine abort shows the card and an UE_RUN ERROR line", async () => {
  const f = fakeHost("");
  await boot(f.host, new PageLog());
  f.module()?.onAbort("native code called abort()");
  assert.ok(f.lines.some((l) => l.startsWith("UE_RUN ERROR ") && l.includes('"kind":"page"')));
  assert.ok(f.view.some((v) => v.startsWith("card ")));
});

test("?args= in safe mode drops what it may not pass", async () => {
  const f = fakeHost("?args=" + encodeURIComponent("/Game/Maps/Other -ExecCmds=quit"));
  await boot(f.host, new PageLog());
  assert.equal(f.module()?.arguments[0], "/Game/Maps/Other");
  assert.ok(!f.module()?.arguments.includes("-ExecCmds=quit"));
});

test("the engine's exit with code 0 shows the end card and prints UE_RUN DONE 0 once", async () => {
  const f = fakeHost("");
  await boot(f.host, new PageLog());
  f.fire("ue-exit", { code: 0, message: "Thanks!", question: true });
  f.fire("ue-exit", { code: 0 });
  assert.equal(f.lines.filter((l) => l === "UE_RUN DONE 0").length, 1);
  const card = f.view.find((v) => v.startsWith("endCard "));
  assert.match(card ?? "", /"sub":"Thanks!","why":"The game asked a question/);
});

test("a non-zero exit is an error card", async () => {
  const f = fakeHost("");
  await boot(f.host, new PageLog());
  f.fire("ue-exit", { code: 3 });
  assert.ok(f.lines.some((l) => l.startsWith("UE_RUN ERROR ") && l.includes("code 3")));
});
