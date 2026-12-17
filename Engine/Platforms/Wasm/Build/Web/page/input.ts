// The key hint (ue-hint), Tab kept in the game, the right button kept in the game, and the pointer-lock hook the engine
// calls (Module.ueWebPage).

/** "Esc=Menu;Tab=Controls" -> [["Esc", "Menu"], ["Tab", "Controls"]]. */
export function parseHint(text: string): [string, string][] {
  return text
    .split(";")
    .map((s) => s.trim())
    .filter(Boolean)
    .map((s) => {
      const i = s.indexOf("=");
      return i > 0 ? [s.slice(0, i).trim(), s.slice(i + 1).trim()] : [s, ""];
    });
}

export interface HintFacts {
  readonly keys: readonly (readonly [string, string])[];
  readonly soundSuspended: boolean;
  /** The cover lifted and the game plays (no stop, no end). */
  readonly playing: boolean;
  /** The game released the mouse (a menu is open). */
  readonly inMenu: boolean;
}

export interface HintView {
  readonly hidden: boolean;
  readonly soundPrompt: boolean;
  /** How many key plates show (a menu shows only the first). */
  readonly keysShown: number;
  /** The first plate's label; in a menu its key brings the player back. */
  readonly firstLabel: string;
}

/** With no key hints the plate shows only to ask for the click that turns the sound on. */
export function hintView(f: HintFacts): HintView {
  const hidden = !f.playing || (!f.keys.length && !f.soundSuspended);
  return {
    hidden,
    soundPrompt: f.soundSuspended,
    keysShown: f.inMenu ? Math.min(1, f.keys.length) : f.keys.length,
    firstLabel: f.inMenu ? "Back to the game" : (f.keys[0]?.[1] ?? ""),
  };
}

/** Tab belongs to the game while it plays; with a modifier it is the browser's. */
export const keepsTab = (
  e: { key: string; altKey: boolean; ctrlKey: boolean; metaKey: boolean },
  playing: boolean,
): boolean => playing && e.key === "Tab" && !e.altKey && !e.ctrlKey && !e.metaKey;

export interface LockTarget {
  requestPointerLock(options?: { unadjustedMovement: boolean }): Promise<void> | undefined;
}

/** Module.ueWebPage: the engine sets `wanted` while the game wants the mouse and calls lock(); a click asks again. */
export interface PageHook {
  wanted: boolean;
  lock(): void;
  /**
   * The Esc key went down, came up, or will not be seen coming up: the page lost the keyboard, or a click came first (a
   * browser can keep the release when it ends the lock itself).
   */
  escape(key: "down" | "up" | "lost"): void;
  /** The lock ended. While Esc is held that was the player releasing the mouse, so nothing waits for Esc to come up. */
  unlocked(): void;
}

/** The hook's time source; tests pass their own. after() returns a cancel. */
export interface LockClock {
  now(): number;
  after(ms: number, run: () => void): () => void;
}

const browserClock: LockClock = {
  now: () => performance.now(),
  after: (ms, run) => {
    const id = setTimeout(run, ms);
    return () => {
      clearTimeout(id);
    };
  },
};

/** Chrome ends a lock asked for as Esc comes up, so the replay waits this long. */
export const ESCAPE_UP_DELAY_MS = 50;
/** Browsers refuse a lock for about a second after the player released it. */
export const RELOCK_COOLDOWN_MS = 1300;

const errorName = (e: unknown): unknown => (e as { name?: unknown } | null)?.name;

/**
 * Raw movement first, the plain lock where a browser lacks it. A refusal for no user activation, for too soon after a
 * release or for too many requests would refuse the plain lock too, so it goes to refused().
 */
function requestLock(canvas: LockTarget, refused: (e: unknown) => void): void {
  try {
    canvas.requestPointerLock({ unadjustedMovement: true })?.catch((e: unknown) => {
      if (errorName(e) === "NotAllowedError" || errorName(e) === "SecurityError") refused(e);
      else canvas.requestPointerLock()?.catch(refused);
    });
  } catch {
    // A browser without the options argument throws; the next click asks again.
  }
}

/**
 * A lock asked for while Esc is held waits for the release, and one refused for coming too soon after a release asks
 * once more when that time has passed.
 */
export function makePageHook(
  canvas: LockTarget,
  locked: () => boolean,
  wanted: boolean,
  clock: LockClock = browserClock,
): PageHook {
  let escapeHeld = false;
  let waiting = false;
  let released = false;
  let unlockedAt = -Infinity;
  let cancel: (() => void) | undefined;
  let generation = 0; // bumped by every cancel, so a refusal arriving after one schedules nothing
  const stop = () => {
    generation++;
    cancel?.();
    cancel = undefined;
  };
  const later = (ms: number, retry: boolean) => {
    stop();
    cancel = clock.after(ms, () => {
      ask(retry);
    });
  };
  const ask = (retry: boolean) => {
    if (!hook.wanted || escapeHeld || locked()) return;
    const asked = generation;
    requestLock(canvas, (e) => {
      if (retry && asked === generation && errorName(e) === "SecurityError") {
        later(Math.max(0, unlockedAt + RELOCK_COOLDOWN_MS - clock.now()), false);
      }
    });
  };
  const hook: PageHook = {
    wanted,
    escape(key) {
      const replay = key === "up" && waiting && !released;
      escapeHeld = key === "down";
      waiting = false;
      released = false;
      stop();
      if (replay) later(ESCAPE_UP_DELAY_MS, true);
    },
    unlocked() {
      unlockedAt = clock.now();
      if (!escapeHeld) return;
      released = true;
      waiting = false;
    },
    lock() {
      if (!hook.wanted) return;
      // Checked before the lock: a lock held while Esc is down ends when Esc comes up
      if (escapeHeld) {
        waiting = !released;
        return;
      }
      stop();
      ask(true);
    },
  };
  return hook;
}

export interface MenuTarget {
  addEventListener(type: "contextmenu", listener: (event: { preventDefault(): void }) => void): void;
}

/** The right button is game input, so a right click on the canvas never opens the browser's menu. */
export function keepRightClick(canvas: MenuTarget): void {
  canvas.addEventListener("contextmenu", (event) => {
    event.preventDefault();
  });
}
