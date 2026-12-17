import { test } from "node:test";
import assert from "node:assert/strict";
import {
  ESCAPE_UP_DELAY_MS,
  RELOCK_COOLDOWN_MS,
  hintView,
  keepRightClick,
  keepsTab,
  makePageHook,
  parseHint,
} from "../../../../Web/page/input.ts";
import type { LockClock, LockTarget } from "../../../../Web/page/input.ts";

test("the key hint parses key=label pairs", () => {
  assert.deepEqual(parseHint("Esc=Menu; Tab=Controls;F"), [
    ["Esc", "Menu"],
    ["Tab", "Controls"],
    ["F", ""],
  ]);
  assert.deepEqual(parseHint(""), []);
});

const VIEWS: [string, Parameters<typeof hintView>[0], boolean, boolean, number][] = [
  [
    "no keys and sound suspended: the sound prompt",
    { keys: [], soundSuspended: true, playing: true, inMenu: false },
    false,
    true,
    0,
  ],
  ["no keys and sound on: nothing", { keys: [], soundSuspended: false, playing: true, inMenu: false }, true, false, 0],
  [
    "keys: the plate stays",
    {
      keys: [
        ["Esc", "Menu"],
        ["Tab", "x"],
      ],
      soundSuspended: false,
      playing: true,
      inMenu: false,
    },
    false,
    false,
    2,
  ],
  [
    "in a menu only the first key shows",
    {
      keys: [
        ["Esc", "Menu"],
        ["Tab", "x"],
      ],
      soundSuspended: false,
      playing: true,
      inMenu: true,
    },
    false,
    false,
    1,
  ],
  [
    "before the lift nothing shows",
    { keys: [["Esc", "Menu"]], soundSuspended: true, playing: false, inMenu: false },
    true,
    true,
    1,
  ],
];
for (const [name, facts, hidden, prompt, shown] of VIEWS) {
  test(`hint: ${name}`, () => {
    const v = hintView(facts);
    assert.deepEqual([v.hidden, v.soundPrompt, v.keysShown], [hidden, prompt, shown]);
  });
}

test("in a menu the first key brings the player back", () => {
  assert.equal(
    hintView({ keys: [["Esc", "Menu"]], soundSuspended: false, playing: true, inMenu: true }).firstLabel,
    "Back to the game",
  );
});

test("Tab stays in the game while it plays, unless a modifier is held", () => {
  const tab = { key: "Tab", altKey: false, ctrlKey: false, metaKey: false };
  assert.equal(keepsTab(tab, true), true);
  assert.equal(keepsTab({ ...tab, altKey: true }, true), false);
  assert.equal(keepsTab(tab, false), false);
});

test("the pointer-lock hook asks for raw movement, then the plain lock, only while wanted", async () => {
  const asks: unknown[] = [];
  const canvas = {
    requestPointerLock(options?: { unadjustedMovement: boolean }) {
      asks.push(options ?? "plain");
      return options ? Promise.reject(new Error("no raw movement")) : Promise.resolve();
    },
  };
  const hook = makePageHook(canvas, () => false, false);
  hook.lock();
  assert.equal(asks.length, 0);
  hook.wanted = true;
  hook.lock();
  await new Promise((r) => setImmediate(r));
  assert.deepEqual(asks, [{ unadjustedMovement: true }, "plain"]);
});

function countingCanvas(): { canvas: { requestPointerLock(): Promise<void> }; asks: () => number } {
  let asks = 0;
  return {
    canvas: {
      requestPointerLock() {
        asks += 1;
        return Promise.resolve();
      },
    },
    asks: () => asks,
  };
}

/** A clock the test moves by hand; due jobs run in order, including ones they schedule. */
function manualClock(): { clock: LockClock; advance(ms: number): void } {
  let now = 0;
  const jobs: { at: number; run: () => void; live: boolean }[] = [];
  return {
    clock: {
      now: () => now,
      after(ms, run) {
        const job = { at: now + ms, run, live: true };
        jobs.push(job);
        return () => {
          job.live = false;
        };
      },
    },
    advance(ms) {
      const end = now + ms;
      for (;;) {
        const due = jobs.filter((j) => j.live && j.at <= end).sort((a, b) => a.at - b.at)[0];
        if (!due) break;
        due.live = false;
        now = Math.max(now, due.at);
        due.run();
      }
      now = end;
    },
  };
}

const settle = () => new Promise((r) => setImmediate(r));

test("a lock asked for while Esc is held waits for its release, then a moment more", () => {
  const { canvas, asks } = countingCanvas();
  const { clock, advance } = manualClock();
  const hook = makePageHook(canvas, () => false, true, clock);
  hook.escape("down");
  hook.lock();
  assert.equal(asks(), 0);
  hook.escape("up");
  assert.equal(asks(), 0);
  advance(ESCAPE_UP_DELAY_MS - 1);
  assert.equal(asks(), 0);
  advance(1);
  assert.equal(asks(), 1);
  hook.escape("up");
  advance(ESCAPE_UP_DELAY_MS);
  assert.equal(asks(), 1);

  hook.escape("down");
  hook.lock();
  hook.escape("up");
  hook.wanted = false;
  advance(ESCAPE_UP_DELAY_MS);
  assert.equal(asks(), 1);

  hook.wanted = true;
  hook.escape("down");
  hook.lock();
  hook.escape("lost");
  advance(ESCAPE_UP_DELAY_MS);
  assert.equal(asks(), 1);
  hook.lock();
  assert.equal(asks(), 2);
});

test("a key or a click before the delayed lock cancels it", () => {
  const { canvas, asks } = countingCanvas();
  const { clock, advance } = manualClock();
  const hook = makePageHook(canvas, () => false, true, clock);
  hook.escape("down");
  hook.lock();
  hook.escape("up");
  hook.escape("down");
  advance(ESCAPE_UP_DELAY_MS);
  assert.equal(asks(), 0);

  hook.escape("up");
  hook.escape("down");
  hook.lock();
  hook.escape("up");
  hook.escape("lost");
  advance(ESCAPE_UP_DELAY_MS);
  assert.equal(asks(), 0);
});

test("a lock asked for while Esc is held waits even when the canvas is still locked", () => {
  const { canvas, asks } = countingCanvas();
  const { clock, advance } = manualClock();
  let locked = true;
  const hook = makePageHook(canvas, () => locked, true, clock);
  hook.escape("down");
  hook.lock();
  locked = false;
  hook.escape("up");
  advance(ESCAPE_UP_DELAY_MS);
  assert.equal(asks(), 1);
});

test("a missed Esc release does not block the next click", () => {
  const { canvas, asks } = countingCanvas();
  const hook = makePageHook(canvas, () => false, true, manualClock().clock);
  hook.escape("down");
  hook.lock();
  assert.equal(asks(), 0);
  // The click's capture listener reports the lost release before the click asks for the lock
  hook.escape("lost");
  hook.lock();
  assert.equal(asks(), 1);
});

test("Esc that ends the lock keeps the mouse released", () => {
  const { canvas, asks } = countingCanvas();
  const { clock, advance } = manualClock();
  const hook = makePageHook(canvas, () => false, true, clock);
  hook.escape("down");
  hook.unlocked();
  hook.lock();
  hook.escape("up");
  advance(ESCAPE_UP_DELAY_MS);
  assert.equal(asks(), 0);

  hook.lock();
  assert.equal(asks(), 1);
});

test("a lock that ends without Esc held changes nothing", () => {
  const { canvas, asks } = countingCanvas();
  const { clock, advance } = manualClock();
  const hook = makePageHook(canvas, () => false, true, clock);
  hook.unlocked();
  hook.escape("down");
  hook.lock();
  hook.escape("up");
  advance(ESCAPE_UP_DELAY_MS);
  assert.equal(asks(), 1);
});

/** A canvas that refuses each request with the next error name in the list, then grants. */
function refusingCanvas(names: string[]): { canvas: LockTarget; asks: unknown[] } {
  const asks: unknown[] = [];
  return {
    canvas: {
      requestPointerLock(options?: { unadjustedMovement: boolean }) {
        asks.push(options ?? "plain");
        const name = names.shift();
        return name ? Promise.reject(Object.assign(new Error(name), { name })) : Promise.resolve();
      },
    },
    asks,
  };
}

test("a lock refused too soon after a release asks once more when the wait is over", async () => {
  const { canvas, asks } = refusingCanvas(["SecurityError", "SecurityError"]);
  const { clock, advance } = manualClock();
  const hook = makePageHook(canvas, () => false, true, clock);
  hook.unlocked();
  advance(400);
  hook.lock();
  await settle();
  assert.deepEqual(asks, [{ unadjustedMovement: true }]);
  advance(RELOCK_COOLDOWN_MS - 400 - 1);
  assert.equal(asks.length, 1);
  advance(1);
  await settle();
  assert.equal(asks.length, 2);
  advance(RELOCK_COOLDOWN_MS * 2);
  await settle();
  assert.equal(asks.length, 2);
});

test("a retry does not ask once the game no longer wants the mouse", async () => {
  const { canvas, asks } = refusingCanvas(["SecurityError"]);
  const { clock, advance } = manualClock();
  const hook = makePageHook(canvas, () => false, true, clock);
  hook.unlocked();
  hook.lock();
  await settle();
  hook.wanted = false;
  advance(RELOCK_COOLDOWN_MS);
  await settle();
  assert.equal(asks.length, 1);
});

test("a refusal that arrives after a click or blur schedules no retry", async () => {
  const { canvas, asks } = refusingCanvas(["SecurityError"]);
  const { clock, advance } = manualClock();
  const hook = makePageHook(canvas, () => false, true, clock);
  hook.unlocked();
  hook.lock();
  hook.escape("lost");
  await settle();
  advance(RELOCK_COOLDOWN_MS * 2);
  await settle();
  assert.equal(asks.length, 1);
});

test("a refusal for a missing gesture neither retries nor falls back to the plain lock", async () => {
  const { canvas, asks } = refusingCanvas(["NotAllowedError"]);
  const { clock, advance } = manualClock();
  const hook = makePageHook(canvas, () => false, true, clock);
  hook.lock();
  await settle();
  advance(RELOCK_COOLDOWN_MS * 2);
  await settle();
  assert.deepEqual(asks, [{ unadjustedMovement: true }]);
});

test("a browser without raw movement gets the plain lock", async () => {
  const { canvas, asks } = refusingCanvas(["NotSupportedError"]);
  const hook = makePageHook(canvas, () => false, true, manualClock().clock);
  hook.lock();
  await settle();
  assert.deepEqual(asks, [{ unadjustedMovement: true }, "plain"]);
});

test("a right click on the canvas opens no browser menu", () => {
  const listeners: ((event: { preventDefault(): void }) => void)[] = [];
  keepRightClick({ addEventListener: (_type, listener) => listeners.push(listener) });
  let prevented = 0;
  for (const listener of listeners) listener({ preventDefault: () => (prevented += 1) });
  assert.equal(listeners.length, 1);
  assert.equal(prevented, 1);
});
