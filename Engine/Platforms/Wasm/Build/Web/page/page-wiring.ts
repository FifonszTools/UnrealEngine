// The page's standing parts: its API for games and shells, the sound and hint upkeep, Tab, the card's buttons, and the
// log download (the page's own console lines with the game's log, every part through the line mask).
import { isStackOverflow, listenToEngine } from "./engine-events.ts";
import { hintView, keepsTab, parseHint } from "./input.ts";
import type { PageRuntime } from "./runtime.ts";
import type { Shell } from "./shell.ts";

/** The hint follows the game's menu this often (the engine flips Module.ueWebPage.wanted). */
const HINT_MS = 150;

export function wirePage(rt: PageRuntime, pageLog: PageLog): void {
  const h = rt.host;
  listenToEngine(rt);
  h.watchWorkers((worker) => rt.workers.add(worker));
  h.publish({
    ue: {
      shell: {
        register: (shell: Shell | null) => rt.shell.register(shell, rt.cover !== "lifted" && !rt.stop.isStopped()),
      },
      gameReady: () => {
        rt.ready.gameReady();
      },
      expectGameReady: () => {
        rt.ready.expectGame();
      },
    },
    uePage: {
      gesture: () => {
        rt.audio.gesture();
        h.engine()?.ueWebPage?.lock();
        return true;
      },
    },
    // The IO worker reports a file the host answered with an error (WasmIoWorker.cpp).
    ueFileProblem: (d: { path?: unknown; status?: unknown }) => {
      if (typeof d.path === "string")
        rt.stop.fileProblem({ path: d.path, status: Number(d.status) || 0, expected: 0, got: -1 });
    },
  });
  // Only the game's own traps, aborts and stack overflows stop the page; a script's JavaScript error does not.
  h.onUncaught((message, stack, runtimeError) => {
    const inGame = /wasm-function\[|\.wasm/.test(stack);
    if (!runtimeError && !/Aborted\(/.test(message) && !(inGame && isStackOverflow(message))) return;
    if (inGame) rt.crash.noteStack(`${message}\n${stack}`, "main", message);
    rt.stop.fail(message);
  });
  keepSound(rt);
  keepHint(rt);
  h.onKeyDown((key) => keepsTab(key, rt.cover === "lifted" && !rt.stop.isStopped()));
  h.view.onButtons(
    () => {
      h.reload();
    },
    () => void downloadLog(rt, pageLog),
  );
  loadShell(rt);
}

function keepSound(rt: PageRuntime): void {
  const h = rt.host;
  h.gestures(
    (key) => {
      rt.audio.gesture();
      // A game that asks for the mouse after the click that lifted the cover (FortniteGame does, as the match starts) gets
      // the lock on the next click: the engine's own request has no gesture, so the browser refuses it. A key never asks
      // here, so Esc still releases the mouse. lock() does nothing unless the game wants the mouse and it is not locked.
      if (!key && rt.cover === "lifted") h.engine()?.ueWebPage?.lock();
    },
    () => undefined,
  );
  h.onVisibility((hidden) => {
    if (hidden) rt.audio.hide();
    else rt.audio.show();
  });
  rt.audio.watch();
}

function keepHint(rt: PageRuntime): void {
  const h = rt.host;
  const keys = parseHint(rt.config.settings["ue-hint"]);
  h.view.hintKeys(keys);
  let shown = false;
  h.every(HINT_MS, () => {
    const page = h.engine()?.ueWebPage;
    const audio = h.engine()?.ueAudioContext;
    const view = hintView({
      keys,
      soundSuspended: audio?.state === "suspended",
      playing: rt.cover === "lifted" && !rt.stop.isStopped() && !rt.config.params.harness,
      inMenu: !!page && !page.wanted,
    });
    h.view.hint(view, !view.hidden && !shown && keys.length > 0);
    shown ||= !view.hidden;
  });
}

function loadShell(rt: PageRuntime): void {
  const url = rt.config.settings["ue-shell"];
  if (!url || rt.config.params.harness) return;
  void rt.host.loadScript(url).then((ok) => {
    if (!ok) rt.host.log("PAGE SHELL missing: " + url);
  });
}

async function downloadLog(rt: PageRuntime, pageLog: PageLog): Promise<void> {
  const h = rt.host;
  const name = logFileName(h.engineLogFile(), rt.config.project);
  let gameLog: { text: string } | { why: string };
  try {
    gameLog = { text: await h.readOpfs(["logs", name]) };
  } catch (error) {
    const missing = error instanceof Error && error.name === "NotFoundError";
    gameLog = {
      why: missing
        ? "The game's log is not in this browser's storage (the game did not start, or keeps its log in memory)."
        : `The game's log could not be read (${String(error)}).`,
    };
  }
  const text = logDownload(
    {
      title: rt.config.title || name,
      when: new Date().toISOString(),
      address: h.facts.href.replace(/[?#].*$/, ""),
      userAgent: h.facts.ua.userAgent,
      card: h.view.cardText,
      gameLog,
      pageLines: pageLog.all,
    },
    (line) => rt.redact(line),
  );
  h.saveText(name, text);
}

// The page's own console lines, kept for the log download.
export const PAGE_LOG_LINES = 1000;
const LINE_CHARS = 500;

export class PageLog {
  private readonly lines: string[] = [];

  add(level: string, text: string, seconds: number): void {
    this.lines.push(
      seconds.toFixed(3).padStart(8) + (level === "log" ? " " : ` [${level}] `) + text.slice(0, LINE_CHARS),
    );
    if (this.lines.length > PAGE_LOG_LINES) this.lines.shift();
  }

  get all(): readonly string[] {
    return this.lines;
  }
}

export interface LogFacts {
  readonly title: string;
  readonly when: string;
  /** The page's address without its query. */
  readonly address: string;
  readonly userAgent: string;
  readonly card: string;
  /** The engine's own log file (from OPFS), or why the page could not read it. */
  readonly gameLog: { readonly text: string } | { readonly why: string };
  readonly pageLines: readonly string[];
}

export function logDownload(f: LogFacts, redact: (line: string) => string): string {
  const mask = (text: string): string => text.split("\n").map(redact).join("\n");
  const game = "text" in f.gameLog ? ["== The game's log", mask(f.gameLog.text), ""] : [f.gameLog.why, ""];
  return [
    `${f.title}, ${f.when}, ${f.address}`,
    f.userAgent,
    "",
    "The game stopped: " + mask(f.card),
    "",
    ...game,
    "== The page's log (seconds since the page opened)",
    ...f.pageLines.map(redact),
  ].join("\n");
}

/** The engine names its log file (globalThis.ueLogFile; a second tab writes a _2 log); otherwise it is <project>.log. */
export const logFileName = (ueLogFile: unknown, project: string): string =>
  (typeof ueLogFile === "string" && ueLogFile ? ueLogFile : (project || "game") + ".log").toLowerCase();
