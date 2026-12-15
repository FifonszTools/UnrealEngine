// Everything the page takes from the browser, as one interface: main.ts builds it from window, and boot.ts and the
// runtime use nothing else, so they read as a sequence and a test can drive them with fakes.
import type { ConfigSources } from "./config.ts";
import type { WorkerContainerLike } from "./data-cache.ts";
import type { UaSources } from "./device.ts";
import type { AdapterInfoLike, WebGlProbe } from "./gpu.ts";
import type { BenchAdapter } from "./gpu-bench.ts";
import type { EngineModule, FetchLike } from "./module-loader.ts";
import type { PageView } from "./view.ts";

export interface AdapterLike extends BenchAdapter {
  readonly info?: AdapterInfoLike;
  readonly features: { has(name: string): boolean; [Symbol.iterator](): Iterator<string> };
  readonly limits: object;
}

export interface Terminable {
  terminate(): void;
}

export interface StorageLike {
  get(key: string): string | null;
  /** False when the browser refused (storage off, private window). */
  set(key: string, value: string): boolean;
  remove(key: string): void;
}

export interface PageFacts {
  readonly ua: UaSources;
  readonly language: string;
  readonly href: string;
  /** The page's folder URL, which is the data cache's scope. */
  readonly scope: string;
  /** The folder's name (for the file:// message). */
  readonly folder: string;
  readonly secureContext: boolean;
  readonly crossOriginIsolated: boolean;
  readonly frame: { readonly framed: boolean; readonly parent: string };
  readonly webAssembly: boolean;
  readonly webgpu: boolean;
  /** WebKit before 27 (no WebAssembly.Suspending). */
  readonly webkitBefore27: boolean;
  readonly deviceMemoryGb: number | null;
  readonly cpus: number;
  readonly devicePixelRatio: number;
  readonly canvasCss: { readonly width: number; readonly height: number };
  /** performance.timeOrigin. */
  readonly timeOrigin: number;
}

export interface Host {
  readonly config: ConfigSources;
  readonly facts: PageFacts;
  readonly view: PageView;
  readonly session: StorageLike;
  readonly local: StorageLike;
  /** navigator.serviceWorker, where the page may use one. */
  readonly container: WorkerContainerLike | null;
  readonly fetch: FetchLike;
  /** Aborted at a stop the game cannot get past: the module download goes with it. */
  readonly loads: AbortController;

  now: () => number;
  after: (ms: number, run: () => void) => () => void;
  every: (ms: number, run: () => void) => () => void;
  log: (line: string) => void;
  validate: (bytes: Uint8Array) => boolean;
  digest: (algorithm: "SHA-1" | "SHA-256", bytes: ArrayBuffer | Uint8Array) => Promise<ArrayBuffer>;
  random: (bytes: number) => Uint8Array;
  deflate: (bytes: Uint8Array) => Promise<Uint8Array | null>;
  requestAdapter: () => Promise<AdapterLike | null>;
  probeWebGl: () => WebGlProbe;
  reload: () => void;

  /** Listens for a window event; detail is the CustomEvent's. */
  on: (event: string, listener: (detail: unknown) => void) => void;
  dispatch: (event: string, detail: object) => void;
  /** Uncaught errors and unhandled rejections on the main thread: the message, its stack, and whether it is a wasm trap. */
  onUncaught: (listener: (message: string, stack: string, runtimeError: boolean) => void) => void;
  /** Calls back on each gesture (key true for a key) and on blur; returns a function that stops listening. */
  gestures: (onGesture: (key: boolean) => void, onBlur: () => void) => () => void;
  /** The tab was hidden (true) or shown (false): visibilitychange, pagehide and pageshow. */
  onVisibility: (listener: (hidden: boolean) => void) => void;
  /** Every keydown, first; the listener returns true to keep the key from the browser. */
  onKeyDown: (listener: (key: { key: string; altKey: boolean; ctrlKey: boolean; metaKey: boolean }) => boolean) => void;
  visible: () => boolean;
  focused: () => boolean;
  activated: () => boolean;
  standalone: () => boolean;

  compileStreaming: (response: Promise<Response>) => Promise<WebAssembly.Module>;
  compile: (bytes: ArrayBuffer) => Promise<WebAssembly.Module>;
  instantiate: (module: WebAssembly.Module, imports: WebAssembly.Imports) => Promise<WebAssembly.Instance>;
  /** The canvas's drawing buffer, in device pixels. */
  sizeCanvas: (width: number, height: number) => void;
  /** Calls the listener with the canvas's CSS size whenever it changes (a resized window, a turned phone). */
  onCanvasResize: (listener: (cssWidth: number, cssHeight: number) => void) => void;
  /** Counts the changes of the device's safe-area insets on the page global SAFE_INSET_EPOCH, which the engine polls. */
  watchSafeInsets: () => void;
  /** Runs the glue (a classic script defining createUEModule) from a Blob URL and starts the engine with this Module. */
  startEngine: (glue: string, module: EngineModule) => Promise<void>;
  /** What the glue reads before it makes its pthread pool (globalThis.ueProfile), and the engine's hooks. */
  publish: (globals: Readonly<Record<string, unknown>>) => void;
  /** The engine's Module once it runs (its ueCrash, ueAudioContext, ueWebPage). */
  engine: () => EngineModule | null;
  /** globalThis.ueLogFile, which the engine sets. */
  engineLogFile: () => unknown;
  /** window.ueExtraArgs, which a project's page script may set. */
  extraArgs: () => unknown;

  /** Calls back with every Worker made from now on (the engine's pthreads), so a stop can end them. */
  watchWorkers: (add: <W extends Terminable>(worker: W) => W) => void;
  loadScript: (url: string) => Promise<boolean>;
  persistStorage: () => Promise<boolean>;
  readOpfs: (path: readonly string[]) => Promise<string>;
  saveText: (name: string, text: string) => void;
  copy: (text: string) => Promise<void>;
  post: (
    url: string,
    type: string,
    body: Uint8Array,
    keepalive: boolean,
  ) => Promise<{ status: number; requestId: string | null }>;
  /** Leaves pointer lock and fullscreen: the player needs the cursor for a card. */
  releaseInput: () => void;
  mediaState: (state: "paused" | "none") => void;
}
