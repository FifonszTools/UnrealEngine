import { test } from "node:test";
import assert from "node:assert/strict";
import { readConfig, storageKey } from "../../../../Web/page/config.ts";
import { PAGE_SETTINGS } from "../../../../Web/shared/contract.gen.ts";

const sources = (metas: Record<string, string>, search = "", title = "My Game") => ({
  meta: (name: string) => metas[name] ?? null,
  search,
  title,
});

test("a missing meta takes the contract's default", () => {
  const c = readConfig(sources({}));
  for (const [name, entry] of Object.entries(PAGE_SETTINGS))
    assert.equal(c.settings[name as keyof typeof PAGE_SETTINGS], entry.default);
});

test("an unfilled placeholder counts as missing", () => {
  const c = readConfig(sources({ "ue-project": "%UE_PROJECT%", "ue-args": "%PAGE_ARGS%" }, "", "%UE_TITLE%"));
  assert.equal(c.project, "");
  assert.equal(c.title, "");
  assert.equal(c.settings["ue-args"], PAGE_SETTINGS["ue-args"].default);
});

const refusals: [string, string, string][] = [
  ["listed values", "ue-crash-consent", "sometimes"],
  ["page-only choices", "ue-start", "later"],
  ["numbers", "ue-max-dpr", "lots"],
  ["negative numbers", "ue-max-canvas-dpr", "-1"],
  ["chunk sizes", "ue-stage-chunk-kb", "2MB"],
];
for (const [name, setting, value] of refusals) {
  test(`a value outside its ${name} is refused and logged`, () => {
    const c = readConfig(sources({ [setting]: value }));
    assert.equal(
      c.settings[setting as keyof typeof PAGE_SETTINGS],
      PAGE_SETTINGS[setting as keyof typeof PAGE_SETTINGS].default,
    );
    assert.match(c.refused[0] ?? "", new RegExp(`^${setting}=${value} refused`));
  });
}

test("the game defaults to the project", () => {
  assert.equal(readConfig(sources({ "ue-project": "Lyra" })).game, "Lyra");
  assert.equal(readConfig(sources({ "ue-project": "Lyra", "ue-game": "LyraGame" })).game, "LyraGame");
});

const params: [string, string, unknown][] = [
  ["sw", "?sw=0", false],
  ["tier", "?tier=Deferred", "deferred"],
  ["tier", "?tier=mobile", null],
  ["threads", "?threads=force", null],
  ["threads", "?threads=0", "0"],
  ["harness", "?harness=1", true],
  ["session", "?ue-session=1", true],
];
for (const [key, search, expected] of params) {
  test(`${search} reads as ${key}=${String(expected)}`, () => {
    const p = readConfig(sources({}, search)).params as unknown as Record<string, unknown>;
    const field = { sw: "serviceWorker" }[key] ?? key;
    assert.equal(p[field], expected);
  });
}

test("storage keys name the project", () => {
  assert.equal(storageKey("Lyra", "gpucheck"), "ue.Lyra.gpucheck");
  assert.equal(storageKey("", "renderer"), "ue.game.renderer");
});
