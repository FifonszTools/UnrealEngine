import { test } from "node:test";
import assert from "node:assert/strict";
import {
  setPointerCapture,
  type CaptureDocument,
  type CaptureModule,
} from "../../../../Web/page/Engine/pointer-capture.ts";
import { makeEngineCalls } from "../../../../Web/page/Engine/engine-calls.ts";

function fakes(locked: boolean): { module: CaptureModule; doc: CaptureDocument; calls: string[] } {
  const calls: string[] = [];
  const module: CaptureModule = {
    ueWebPage: {
      wanted: false,
      lock: () => {
        calls.push("lock");
      },
    },
  };
  const doc: CaptureDocument = {
    pointerLockElement: locked ? {} : null,
    exitPointerLock: () => {
      calls.push("exit");
    },
  };
  return { module, doc, calls };
}

test("enabling marks the mouse wanted and tries the lock now", () => {
  const { module, doc, calls } = fakes(false);
  setPointerCapture(module, doc, true);
  assert.equal(module.ueWebPageWanted, true);
  assert.equal(module.ueWebPage?.wanted, true);
  assert.deepEqual(calls, ["lock"]);
});

test("without the engine's cursor, disabling releases a held lock", () => {
  const { module, doc, calls } = fakes(true);
  setPointerCapture(module, doc, false);
  assert.equal(module.ueWebPageWanted, false);
  assert.equal(module.ueWebPage?.wanted, false);
  assert.deepEqual(calls, ["exit"]);
});

test("disabling leaves a held lock to the engine's cursor when it is there", () => {
  const { module, doc, calls } = fakes(true);
  const canvas: { ueCursorWatch: () => void; ueCursorKept?: boolean } = {
    ueCursorWatch: () => {
      calls.push("watch");
    },
  };
  module.canvas = canvas;
  setPointerCapture(module, doc, false);
  assert.equal(module.ueWebPage?.wanted, false);
  assert.equal(canvas.ueCursorKept, true);
  assert.deepEqual(calls, ["watch"]);
  setPointerCapture(module, doc, true);
  assert.equal(canvas.ueCursorKept, false);
});

test("disabling without a lock leaves nothing kept for the engine's cursor", () => {
  const { module, doc, calls } = fakes(false);
  const canvas: { ueCursorWatch: () => void; ueCursorKept?: boolean } = {
    ueCursorWatch: () => {
      calls.push("watch");
    },
  };
  module.canvas = canvas;
  setPointerCapture(module, doc, false);
  assert.equal(canvas.ueCursorKept, false);
  assert.deepEqual(calls, ["watch"]);
});

test("disabling without a lock changes only the wanted flags", () => {
  const { module, doc, calls } = fakes(false);
  setPointerCapture(module, doc, false);
  assert.deepEqual(calls, []);
});

test("a call before the page hook exists is kept for the hook", () => {
  const module: CaptureModule = {};
  setPointerCapture(module, { pointerLockElement: null, exitPointerLock: () => undefined }, true);
  assert.equal(module.ueWebPageWanted, true);
});

test("the call table forwards to the same module and document", () => {
  const { module, doc, calls } = fakes(false);
  makeEngineCalls(module, doc).setPointerCapture(true);
  assert.equal(module.ueWebPage?.wanted, true);
  assert.deepEqual(calls, ["lock"]);
});
