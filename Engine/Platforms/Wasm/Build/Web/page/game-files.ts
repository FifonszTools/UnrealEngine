// The game's files during the start: the download's byte counts from the data cache, the early module compile, the
// tier's own files, and the glue that starts the engine.
import type { CacheEntry, Tier } from "../shared/manifest.ts";
import { listen, type WorkerContainerLike } from "./data-cache.ts";
import {
  mismatchText,
  ownMismatch,
  type Mismatch,
  compileEarly,
  fetchGlue,
  type EngineModule,
} from "./module-loader.ts";
import { NOTICES } from "./messages.ts";
import { megabytes } from "./cover.ts";
import type { PageRuntime } from "./runtime.ts";
import { isOn } from "./config.ts";

const pathOf = (url: string, base: string): string => {
  try {
    return new URL(url, base).pathname;
  } catch {
    return url;
  }
};

/** Follows the worker's reports for this load: byte counts, its console lines, mismatches and file problems. */
export function trackDownload(rt: PageRuntime, files: readonly CacheEntry[], container: WorkerContainerLike): void {
  const h = rt.host;
  const resolve = (url: string): string => new URL(url, h.facts.href).href;
  const count = new DownloadCount(files, resolve);
  rt.countTier = (tier) => {
    count.addTier(files, tier);
  };
  rt.downloadPending = () =>
    count.done || !count.total ? "" : `${megabytes(count.bytes)} of ${megabytes(count.total)} MB in at ready`;
  let dataMismatches = 0;
  rt.step("download", "active", count.total ? megabytes(count.total) + " MB" : "");
  listen(container, {
    progress: (m) => {
      if (!count.report(m.url, m.loaded) || !count.total) return;
      const what =
        `${megabytes(count.bytes)} of ${megabytes(count.total)} MB` + (m.cached ? " (from this browser)" : "");
      rt.show({
        type: "download",
        text: rt.t("Downloading") + " " + what,
        fraction: 0.05 + (0.7 * count.bytes) / count.total,
        done: count.done,
      });
      rt.step("download", count.done ? "done" : "active", what);
    },
    log: (m) => {
      h.log(m.text);
    },
    mismatch: (m) => {
      if (!ownMismatch(m, files, resolve)) return;
      const text = mismatchText(m, pathOf(m.url, h.facts.href));
      if (m.kind === "code") {
        rt.stop.failKind("mismatch", text);
        return;
      }
      h.log(`PAGE MISMATCH data ${text}; loading on (read from the network, not kept)`);
      if (++dataMismatches === 1) rt.notice(rt.t(NOTICES.dataMismatch), true);
    },
    "file-problem": (m) => {
      rt.stop.fileProblem({
        path: pathOf(m.url, h.facts.scope).slice(1),
        status: m.status,
        expected: m.expected,
        got: m.got,
      });
    },
    "storage-low": () => {
      rt.notice(rt.t(NOTICES.storageLow));
    },
    "sw-off": () => {
      h.log("PAGE SW_OFF: the data cache is off for this site; this load runs uncached");
    },
  });
}

/** Starts compiling the module now, so it is ready when the glue asks for it. */
export function loadCode(rt: PageRuntime, wasm: CacheEntry): Promise<WebAssembly.Module> {
  const h = rt.host;
  rt.marks.mark("wasm_early");
  const compiled = compileEarly(
    {
      ...h,
      signal: h.loads.signal,
      keepCodeCache: isOn(rt.config.settings, "ue-wasm-code-cache"),
      fileProblem: (status, got) => {
        rt.stop.fileProblem({ path: wasm.url, status, expected: wasm.size, got });
      },
    },
    wasm,
  );
  void compiled.then(
    () => {
      rt.marks.mark("wasm_compiled");
      rt.cache?.moduleCompiled(new URL(wasm.url, h.facts.scope).href);
    },
    () => undefined,
  );
  return compiled;
}

/** The tier's own files wait for the module: both at once can exhaust the browser's memory for downloads. */
export function prefetchTierWhenCodeIsIn(rt: PageRuntime, compiled: Promise<unknown>, tier: () => Tier): void {
  const post = (): void => {
    if (rt.stop.isStopped()) return;
    const running = tier();
    rt.countTier(running);
    rt.cache?.prefetchTier(running);
  };
  void compiled.then(post, post);
}

/** Fetches and checks the glue, then starts the engine with it. A glue that differs from the list never runs. */
export async function runGlue(rt: PageRuntime, listed: CacheEntry | null, module: EngineModule): Promise<void> {
  const h = rt.host;
  const url = listed?.url ?? `${rt.config.project}/Binaries/Wasm/${rt.config.game}.js`;
  if (!listed) h.log("PAGE SCRIPT unlisted: " + url);
  const result = listed
    ? await fetchGlue(h.fetch, listed, (b) => h.digest("SHA-256", b), h.log)
    : await h.fetch(url).then(
        async (r) =>
          r.ok
            ? { type: "ok" as const, text: await r.text() }
            : { type: "failed" as const, error: "HTTP " + String(r.status) },
        (e: unknown) => ({ type: "failed" as const, error: String(e) }),
      );
  if (result.type === "mismatch" && listed) {
    const m: Mismatch = { kind: "code", url, expected: { size: listed.size, sha256: listed.sha256 }, got: result.got };
    rt.stop.failKind("mismatch", mismatchText(m, url));
    return;
  }
  if (result.type !== "ok") {
    rt.stop.fail(`The game script could not be loaded: ${url} (${result.type === "failed" ? result.error : ""})`);
    return;
  }
  if (rt.stop.isStopped()) return;
  rt.marks.mark("script");
  rt.step("engine", "active");
  rt.coverTo("engine");
  rt.show({ type: "stage", text: rt.t("Starting the engine..."), fraction: 0.76 });
  await h.startEngine(result.text, module).catch((error: unknown) => {
    if (error instanceof Error && error.stack) rt.crash.noteStack(String(error) + "\n" + error.stack, "main");
    rt.stop.fail(String(error));
  });
}

// The start-up download in wire bytes, from the service worker's progress reports: what the bar and the steps count.
/** What a file costs on the wire: its Brotli size when the host sends that. */
const wire = (f: CacheEntry): number => f.br ?? f.size;

/** The files the engine needs before ready: the game binaries and the start-up paks (late files load after ready). */
export const isStartFile = (f: CacheEntry): boolean =>
  !f.late && !f.tier && (/\/Binaries\/Wasm\/[^/]+\.(js|wasm)$/.test(f.url) || /\/Content\/Paks\//.test(f.url));

/** A tier's own start files (its container and global shaders) count once the tier is known. */
export const isTierStartFile = (f: CacheEntry, tier: Tier): boolean => f.tier === tier && !f.late;

export class DownloadCount {
  private readonly counted = new Map<string, CacheEntry>();
  private readonly loaded = new Map<string, number>();

  private readonly resolve: (url: string) => string;

  constructor(files: readonly CacheEntry[], resolve: (url: string) => string) {
    this.resolve = resolve;
    for (const f of files.filter(isStartFile)) this.counted.set(resolve(f.url), f);
  }

  addTier(files: readonly CacheEntry[], tier: Tier): void {
    for (const f of files.filter((x) => isTierStartFile(x, tier))) this.counted.set(this.resolve(f.url), f);
  }

  get total(): number {
    return [...this.counted.values()].reduce((sum, f) => sum + wire(f), 0);
  }

  get bytes(): number {
    return [...this.loaded.values()].reduce((a, b) => a + b, 0);
  }

  /** A progress report: loaded is in decoded bytes, scaled to the file's wire size. Returns false for an uncounted file. */
  report(url: string, loaded: number): boolean {
    const f = this.counted.get(url);
    if (!f) return false;
    this.loaded.set(url, f.size ? (Math.min(loaded, f.size) * wire(f)) / f.size : 0);
    return true;
  }

  get done(): boolean {
    return this.total > 0 && this.bytes >= 0.999 * this.total;
  }
}
