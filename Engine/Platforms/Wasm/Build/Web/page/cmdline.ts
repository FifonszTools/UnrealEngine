// The engine's command line. UE takes the map from the first word and reads a switch's first occurrence, so the order of
// the sources decides which value wins: the map, the link, the staged command line, the page script, the page settings.
import { SAFE_ARGS } from "../shared/contract.gen.ts";
import type { Device } from "./device.ts";
import { dropRaisingSwitches } from "./tier.ts";

/** Splits as a shell does: whitespace separates, double quotes group and are removed. */
export function splitArgs(text: string): string[] {
  const out: string[] = [];
  let current = "";
  let quoted = false;
  let started = false;
  for (const ch of text) {
    if (ch === '"') {
      quoted = !quoted;
      started = true;
    } else if (!quoted && /\s/.test(ch)) {
      if (started) out.push(current);
      current = "";
      started = false;
    } else {
      current += ch;
      started = true;
    }
  }
  if (started) out.push(current);
  return out;
}

const SAFE = SAFE_ARGS.map((pattern) => new RegExp(pattern, "i"));

/** The ?args= words ue-query-args lets through: all, the safe list, or none. */
export function linkArgs(args: readonly string[], mode: string): { kept: string[]; dropped: number } {
  if (mode === "all") return { kept: [...args], dropped: 0 };
  const kept = mode === "off" ? [] : args.filter((a) => SAFE.some((re) => re.test(a)));
  return { kept, dropped: args.length - kept.length };
}

/** A map is a first word that is not a switch (a "/" switch is one only when it names a tier). */
export const isMap = (word: string | undefined): word is string =>
  !!word && !word.startsWith("-") && !/^\/webgpu(no)?(sm5|mobiledeferred)$/i.test(word);

export interface CommandLineSources {
  readonly link: readonly string[];
  /** UECommandLine.txt, split. */
  readonly staged: readonly string[];
  /** window.ueExtraArgs from a page script: a string is one argument. */
  readonly extra: readonly string[];
  /** ue-args, the browser's own args, the threading switches and the language, in that order. */
  readonly page: readonly string[];
  /** The tier, preset and resolution switches the page picked. */
  readonly picked: readonly string[];
  readonly canvas: { readonly width: number; readonly height: number };
  /** The harness's time origin. */
  readonly tail: readonly string[];
  /** This tab fell back to forward: switches that raise the tier are dropped from every outside source. */
  readonly fellBack: boolean;
}

export interface CommandLine {
  readonly args: string[];
  /** One line per source that lost a tier switch. */
  readonly notes: string[];
}

export function buildCommandLine(s: CommandLineSources): CommandLine {
  const link = [...s.link];
  const staged = [...s.staged];
  const map = isMap(link[0]) ? link.shift() : isMap(staged[0]) ? staged.shift() : undefined;
  if (isMap(staged[0])) staged.shift();
  const notes: string[] = [];
  const outside = (list: readonly string[], where: string): string[] => {
    if (!s.fellBack) return [...list];
    const { kept, dropped } = dropRaisingSwitches(list);
    if (dropped.length)
      notes.push(`PAGE ARGS dropped ${dropped.join(" ")} (${where}): this tab runs forward after its GPU fallback`);
    return kept;
  };
  const picked = namesWorkers([...s.link, ...s.staged, ...s.extra, ...s.page])
    ? s.picked.filter((a) => !isWorkers(a))
    : s.picked;
  const args = [
    ...(map ? outside([map], "the map") : []),
    ...outside(link, "the link's ?args="),
    ...outside(staged, "the staged command line"),
    ...outside(s.extra, "window.ueExtraArgs"),
    ...outside(s.page, "the page's ue-args"),
    ...picked,
    `-resx=${String(s.canvas.width)}`,
    `-resy=${String(s.canvas.height)}`,
    "-windowed",
    "-ForceRes",
    ...s.tail,
  ];
  return { args, notes };
}

const isWorkers = (a: string): boolean => /^-WebWorkerThreads=/i.test(a);
/** A project's own worker count replaces the page's cap. */
const namesWorkers = (list: readonly string[]): boolean => list.some(isWorkers);

/** The staged command line keeps -project= only for a content-only project, which runs the generic UnrealGame. */
export const stagedArgs = (text: string, game: string): string[] =>
  splitArgs(text).filter((a) => game === "UnrealGame" || !/^-project=/i.test(a));

/** The browser's language goes as -WebBrowserLang (the engine maps it to a culture), unless a -culture is given. */
export function languageArgs(language: string, others: readonly string[]): string[] {
  if (others.some((a) => /^-culture=/i.test(a))) return [];
  return /^[A-Za-z]{2,3}(?:-[A-Za-z0-9]{1,8})*$/.test(language) ? ["-WebBrowserLang=" + language] : [];
}

/** The device profile for each kind of device, first match wins; BaseWasmDeviceProfiles.ini holds the tree. */
const PROFILES: readonly (readonly [string, (d: Pick<Device, "os" | "mobile">) => boolean])[] = [
  ["Wasm_IOS", (d) => d.os === "iOS"],
  ["Wasm_Android", (d) => d.os === "Android"],
  ["Wasm_Mobile", (d) => d.mobile],
  ["Wasm_Windows", (d) => d.os === "Windows"],
  ["Wasm_Mac", (d) => d.os === "macOS"],
  ["Wasm_Linux", (d) => d.os === "Linux" || d.os === "ChromeOS"],
];

export const deviceProfileOf = (d: Pick<Device, "os" | "mobile">): string =>
  PROFILES.find(([, matches]) => matches(d))?.[0] ?? "Wasm_Desktop";

/** The profile goes as -WebBrowserProfile (the engine's selector reads it), unless a -dp or -DeviceProfile is given.
 *  Its name must not contain "DeviceProfile=" or "DP=": the engine finds those anywhere in the command line. */
export function profileArgs(device: Pick<Device, "os" | "mobile">, others: readonly string[]): string[] {
  if (others.some((a) => /^-(dp|DeviceProfile)=/i.test(a))) return [];
  return ["-WebBrowserProfile=" + deviceProfileOf(device)];
}

/** window.ueExtraArgs: a string is one argument, a list is taken as is. */
export function extraArgs(value: unknown): string[] {
  if (typeof value === "string") return value ? [value] : [];
  return Array.isArray(value) ? value.filter((a): a is string => typeof a === "string") : [];
}

// How many device pixels the canvas gets per CSS pixel. The 3D scene is capped at ue-max-dpr; the canvas follows the
// screen's density up to ue-max-canvas-dpr so the UI and text stay sharp on a scaled screen, and the engine renders the
// scene at its own share of it (Module.sceneScale).
export interface CanvasInputs {
  readonly devicePixelRatio: number;
  readonly maxDpr: number;
  /** ue-max-canvas-dpr: the canvas density cap; at or below the scene's density the canvas keeps the scene's. */
  readonly maxCanvasDpr: number;
  readonly cssWidth: number;
  readonly cssHeight: number;
}

export interface CanvasSize {
  readonly width: number;
  readonly height: number;
  /** Module.canvasScale: device pixels per CSS pixel. */
  readonly canvasScale: number;
  /** Module.sceneScale: the scene's share of the canvas resolution, when it is below 1. */
  readonly sceneScale: number | null;
}

/** WebGPU's guaranteed maxTextureDimension2D: a denser canvas stays within it, or the engine's viewport check fails. */
const MAX_CANVAS_PIXELS = 8192;

/** The canvas buffer for a new CSS size at the density the canvas started with; the scene's share stays as it was. */
export function fitCanvas(start: CanvasSize, cssWidth: number, cssHeight: number): { width: number; height: number } {
  const limit = MAX_CANVAS_PIXELS / Math.max(cssWidth, cssHeight, 1);
  // A CSS size beyond the limit shrinks below 1x: a floor of 1 would hand the engine a canvas it cannot create a surface for
  const dpr = Math.min(start.canvasScale, limit);
  const fit = (css: number) => Math.min(MAX_CANVAS_PIXELS, Math.max(1, Math.round(css * dpr)));
  return { width: fit(cssWidth), height: fit(cssHeight) };
}

export function canvasSize(i: CanvasInputs): CanvasSize {
  // A ratio within float noise of a whole number (as an emulated screen reports) snaps to it; zoom ratios keep theirs
  const raw = i.devicePixelRatio || 1;
  const device = Math.abs(raw - Math.round(raw)) < 0.01 ? Math.round(raw) : raw;
  const scene = Math.min(device, i.maxDpr || 1);
  const dense = i.maxCanvasDpr > scene && i.cssWidth > 0 && i.cssHeight > 0;
  const fits = MAX_CANVAS_PIXELS / Math.max(i.cssWidth, i.cssHeight);
  const dpr = dense ? Math.max(scene, Math.min(device, i.maxCanvasDpr, fits)) : scene;
  // The engine's window takes the canvas size, so the first canvas stays within the texture limit as a resized one does
  // Both sides shrink together, so the picture keeps its aspect ratio and the input's scale is the same on both axes
  const shrink = Math.min(1, MAX_CANVAS_PIXELS / Math.max(i.cssWidth * dpr, i.cssHeight * dpr, 1));
  const fit = (css: number) => Math.round(css * dpr * shrink);
  return {
    width: fit(i.cssWidth),
    height: fit(i.cssHeight),
    canvasScale: dpr,
    sceneScale: dpr > scene ? scene / dpr : null,
  };
}
