import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { bumpSafeInsetEpoch, SAFE_INSET_EPOCH, SAFE_INSET_PROBES } from "../../../../Web/page/safe-insets.ts";

test("safe insets: the probes are as large as all four insets, so any one changing resizes one", () => {
	const sizes = SAFE_INSET_PROBES.join(";");
	for (const side of ["left", "top", "right", "bottom"]) {
		assert.match(sizes, new RegExp(`(width|height):var\\(--safe-${side}\\)`));
	}
	assert.equal(SAFE_INSET_PROBES.length, 2);
});

test("safe insets: every probe is hidden and lets the page's input through", () => {
	for (const style of SAFE_INSET_PROBES) {
		assert.match(style, /visibility:hidden/);
		assert.match(style, /pointer-events:none/);
	}
});

test("safe insets: each change counts up from zero on the page global the engine polls", () => {
	const page: Record<string, unknown> = {};
	bumpSafeInsetEpoch(page);
	bumpSafeInsetEpoch(page);
	assert.equal(page[SAFE_INSET_EPOCH], 2);
});

test("safe insets: the page stylesheet defines every custom property the probes use", () => {
	const css = readFileSync(new URL("../../../../Web/page.css", import.meta.url), "utf8");
	for (const side of ["left", "top", "right", "bottom"]) {
		assert.match(css, new RegExp(`--safe-${side}:\\s*env\\(safe-area-inset-${side}`));
	}
});
