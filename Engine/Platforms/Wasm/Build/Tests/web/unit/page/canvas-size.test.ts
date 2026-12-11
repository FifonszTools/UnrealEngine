import { test } from "node:test";
import assert from "node:assert/strict";
import { canvasSize, type CanvasInputs } from "../../../../Web/page/cmdline.ts";

const base: CanvasInputs = { devicePixelRatio: 2, maxDpr: 1, maxCanvasDpr: 2, cssWidth: 800, cssHeight: 400 };
const ROWS: [string, Partial<CanvasInputs>, number, number, number | null][] = [
  ["DPR 2 gets a 2x canvas and the scene keeps 1x", {}, 1600, 2, 0.5],
  ["DPR 1.5 gets a 1.5x canvas and the scene keeps 1x", { devicePixelRatio: 1.5 }, 1200, 1.5, 1 / 1.5],
  ["DPR 3 is capped at a 2x canvas", { devicePixelRatio: 3 }, 1600, 2, 0.5],
  ["DPR 1 renders at 1x", { devicePixelRatio: 1 }, 800, 1, null],
  ["DPR 1 with float noise renders at 1x", { devicePixelRatio: 1.0000000298023224 }, 800, 1, null],
  ["a canvas with no CSS size keeps the scene's density", { cssWidth: 0 }, 0, 1, null],
  ["ue-max-dpr above the device is capped by it", { maxDpr: 3 }, 1600, 2, null],
  ["ue-max-canvas-dpr 1 keeps the scene's density", { maxCanvasDpr: 1 }, 800, 1, null],
  ["ue-max-canvas-dpr 3 lets DPR 3 have a 3x canvas", { devicePixelRatio: 3, maxCanvasDpr: 3 }, 2400, 3, 1 / 3],
  ["a zoom ratio keeps its exact value", { devicePixelRatio: 2 / 3, maxDpr: 2 / 3 }, 533, 2 / 3, null],
  ["a dense canvas stays within the texture limit", { cssWidth: 5120 }, 8192, 1.6, 1 / 1.6],
  ["the texture limit never takes the canvas below the scene's density", { cssWidth: 10000 }, 10000, 1, null],
];
for (const [name, change, width, scale, scene] of ROWS) {
  test(`canvas: ${name}`, () => {
    const c = canvasSize({ ...base, ...change });
    assert.deepEqual([c.width, c.canvasScale, c.sceneScale], [width, scale, scene]);
  });
}
