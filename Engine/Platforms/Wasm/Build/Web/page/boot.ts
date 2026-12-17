// The page's start, in order: the start gate, the browser check, the GPU and the stage's lists, the start settings, the
// data cache, the command line, then the engine. Each step only sequences; the decisions are in their own modules.
import type { CacheEntry } from "../shared/manifest.ts";
import {
  canvasSize,
  fitCanvas,
  type CanvasSize,
  buildCommandLine,
  extraArgs,
  languageArgs,
  linkArgs,
  profileArgs,
  splitArgs,
  stagedArgs,
} from "./cmdline.ts";
import { firstFailure, memoryFacts, PROBES, type CapabilityFacts } from "./capabilities.ts";
import { numberOf, storageKey, isOn } from "./config.ts";
import { CacheClient, takeControl, turnOff, type DataCacheHost, type WorkerContainerLike } from "./data-cache.ts";
import { engineCallbacks, gpuHooks } from "./engine-events.ts";
import { runGate } from "./gate.ts";
import { fallbackWhy, isRestartMarker, parseFallback, RESTART_TOASTS } from "./gpu-recovery.ts";
import type { Host } from "./host.ts";
import { gameBinary, instantiateFrom, type EngineModule } from "./module-loader.ts";
import { browserAdvice, checkMessage, NOTICES } from "./messages.ts";
import { probeGpu, type AdapterSummary } from "./gpu.ts";
import { loadCode, prefetchTierWhenCodeIsIn, runGlue, trackDownload } from "./game-files.ts";
import { wirePage, type PageLog } from "./page-wiring.ts";
import { PageRuntime } from "./runtime.ts";
import { startSettings } from "./start-settings.ts";
import { runningTier } from "./tier.ts";
import { killSwitchOn, readLists, type Lists } from "./stage-lists.ts";
import { decideThreads, type Threading } from "./threads.ts";

/** sessionStorage keys that mark the page's own reloads, so the reloaded page neither waits at the gate nor loops. */
const ISOLATION_RELOAD = "ue.isolation.reload";
const SW_RELOAD = "ue.sw.unregistered";

export async function boot(h: Host, pageLog: PageLog): Promise<void> {
  const rt = new PageRuntime(h);
  rt.marks.mark("page");
  for (const line of rt.config.refused) h.log("PAGE SETTINGS " + line);
  wirePage(rt, pageLog);
  sayRestart(rt);
  if (!(await browserFits(rt))) return;
  rt.step("gpu", "active");
  rt.step("settings", "active");
  const [gpu, lists] = await Promise.all([probeGpu(rt), readLists(rt)]);
  if (!lists || rt.stop.isStopped()) return;
  const fellBack = parseFallback(h.session.get(storageKey(rt.config.project, "gpuFallback")));
  const start = await startSettings({
    host: h,
    config: rt.config,
    device: rt.device,
    stage: lists.tiers,
    adapter: gpu,
    fallbackWhy: fellBack ? fallbackWhy(fellBack) : null,
  });
  // The renderer is the cooked shading path, which the page does not know, so the step names only the preset.
  rt.step("settings", "done", start.pick?.preset ? `${start.pick.preset} quality` : "the defaults");
  const client = await dataCache(rt, lists.files, lists.killSwitch);
  if (client === "reloading" || rt.stop.isStopped()) return;
  rt.cache = client;
  const threads = threadsFor(rt);
  const args = await commandLine(rt, [...start.args], threads, !!fellBack);
  rt.args = args.args;
  h.publish({
    ...gpuHooks(rt, () => runningTier(rt.args, lists.tiers, gpu)),
    ueProfile: { poolSize: threads.pool, audioThread: threads.audioThread },
  });
  await startGame(rt, { ...lists, canvas: args.canvas, adapter: gpu });
}

/** The toast a GPU-fallback reload leaves for the next load. */
function sayRestart(rt: PageRuntime): void {
  const key = storageKey(rt.config.project, "gpuRestart");
  const marker = rt.host.session.get(key);
  rt.host.session.remove(key);
  if (!isRestartMarker(marker)) return;
  rt.host.log("PAGE RESTART " + marker);
  rt.toast(rt.t(RESTART_TOASTS[marker]));
}

/** The start gate, the isolation fallback and the browser check; false when the page goes no further. */
async function browserFits(rt: PageRuntime): Promise<boolean> {
  const h = rt.host;
  const facts = capabilityFacts(rt);
  if (facts.fromDisk) {
    rt.step("browser", "warn", "opened from disk");
    rt.stop.unsupported(checkMessage("served", rt.words), "file");
    return false;
  }
  await runGate(gateStart(rt), {
    ...h,
    showWaiting: () => {
      h.view.gateWaiting(true, rt.t(NOTICES.tapToStart), rt.t(NOTICES.linkPreview));
    },
  });
  h.view.gateWaiting(false, rt.t("Starting..."), "");
  rt.persist("load");
  if (await isolationReload(rt)) return false;
  rt.step("browser", "active");
  const failure = firstFailure(facts);
  if (failure) {
    rt.step("browser", "warn", "not supported");
    rt.stop.unsupported(checkMessage(failure.id, rt.words), failure.stop);
    return false;
  }
  const advice = browserAdvice(rt.words, rt.config.settings["ue-browser-advice"]);
  rt.step(
    "browser",
    advice ? "warn" : "done",
    `${rt.device.browser} ${String(rt.device.version || "")}`.trim() + ", WebGPU on",
  );
  if (advice) rt.notice(advice, true, true);
  if (rt.config.project) return true;
  rt.stop.fail(
    'This page names no project (<meta name="ue-project">): stage it with UAT (BuildCookRun -platform=Wasm).',
  );
  return false;
}

function capabilityFacts(rt: PageRuntime): CapabilityFacts {
  const f = rt.host.facts;
  return {
    fromDisk: f.href.startsWith("file:"),
    secureContext: f.secureContext,
    webAssembly: f.webAssembly,
    ...memoryFacts(
      (bytes) => f.webAssembly && rt.host.validate(bytes),
      rt.config.settings["ue-memory64"] === "lowered",
    ),
    simd: f.webAssembly && rt.host.validate(PROBES.simd),
    crossOriginIsolated: f.crossOriginIsolated,
    webgpu: f.webgpu,
    blockMobile: rt.config.settings["ue-mobile"] === "block",
    device: rt.device,
  };
}

function gateStart(rt: PageRuntime): Parameters<typeof runGate>[0] {
  const s = rt.host.session;
  const reloadedBy =
    s.get(ISOLATION_RELOAD) === "1" ? "isolation-reload" : s.get(SW_RELOAD) === "1" ? "sw-reload" : null;
  return {
    ios: rt.device.os === "iOS",
    harness: rt.config.params.harness,
    reloadedBy,
    standalone: rt.host.standalone(),
    activated: rt.host.activated(),
  };
}

/** A host that sends no isolation headers: the worker adds them (ue-sw-isolation), and the page reloads under it once. */
async function isolationReload(rt: PageRuntime): Promise<boolean> {
  const h = rt.host;
  const container = h.container;
  const wanted =
    isOn(rt.config.settings, "ue-sw-isolation") && !h.facts.crossOriginIsolated && rt.config.params.serviceWorker;
  // Tried once already (this is its reload), or the host turned the data cache off: the browser check says what is missing.
  const tried = h.session.get(ISOLATION_RELOAD) === "1";
  h.session.remove(ISOLATION_RELOAD);
  if (!wanted || !container || tried || (await killSwitchOn(h))) return false;
  try {
    await takeControl(cacheHost(h, container), true);
  } catch (error) {
    h.log("PAGE ISOLATION fallback failed: " + String(error));
    return false;
  }
  if (!h.session.set(ISOLATION_RELOAD, "1")) return false;
  h.log("PAGE ISOLATION reload under the service worker");
  h.reload();
  return true;
}

function cacheHost(h: Host, container: WorkerContainerLike): DataCacheHost {
  return {
    container,
    scope: h.facts.scope,
    after: h.after,
    log: h.log,
  };
}

/** The data cache for this load: on, off for ?sw=0, or deleted by the host's kill switch. */
async function dataCache(
  rt: PageRuntime,
  files: readonly CacheEntry[],
  kill: boolean,
): Promise<CacheClient | null | "reloading"> {
  const h = rt.host;
  if (!h.container) return null;
  const host = cacheHost(h, h.container);
  const reloaded = h.session.get(SW_RELOAD) === "1";
  h.session.remove(SW_RELOAD);
  try {
    if (kill || !rt.config.params.serviceWorker) {
      // A controlled page reloads once to load without the worker; the flag keeps a failed unregister from looping.
      if ((await turnOff(host, kill)) && !reloaded && h.session.set(SW_RELOAD, "1")) {
        h.reload();
        return "reloading";
      }
      return null;
    }
    const controller = await takeControl(host, isOn(rt.config.settings, "ue-sw-isolation"));
    if (!controller) return null;
    const client = new CacheClient(controller);
    trackDownload(rt, files, h.container);
    client.start(files);
    return client;
  } catch (error) {
    h.log("PAGE SW unavailable: " + String(error));
    return null;
  }
}

function threadsFor(rt: PageRuntime): Threading {
  const threads = decideThreads({
    cls: rt.device.cls,
    settings: rt.config.settings,
    linkThreads: rt.config.params.threads,
    linkSound: rt.config.params.sound,
    webkitBefore27: rt.host.facts.webkitBefore27,
    cpus: rt.host.facts.cpus,
  });
  rt.host.log("WEB_THREADS " + JSON.stringify(threads));
  if (!threads.refused) return threads;
  rt.host.log(
    "PAGE THREADS ?threads=1 refused on ios: the threaded engine needs more memory than an iPhone or iPad tab may hold",
  );
  rt.notice(rt.t(NOTICES.iosThreads), true);
  return threads;
}

async function commandLine(
  rt: PageRuntime,
  picked: string[],
  threads: Threading,
  fellBack: boolean,
): Promise<{ args: string[]; canvas: CanvasSize }> {
  const h = rt.host;
  const s = rt.config.settings;
  const staged = await h.fetch("UECommandLine.txt", { cache: "no-cache" }).then(
    (r) => (r.ok ? r.text() : ""),
    () => "",
  );
  const link = linkArgs(splitArgs(rt.config.params.args), s["ue-query-args"]);
  if (link.dropped)
    h.log(`PAGE ARGS dropped ${String(link.dropped)} link arguments (ue-query-args ${s["ue-query-args"]})`);
  const page = [
    ...splitArgs(s["ue-args"]),
    ...(rt.device.browser === "Firefox" ? splitArgs(s["ue-args-firefox"]) : []),
    ...threads.args,
  ];
  const stagedList = stagedArgs(staged, rt.config.game);
  const extra = extraArgs(h.extraArgs());
  page.push(...languageArgs(h.facts.language, [...link.kept, ...stagedList, ...page]));
  page.push(...profileArgs(rt.device, [...link.kept, ...stagedList, ...extra, ...page]));
  const canvas = canvasSize({
    devicePixelRatio: h.facts.devicePixelRatio,
    maxDpr: numberOf(s, "ue-max-dpr"),
    maxCanvasDpr: numberOf(s, "ue-max-canvas-dpr"),
    cssWidth: h.facts.canvasCss.width,
    cssHeight: h.facts.canvasCss.height,
  });
  // The engine stamps its log in the page's time, so the tools can line both logs up.
  const tail = [`-UERunTimeOrigin=${h.facts.timeOrigin.toFixed(3)}`];
  const built = buildCommandLine({
    link: link.kept,
    staged: stagedList,
    extra,
    page,
    picked,
    canvas,
    tail,
    fellBack,
  });
  for (const note of built.notes) h.log(note);
  h.log("PAGE ARGS " + built.args.length.toString() + " arguments");
  return { args: built.args, canvas };
}

async function startGame(
  rt: PageRuntime,
  s: Lists & { canvas: CanvasSize; adapter: AdapterSummary | null },
): Promise<void> {
  const h = rt.host;
  const adapter = s.adapter;
  if (!adapter || rt.stop.isStopped()) return;
  const project = rt.config.project;
  const glue = gameBinary(s.files, project, rt.config.game, "js");
  const wasm = gameBinary(s.files, project, rt.config.game, "wasm");
  rt.binaries = s.files.filter((f) => f.url.includes("/Binaries/Wasm/")).map((f) => ({ url: f.url, sha256: f.sha256 }));
  rt.moduleUrl = wasm?.url ?? "";
  h.sizeCanvas(s.canvas.width, s.canvas.height);
  h.watchSafeInsets();
  if (rt.config.settings["ue-canvas-fit"] === "window") {
    // The engine's window takes the canvas's size (the platform's window is sized by its host), so the size applied here holds
    h.onCanvasResize((cssWidth, cssHeight) => {
      const size = fitCanvas(s.canvas, cssWidth, cssHeight);
      h.sizeCanvas(size.width, size.height);
    });
  }
  if (!rt.cache) rt.step("download", "active");
  rt.show({ type: "stage", text: rt.t(rt.cache ? "Downloading..." : "Downloading the game..."), fraction: 0.02 });
  const compiled = wasm ? loadCode(rt, wasm) : null;
  if (compiled) prefetchTierWhenCodeIsIn(rt, compiled, () => runningTier(rt.args, s.tiers, adapter));
  const module = engineModule(rt, s, compiled);
  await runGlue(rt, glue, module);
}

/** The Module the glue starts the engine with: what the engine reads (Source/: WasmApplication, WasmStartup, WasmIoWorker). */
function engineModule(
  rt: PageRuntime,
  s: Lists & { canvas: CanvasSize },
  compiled: Promise<WebAssembly.Module> | null,
): EngineModule {
  const failed = (e: unknown): void => {
    rt.stop.fail("The game could not start: " + String(e));
  };
  return {
    arguments: rt.args,
    canvas: null,
    canvasScale: s.canvas.canvasScale,
    ...(s.canvas.sceneScale === null ? {} : { sceneScale: s.canvas.sceneScale }),
    wasmManifest: s.mounts.map((e) => ({ path: e.path, url: e.url, size: e.size, ...(e.late ? { late: true } : {}) })),
    stageFetchChunkKB: numberOf(rt.config.settings, "ue-stage-chunk-kb"),
    locateFile: (file) => `${rt.config.project}/Binaries/Wasm/${file}`,
    ...(compiled ? { instantiateWasm: instantiateFrom(compiled, (m, i) => rt.host.instantiate(m, i), failed) } : {}),
    ...engineCallbacks(rt),
  };
}
