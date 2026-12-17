// The page's entry point and the only module that touches window: it builds the Host from the browser and starts boot.
import { STRINGS } from "../strings.ts";
import { boot } from "./boot.ts";
import { readConfig } from "./config.ts";
import { makeEngineCalls } from "./Engine/engine-calls.ts";
import type { AdapterLike, Host, StorageLike } from "./host.ts";
import { HIDDEN_RENDERER } from "./gpu.ts";
import { keepRightClick, makePageHook } from "./input.ts";
import { languagesOf, makeTranslate } from "./messages.ts";
import type { EngineModule } from "./module-loader.ts";
import { PageLog } from "./page-wiring.ts";
import { bumpSafeInsetEpoch, SAFE_INSET_PROBES } from "./safe-insets.ts";
import { keepSessionOpen, LOG_HEADERS, LogForwarder, logLine, type EventSourceLike } from "./session.ts";
import { PageView } from "./view.ts";

// index.html's inline check reads this: a page whose module never ran was refused by the host (a wrong MIME type).
document.documentElement.dataset["ueRan"] = "1";

const meta = (name: string): string | null =>
  document.querySelector<HTMLMetaElement>(`meta[name="${name}"]`)?.content ?? null;
const configSources = { meta, search: location.search, title: document.title };
const params = readConfig(configSources).params;
const pageLog = new PageLog();
const forwarder = params.session ? sessionForwarder() : null;
captureConsole();
const pageSettings = readConfig(configSources).settings;
if (params.harness || pageSettings["ue-orientation"] === "any")
  document.documentElement.classList.add("any-orientation");
if (/Android/.test(navigator.userAgent)) document.documentElement.classList.add("android");
// Safari zooms the page on a pinch, which the game's own touch input should get.
for (const type of ["gesturestart", "gesturechange", "gestureend"])
  document.addEventListener(
    type,
    (e) => {
      e.preventDefault();
    },
    { passive: false },
  );

/** The value run returns, or fallback when it throws (storage off, a sandboxed frame, an API the browser lacks). */
function attempt<T>(run: () => T, fallback: T): T {
  try {
    return run();
  } catch {
    return fallback;
  }
}

function sessionForwarder(): LogForwarder {
  keepSessionOpen((url) => attempt(() => new EventSource(url) as unknown as EventSourceLike, null));
  return new LogForwarder({
    post: (url, body) => fetch(url, { method: "POST", headers: LOG_HEADERS, body }),
    after: (ms, run) => setTimeout(run, ms),
  });
}

/** Every console line goes to the page log (for the log download) and, in a session, to the server. */
function captureConsole(): void {
  for (const level of ["log", "info", "warn", "error"] as const) {
    const write = console[level].bind(console);
    console[level] = (...items: unknown[]) => {
      write(...items);
      const text = logLine(items);
      pageLog.add(level, text, performance.now() / 1000);
      forwarder?.line(text);
    };
  }
}

function storage(store: () => Storage): StorageLike {
  return {
    get: (key) => attempt(() => store().getItem(key), null),
    set: (key, value) =>
      attempt(() => {
        store().setItem(key, value);
        return true;
      }, false),
    remove: (key) => {
      attempt(() => {
        store().removeItem(key);
      }, undefined);
    },
  };
}

const canvas = document.getElementById("canvas") as HTMLCanvasElement;
keepRightClick(canvas);
const t = makeTranslate(languagesOf(navigator.language), STRINGS);
const after = (ms: number, run: () => void): (() => void) => {
  const id = setTimeout(run, ms);
  return () => {
    clearTimeout(id);
  };
};
let engine: EngineModule | null = null;
const gpu = (navigator as Navigator & { gpu?: { requestAdapter(o: object): Promise<AdapterLike | null> } }).gpu;
const uaData = (
  navigator as Navigator & {
    userAgentData?: { brands: { brand: string; version: string }[]; mobile: boolean; platform: string };
  }
).userAgentData;

function frame(): { framed: boolean; parent: string } {
  const framed = attempt(() => window.self !== window.top, true);
  // Firefox has no location.ancestorOrigins, though lib.dom types it as always present
  const ancestors = (location as { ancestorOrigins?: DOMStringList }).ancestorOrigins;
  return { framed, parent: framed ? (ancestors?.[0] ?? "") : "" };
}

function probeWebGl(): { renderer: string | null; fastContext: boolean | null } {
  try {
    const context = (attributes: WebGLContextAttributes): WebGLRenderingContext | WebGL2RenderingContext | null => {
      const c = document.createElement("canvas");
      return c.getContext("webgl2", attributes) ?? c.getContext("webgl", attributes);
    };
    const release = (gl: WebGLRenderingContext | null): void => gl?.getExtension("WEBGL_lose_context")?.loseContext();
    const gl = context({});
    if (!gl) return { renderer: null, fastContext: null };
    const info = gl.getExtension("WEBGL_debug_renderer_info");
    const renderer = String(gl.getParameter(info ? info.UNMASKED_RENDERER_WEBGL : gl.RENDERER) ?? "").slice(0, 160);
    release(gl);
    if (renderer && !HIDDEN_RENDERER.test(renderer)) return { renderer, fastContext: null };
    const fast = context({ failIfMajorPerformanceCaveat: true });
    release(fast);
    return { renderer, fastContext: !!fast };
  } catch {
    return { renderer: "", fastContext: null };
  }
}

function loadScript(src: string): Promise<boolean> {
  return new Promise((resolve) => {
    const script = document.createElement("script");
    script.src = src;
    script.onload = () => {
      resolve(true);
    };
    script.onerror = () => {
      resolve(false);
    };
    document.head.append(script);
  });
}

async function startEngine(glue: string, module: EngineModule): Promise<void> {
  const url = URL.createObjectURL(new Blob([glue], { type: "text/javascript" }));
  module.mainScriptUrlOrBlob = url; // the pthread Workers load the glue from this Blob instead of the network
  module.canvas = canvas;
  const page = makePageHook(canvas, () => document.pointerLockElement !== null, module.ueWebPageWanted === true);
  const onEscape = (key: "down" | "up") => (e: KeyboardEvent) => {
    if (e.key === "Escape" && !e.repeat) page.escape(key);
  };
  window.addEventListener("keydown", onEscape("down"), { capture: true });
  window.addEventListener("keyup", onEscape("up"), { capture: true });
  window.addEventListener("blur", () => {
    page.escape("lost");
  });
  // A click means Esc is no longer held, even if its release never reached the page
  window.addEventListener(
    "pointerdown",
    () => {
      page.escape("lost");
    },
    { capture: true },
  );
  document.addEventListener("pointerlockchange", () => {
    // A request already sent when input was released can still be granted
    if (document.pointerLockElement) {
      if (!page.wanted) document.exitPointerLock();
    } else {
      page.unlocked();
    }
  });
  module.ueWebPage = page;
  module.ueEngineCalls = makeEngineCalls(module, document);
  module.ueOpfs = await opfsRoot().then(
    () => true,
    () => false,
  );
  engine = module;
  if (!(await loadScript(url))) throw new Error("The game script could not be run");
  const create = (window as unknown as { createUEModule?: (m: EngineModule) => Promise<unknown> }).createUEModule;
  if (!create) throw new Error("The game script defines no createUEModule");
  await create(module);
}

/** OPFS's root, which a Safari private window refuses. */
async function opfsRoot(): Promise<FileSystemDirectoryHandle> {
  return navigator.storage.getDirectory();
}

async function readOpfs(path: readonly string[]): Promise<string> {
  let dir = await opfsRoot();
  for (const name of path.slice(0, -1)) dir = await dir.getDirectoryHandle(name);
  const file = await dir.getFileHandle(path[path.length - 1] ?? "");
  return (await file.getFile()).text();
}

async function deflate(bytes: Uint8Array): Promise<Uint8Array | null> {
  if (typeof CompressionStream !== "function") return null;
  try {
    const stream = new Blob([bytes as BlobPart]).stream().pipeThrough(new CompressionStream("deflate"));
    return new Uint8Array(await new Response(stream).arrayBuffer());
  } catch {
    return null;
  }
}

const loads = new AbortController();
const host: Host = {
  config: configSources,
  facts: {
    ua: {
      userAgent: navigator.userAgent,
      maxTouchPoints: navigator.maxTouchPoints,
      ...(uaData ? { brands: uaData.brands, uaMobile: uaData.mobile, uaPlatform: uaData.platform } : {}),
    },
    language: navigator.language,
    href: location.href,
    scope: new URL("./", location.href).href,
    folder: decodeURIComponent(location.pathname.split("/").slice(-2, -1)[0] ?? ""),
    secureContext: window.isSecureContext,
    crossOriginIsolated: window.crossOriginIsolated && typeof SharedArrayBuffer !== "undefined",
    frame: frame(),
    webAssembly: typeof WebAssembly === "object",
    webgpu: !!gpu,
    webkitBefore27: typeof (WebAssembly as unknown as { Suspending?: unknown }).Suspending !== "function",
    deviceMemoryGb: (navigator as Navigator & { deviceMemory?: number }).deviceMemory ?? null,
    cpus: navigator.hardwareConcurrency || 0,
    devicePixelRatio: window.devicePixelRatio,
    canvasCss: { width: canvas.clientWidth, height: canvas.clientHeight },
    timeOrigin: performance.timeOrigin,
  },
  view: new PageView(document, t, after),
  session: storage(() => window.sessionStorage),
  local: storage(() => window.localStorage),
  container: "serviceWorker" in navigator ? navigator.serviceWorker : null,
  fetch: (url, init) => fetch(url, init),
  loads,
  now: () => performance.now(),
  after,
  every: (ms, run) => {
    const id = setInterval(run, ms);
    return () => {
      clearInterval(id);
    };
  },
  log: (line) => {
    console.log(line);
  },
  validate: (bytes) => attempt(() => WebAssembly.validate(bytes as BufferSource), false),
  digest: (algorithm, bytes) => crypto.subtle.digest(algorithm, bytes as BufferSource),
  random: (n) => crypto.getRandomValues(new Uint8Array(n)),
  deflate,
  requestAdapter: () => (gpu ? gpu.requestAdapter({ powerPreference: "high-performance" }) : Promise.resolve(null)),
  probeWebGl,
  reload: () => {
    location.reload();
  },
  on: (event, listener) => {
    window.addEventListener(event, (e) => {
      listener((e as CustomEvent).detail);
    });
  },
  dispatch: (event, detail) => window.dispatchEvent(new CustomEvent(event, { detail })),
  gestures: (onGesture, onBlur) => {
    const types = ["pointerdown", "touchstart", "touchend", "keydown", "click"];
    const gesture = (e: Event): void => {
      onGesture(e.type === "keydown");
    };
    for (const type of types) window.addEventListener(type, gesture, true);
    window.addEventListener("blur", onBlur);
    return () => {
      for (const type of types) window.removeEventListener(type, gesture, true);
      window.removeEventListener("blur", onBlur);
    };
  },
  onVisibility: (listener) => {
    document.addEventListener("visibilitychange", () => {
      listener(document.visibilityState === "hidden");
    });
    window.addEventListener("pagehide", () => {
      listener(true);
    });
    window.addEventListener("pageshow", () => {
      listener(document.visibilityState === "hidden");
    });
  },
  onUncaught: (listener) => {
    const isTrap = (e: unknown): boolean => e instanceof WebAssembly.RuntimeError;
    window.addEventListener("error", (e) => {
      listener(e.message, e.error instanceof Error ? (e.error.stack ?? "") : "", isTrap(e.error));
    });
    window.addEventListener("unhandledrejection", (e) => {
      const reason: unknown = e.reason;
      listener(String(reason), reason instanceof Error ? (reason.stack ?? "") : "", isTrap(reason));
    });
  },
  onKeyDown: (listener) => {
    window.addEventListener(
      "keydown",
      (e) => {
        if (listener(e)) e.preventDefault();
      },
      { capture: true },
    );
  },
  visible: () => document.visibilityState === "visible",
  focused: () => document.hasFocus(),
  activated: () => navigator.userActivation.hasBeenActive,
  standalone: () =>
    (navigator as Navigator & { standalone?: boolean }).standalone === true ||
    window.matchMedia("(display-mode: standalone)").matches,
  compileStreaming: (response) => WebAssembly.compileStreaming(response),
  compile: (bytes) => WebAssembly.compile(bytes),
  instantiate: (module, imports) => WebAssembly.instantiate(module, imports),
  startEngine,
  sizeCanvas: (width, height) => {
    canvas.width = width;
    canvas.height = height;
  },
  onCanvasResize: (listener) => {
    new ResizeObserver(() => {
      listener(canvas.clientWidth, canvas.clientHeight);
    }).observe(canvas);
  },
  watchSafeInsets: () => {
    for (const style of SAFE_INSET_PROBES) {
      const probe = document.createElement("div");
      probe.setAttribute("aria-hidden", "true");
      probe.style.cssText = style;
      document.body.appendChild(probe);
      new ResizeObserver(() => {
        bumpSafeInsetEpoch(window as unknown as Record<string, unknown>);
      }).observe(probe);
    }
  },
  publish: (globals) => {
    Object.assign(window, globals);
  },
  engine: () => engine,
  engineLogFile: () => (window as unknown as { ueLogFile?: unknown }).ueLogFile,
  extraArgs: () => (window as unknown as { ueExtraArgs?: unknown }).ueExtraArgs,
  watchWorkers: (add) => {
    const Native = window.Worker;
    const Tracked = function (this: unknown, url: string | URL, options?: WorkerOptions): Worker {
      return add<Worker>(new Native(url, options));
    } as unknown as typeof Worker;
    Tracked.prototype = Native.prototype;
    window.Worker = Tracked;
  },
  loadScript,
  persistStorage: () => navigator.storage.persist().catch(() => false),
  readOpfs,
  saveText: (name, text) => {
    const link = document.createElement("a");
    link.href = URL.createObjectURL(new Blob([text], { type: "text/plain" }));
    link.download = name;
    link.click();
  },
  copy: (text) => navigator.clipboard.writeText(text),
  post: async (url, type, body, keepalive) => {
    const response = await fetch(url, {
      method: "POST",
      mode: "cors",
      keepalive,
      credentials: "omit",
      referrerPolicy: "no-referrer",
      headers: { "Content-Type": type },
      body: body as BodyInit,
    });
    return {
      status: response.status,
      requestId: response.headers.get("X-Epic-Correlation-ID") ?? response.headers.get("X-Request-ID"),
    };
  },
  releaseInput: () => {
    // The game no longer wants the mouse, so a lock request still waiting on Esc or a retry does not take it back
    if (engine?.ueWebPage) engine.ueWebPage.wanted = false;
    if (document.pointerLockElement) document.exitPointerLock();
    if (document.fullscreenElement) void document.exitFullscreen().catch(() => undefined);
  },
  mediaState: (state) => {
    navigator.mediaSession.playbackState = state;
  },
};

// Escape leaves fullscreen; the keyboard lock the game took goes with it.
document.addEventListener("fullscreenchange", () => {
  const keyboard = (navigator as Navigator & { keyboard?: { unlock(): void } }).keyboard;
  if (!document.fullscreenElement) keyboard?.unlock();
});

void boot(host, pageLog).catch((error: unknown) => {
  console.error(`HARNESS ABORT page start: ${String(error)}`);
});
