// Gets the game's code, checked against wasm-cache.json: the module compiled while the rest downloads, and the
// Emscripten glue handed to the pthread Workers as one Blob (so each Worker does not fetch it again). Code that differs
// from the list never runs: a mixed upload would run one build's glue against another build's module.
import type { CacheEntry } from "../shared/manifest.ts";
import type { FileVersion } from "../shared/messages.ts";
import type { AudioContextLike } from "./audio.ts";
import type { EngineCalls } from "./Engine/engine-calls.ts";
import type { Host } from "./host.ts";

export type FetchLike = (url: string, init?: RequestInit) => Promise<Response>;

/** A code file the data cache refused: the worker answers 502 with the mismatch it found. */
export function refusedMismatch(response: Response): { expected: FileVersion; got: FileVersion } | null {
  if (response.status !== 502) return null;
  try {
    const header = response.headers.get("X-UE-Mismatch");
    return header ? (JSON.parse(header) as { expected: FileVersion; got: FileVersion }) : null;
  } catch {
    return null;
  }
}

export type CompileHost = Pick<Host, "fetch" | "compileStreaming" | "compile" | "log" | "after"> & {
  readonly signal: AbortSignal;
  /** Let the browser code-cache the module (ue-wasm-code-cache). */
  readonly keepCodeCache: boolean;
  /** The module came short or with an error status: the card names it. */
  fileProblem(status: number, got: number): void;
};

/** A retry that receives no bytes for this long ends the start with the file card instead of waiting forever. */
export const RETRY_STALL_MS = 30_000;

/**
 * Compiles the module as it downloads. It is fetched with force-cache: the HTTP cache keeps it across visits, and the
 * list's version query makes a new build a new URL. A failed streaming compile retries from the bytes once.
 */
export function compileEarly(host: CompileHost, module: CacheEntry): Promise<WebAssembly.Module> {
  const url = `${module.url}?v=${module.sha256}`;
  const first = host.fetch(url, { cache: "force-cache", credentials: "same-origin", signal: host.signal });
  // A Response without a URL is not code-cached: otherwise Chrome serializes the module again and again as functions
  // tier up, over 100 ms each time on the page's thread, while the game runs.
  const body = host.keepCodeCache ? first : first.then(withoutUrl);
  return host.compileStreaming(body).catch(async (error: unknown) => {
    if (host.signal.aborted) throw error;
    host.log("PAGE WASM_EARLY compile failed, compiling from bytes: " + String(error));
    const { status, bytes } = await fetchRetry(host, url);
    if (status < 200 || status >= 300) host.fileProblem(status, -1);
    else if (bytes.byteLength < module.size) host.fileProblem(status, bytes.byteLength);
    return host.compile(bytes);
  });
}

/** The same body without the URL; an error status or a missing body passes through for the retry to report. */
function withoutUrl(response: Response): Response {
  if (!response.ok || !response.body) return response;
  return new Response(response.body, { status: 200, headers: { "Content-Type": "application/wasm" } });
}

/**
 * The retry skips the HTTP cache: the aborted load can leave its cache entry locked, and a cached request would wait
 * on it. A stall (no bytes for RETRY_STALL_MS) aborts it and reports the module as incomplete.
 */
async function fetchRetry(host: CompileHost, url: string): Promise<{ status: number; bytes: ArrayBuffer }> {
  const stall = new AbortController();
  let got = 0;
  const arm = (): (() => void) =>
    host.after(RETRY_STALL_MS, () => {
      stall.abort();
    });
  let cancel = arm();
  const progress = (): void => {
    cancel();
    cancel = arm();
  };
  try {
    const signal = AbortSignal.any([host.signal, stall.signal]);
    const response = await host.fetch(url, { cache: "no-store", credentials: "same-origin", signal });
    progress();
    const chunks: Uint8Array[] = [];
    const reader = response.body?.getReader();
    for (let part = await reader?.read(); part && !part.done; part = await reader?.read()) {
      chunks.push(part.value);
      got += part.value.byteLength;
      progress();
    }
    return { status: response.status, bytes: joined(chunks, got) };
  } catch (error) {
    if (stall.signal.aborted && !host.signal.aborted) {
      host.log(`PAGE WASM_EARLY retry stalled after ${String(got)} bytes`);
      host.fileProblem(0, got);
    }
    throw error;
  } finally {
    cancel();
  }
}

function joined(chunks: readonly Uint8Array[], size: number): ArrayBuffer {
  const out = new Uint8Array(size);
  let at = 0;
  for (const chunk of chunks) {
    out.set(chunk, at);
    at += chunk.byteLength;
  }
  return out.buffer;
}

export type GlueResult =
  | { readonly type: "ok"; readonly text: string }
  | { readonly type: "mismatch"; readonly got: FileVersion }
  | { readonly type: "failed"; readonly error: string };

/** The glue, fetched and checked; a body that differs is fetched once more past every cache before it counts. */
export async function fetchGlue(
  fetch: FetchLike,
  listed: CacheEntry,
  sha256: Digest,
  log: (line: string) => void,
): Promise<GlueResult> {
  let firstGot: FileVersion | null = null;
  for (const cache of ["default", "reload"] as const) {
    try {
      const response = await fetch(listed.url, { cache });
      const refused = refusedMismatch(response);
      if (refused) return { type: "mismatch", got: refused.got };
      if (!response.ok) throw new Error("HTTP " + String(response.status));
      const bytes = await response.arrayBuffer();
      const got = await differs(bytes, listed, sha256);
      if (!got) return { type: "ok", text: new TextDecoder().decode(bytes) };
      firstGot = got;
      log(
        `PAGE MISMATCH ${listed.url}: ${String(got.size)} bytes sha256 ${got.sha256}, the list says ${String(listed.size)} bytes sha256 ${listed.sha256}; fetching it again`,
      );
    } catch (error) {
      // A glue that differed once is never run, even when the second fetch fails.
      if (firstGot) return { type: "mismatch", got: firstGot };
      // A network error gets one more try: Chrome may stop a just-installed worker while it relays the glue.
      if (cache === "reload") return { type: "failed", error: String(error) };
      log(`PAGE SCRIPT fetch failed, trying once more: ${String(error)}`);
    }
  }
  return { type: "mismatch", got: firstGot ?? { size: 0, sha256: "" } };
}

/** The Module fields the engine reads (Source/: WasmApplication, WasmStartup, WasmIoWorker) and the callbacks it calls. */
export interface EngineModule {
  arguments: string[];
  canvas: unknown;
  canvasScale: number;
  sceneScale?: number;
  wasmManifest: { path: string; url: string; size: number; late?: boolean }[];
  /** ue-stage-chunk-kb: KiB per stage fetch (WasmPlatformFile.cpp); 0 keeps WasmFS's default. */
  stageFetchChunkKB: number;
  locateFile: (file: string) => string;
  mainScriptUrlOrBlob?: string;
  instantiateWasm?: (
    imports: WebAssembly.Imports,
    done: (instance: WebAssembly.Instance, module: WebAssembly.Module) => void,
  ) => object;
  print: (text: string) => void;
  printErr: (text: string) => void;
  onAbort: (what: unknown) => void;
  onExit: (code: number) => void;
  onRuntimeInitialized: () => void;
  /** False when the browser refuses OPFS (a Safari private window): the engine keeps what it writes in memory. */
  ueOpfs?: boolean;
  ueWebPage?: { wanted: boolean; lock(): void };
  ueWebPageWanted?: boolean;
  /** What the engine's EM_JS calls forward to, set before the engine starts. */
  ueEngineCalls?: EngineCalls;
  /** The engine's AudioContext (AudioMixerWebAudio.cpp). */
  ueAudioContext?: AudioContextLike;
  ueCrash?: unknown;
}

/** Hands the early-compiled module to Emscripten instead of letting it fetch and compile again. */
export function instantiateFrom(
  compiled: Promise<WebAssembly.Module>,
  instantiate: (m: WebAssembly.Module, imports: WebAssembly.Imports) => Promise<WebAssembly.Instance>,
  failed: (error: unknown) => void,
): NonNullable<EngineModule["instantiateWasm"]> {
  return (imports, done) => {
    compiled
      .then(async (module) => {
        done(await instantiate(module, imports), module);
      })
      .catch(failed);
    return {};
  };
}

// Whether a game file's bytes are the ones wasm-cache.json lists.
export type Digest = (bytes: ArrayBuffer) => Promise<ArrayBuffer>;

export const hex = (bytes: ArrayBuffer): string =>
  [...new Uint8Array(bytes)].map((b) => b.toString(16).padStart(2, "0")).join("");

/** The version the bytes are, or null when they match the listed one. */
export async function differs(bytes: ArrayBuffer, listed: CacheEntry, sha256: Digest): Promise<FileVersion | null> {
  const got = hex(await sha256(bytes));
  return got === listed.sha256.toLowerCase() && bytes.byteLength === listed.size
    ? null
    : { size: bytes.byteLength, sha256: got };
}

export interface Mismatch {
  readonly kind: "code" | "data";
  readonly url: string;
  readonly expected: FileVersion;
  readonly got: FileVersion;
}

export const mismatchText = (m: Mismatch, path: string): string =>
  `${path} is ${String(m.got.size)} bytes, sha256 ${m.got.sha256}; wasm-cache.json lists ${String(m.expected.size)} bytes, sha256 ${m.expected.sha256}`;

/** A worker's report is this page's only when it names a file this page lists, at the version it lists. */
export function ownMismatch(m: Mismatch, files: readonly CacheEntry[], resolve: (url: string) => string): boolean {
  const target = resolve(m.url);
  const listed = files.find((f) => resolve(f.url) === target);
  return !!listed && listed.sha256.toLowerCase() === m.expected.sha256.toLowerCase() && listed.size === m.expected.size;
}

/** The game's glue and module: <project>/Binaries/Wasm/<game>[-Wasm-<Config>].js|.wasm, as the cache list names them. */
export function gameBinary(
  files: readonly CacheEntry[],
  project: string,
  game: string,
  extension: "js" | "wasm",
): CacheEntry | null {
  const name = new RegExp(`^${game.replace(/[.*+?^${}()|[\]\\]/g, "\\$&")}(?:-Wasm-[A-Za-z]+)?\\.${extension}$`);
  return (
    files.find((f) => f.url.startsWith(project + "/Binaries/Wasm/") && name.test(f.url.split("/").pop() ?? "")) ?? null
  );
}
