import { test } from "node:test";
import assert from "node:assert/strict";
import type { CacheEntry } from "../../../Web/shared/manifest.ts";
import { DataCache } from "../../../Web/service-worker/worker.ts";
import {
  bytesOf,
  entryFor,
  fakeWorld,
  logLines,
  postedOf,
  SCOPE,
  type Bytes,
  type FakeWorld,
} from "./fakes.ts";

const PAGE = { id: "page-1", url: `${SCOPE}index.html` };

interface Stage {
  readonly world: FakeWorld;
  readonly worker: DataCache;
  readonly list: CacheEntry[];
  /** Fetches through the worker as `clientId` and waits for everything the fetch event was held for. */
  get(
    path: string,
    init?: RequestInit,
    clientId?: string,
  ): Promise<Response | undefined>;
}

async function stage(
  files: [string, Bytes, Partial<CacheEntry>?][],
  isolating = false,
): Promise<Stage> {
  const world = fakeWorld();
  const list: CacheEntry[] = [];
  for (const [path, bytes, extra] of files) {
    world.host.files.set(`${SCOPE}${path}`, bytes);
    list.push(await entryFor(path, bytes, extra));
  }
  world.host.files.set(
    `${SCOPE}wasm-cache.json`,
    new TextEncoder().encode(JSON.stringify(list)),
  );
  const worker = new DataCache(world.io, isolating);
  const get = async (
    path: string,
    init: RequestInit = {},
    clientId = PAGE.id,
  ): Promise<Response | undefined> => {
    const held: Promise<unknown>[] = [];
    const answer = await worker.onFetch(
      new Request(`${SCOPE}${path}`, init),
      clientId,
      (work) => held.push(work),
    );
    await Promise.allSettled(held);
    return answer;
  };
  return { world, worker, list, get };
}

const PAK = "Game/Content/Paks/pakchunk0-Wasm.ucas";
const SCRIPT = "Game/Binaries/Wasm/Game.js";
const MODULE = "Game/Binaries/Wasm/Game.wasm";
const bytesIn = async (response: Response | undefined): Promise<Bytes> =>
  new Uint8Array(await response!.arrayBuffer());
const gets = (s: Stage, path: string) =>
  s.world.host.sent.filter((sent) => sent.url.startsWith(`${SCOPE}${path}`));

test("HEAD of a listed file is answered from the list", async () => {
  const s = await stage([[PAK, bytesOf(500)]]);
  const response = await s.get(PAK, { method: "HEAD" });
  assert.equal(response?.headers.get("Content-Length"), "500");
  assert.equal(gets(s, PAK).length, 0);
});

test("a listed file loads whole once, is stored, and its ranges come from the cache", async () => {
  const body = bytesOf(3000);
  const s = await stage([[PAK, body]]);
  const first = await s.get(PAK, { headers: { Range: "bytes=0-99" } });
  assert.equal(first?.status, 206);
  assert.deepEqual(await bytesIn(first), body.slice(0, 100));
  const second = await s.get(PAK, { headers: { Range: "bytes=2000-" } });
  assert.deepEqual(await bytesIn(second), body.slice(2000));
  assert.equal(second?.headers.get("Content-Range"), "bytes 2000-2999/3000");
  assert.deepEqual(
    gets(s, PAK).map((sent) => [sent.url.includes("?v="), sent.range]),
    [[true, null]],
  );
  const status = (await (await s.get("__sw"))?.json()) as {
    loads: unknown;
    files: number;
  };
  assert.deepEqual(
    [status.files, status.loads],
    [1, { [`${SCOPE}${PAK}`]: "stored" }],
  );
});

test("unlisted files, the session stream and POSTs pass through", async () => {
  const s = await stage([[PAK, bytesOf(10)]]);
  s.world.host.files.set(`${SCOPE}other.txt`, bytesOf(3));
  assert.equal((await s.get("other.txt"))?.status, 200);
  assert.equal(
    await s.worker.onFetch(
      new Request("https://game.test/__ue/session"),
      PAGE.id,
      () => undefined,
    ),
    undefined,
  );
  assert.equal(
    await s.worker.onFetch(
      new Request(`${SCOPE}x`, { method: "POST" }),
      PAGE.id,
      () => undefined,
    ),
    undefined,
  );
});

test("the kill switch deletes the cache, unregisters, tells the page and passes every request on", async () => {
  const s = await stage([[PAK, bytesOf(10)]]);
  s.world.host.files.set(
    `${SCOPE}wasm-cache.json`,
    new TextEncoder().encode('{"sw":"off"}'),
  );
  await s.get(PAK);
  assert.deepEqual(s.world.events, ["delete cache", "unregister"]);
  assert.equal(postedOf(s.world, "sw-off").length, 1);
  assert.equal(await s.get(PAK), undefined);
  await s.worker.onMessage(PAGE, { type: "bind", files: s.list });
  assert.equal(s.world.cacheExists, false);
  assert.equal(
    ((await (await s.get("__sw"))?.json()) as { killed: boolean }).killed,
    true,
  );
});

test("a page's off is taken only from the worker's own folder", async () => {
  const s = await stage([[PAK, bytesOf(10)]]);
  await s.worker.onMessage(
    { id: "deep", url: `${SCOPE}deeper/index.html` },
    { type: "off" },
  );
  assert.deepEqual(s.world.events, []);
  await s.worker.onMessage(PAGE, { type: "off" });
  assert.deepEqual(s.world.events, ["delete cache", "unregister"]);
});

test("a missing listed file is reported once per page, and logged once", async () => {
  const s = await stage([[PAK, bytesOf(10)]]);
  s.world.host.files.delete(`${SCOPE}${PAK}`);
  assert.equal((await s.get(PAK))?.status, 404);
  assert.equal((await s.get(PAK))?.status, 404);
  assert.deepEqual(postedOf(s.world, "file-problem"), [
    { type: "file-problem", url: PAK, status: 404, expected: 10, got: -1 },
  ]);
  assert.equal(
    logLines(s.world).filter((line) => line.startsWith("SW FILE_PROBLEM"))
      .length,
    1,
  );
  await s.get(PAK, {}, "page-2");
  assert.equal(postedOf(s.world, "file-problem").length, 2);
});

test("a script that differs twice is refused with 502 and the page is told", async () => {
  const s = await stage([[SCRIPT, bytesOf(100)]]);
  s.world.host.files.set(`${SCOPE}${SCRIPT}`, bytesOf(112));
  const first = await s.get(SCRIPT);
  await assert.rejects(first!.arrayBuffer());
  const refused = await s.get(SCRIPT);
  assert.equal(refused?.status, 502);
  assert.match(refused?.headers.get("X-UE-Mismatch") ?? "", /"size":112/);
  assert.deepEqual(
    postedOf(s.world, "mismatch").map((m) => [m.kind, m.got.size]),
    [["code", 112]],
  );
  assert.equal(gets(s, SCRIPT).length, 2);
});

test("a data file that differs is served from the network and the page is told once", async () => {
  const s = await stage([[PAK, bytesOf(100)]]);
  s.world.host.files.set(`${SCOPE}${PAK}`, bytesOf(100, 3));
  await (await s.get(PAK, { headers: { Range: "bytes=0-9" } }))?.arrayBuffer();
  const again = await s.get(PAK, { headers: { Range: "bytes=0-9" } });
  assert.deepEqual(await bytesIn(again), bytesOf(100, 3).slice(0, 10));
  assert.equal(postedOf(s.world, "mismatch").length, 1);
  await s.worker.onMessage(PAGE, { type: "mismatches" });
  assert.equal(postedOf(s.world, "mismatch").length, 2);
});

test("the worker leaves the module to the network and checks the HTTP cache's copy once compiled", async () => {
  const s = await stage([[MODULE, bytesOf(200)]]);
  const compiled = {
    type: "module-compiled",
    url: `${SCOPE}${MODULE}`,
  } as const;
  assert.equal(
    await s.get(MODULE),
    undefined,
    "no respondWith: the browser fetches it",
  );
  await s.worker.onMessage(PAGE, compiled);
  assert.deepEqual(
    gets(s, MODULE).map((sent) => sent.cache),
    ["only-if-cached"],
  );
  assert.equal(postedOf(s.world, "mismatch").length, 0);
});

test("a module that differs is code: the page is told, and its reads are refused from then on", async () => {
  const s = await stage([[MODULE, bytesOf(200)]]);
  s.world.host.files.set(`${SCOPE}${MODULE}`, bytesOf(200, 9));
  await s.worker.onMessage(PAGE, {
    type: "module-compiled",
    url: `${SCOPE}${MODULE}`,
  });
  assert.deepEqual(
    postedOf(s.world, "mismatch").map((m) => m.kind),
    ["code"],
  );
  assert.deepEqual(
    gets(s, MODULE).map((sent) => sent.cache),
    ["only-if-cached", "reload"],
  );
  const asked = `${MODULE}?v=${s.list[0]?.sha256 ?? ""}`; // the page asks for the listed version
  assert.equal((await s.get(asked))?.status, 502);
});

test("a module the HTTP cache lost is fetched with reload after compile, which refills the cache", async () => {
  const s = await stage([[MODULE, bytesOf(200)]]);
  s.world.host.httpCacheEmpty = true;
  await s.worker.onMessage(PAGE, {
    type: "module-compiled",
    url: `${SCOPE}${MODULE}`,
  });
  assert.deepEqual(
    gets(s, MODULE).map((sent) => sent.cache),
    ["only-if-cached", "reload"],
  );
  assert.equal(postedOf(s.world, "mismatch").length, 0);
});

test("no room: the read goes to the network, nothing is stored, and the pages hear storage-low once", async () => {
  const s = await stage([[PAK, bytesOf(1000)]]);
  s.world.quota = { usage: 99, quota: 100 };
  await s.get(PAK, { headers: { Range: "bytes=0-9" } });
  await s.get(PAK, { headers: { Range: "bytes=0-9" } });
  assert.deepEqual(postedOf(s.world, "storage-low"), [
    { type: "storage-low", usage: 99, quota: 100 },
  ]);
  assert.equal(
    [...s.world.cache.bytes.keys()].filter((key) => key.includes("&piece="))
      .length,
    0,
  );
});

test("prefetch loads the script and boot data; a pick adds its tier; the ready release adds the late files", async () => {
  const s = await stage([
    [SCRIPT, bytesOf(10)],
    [MODULE, bytesOf(10)],
    [PAK, bytesOf(10)],
    ["Game/Content/Paks/pakchunk1-Wasm.ucas", bytesOf(10), { late: true }],
    [
      "Game/Content/TierPaks/forward/Paks/fwd.ucas",
      bytesOf(10),
      { tier: "forward" },
    ],
    [
      "Game/Content/TierPaks/deferred/Paks/def.ucas",
      bytesOf(10),
      { tier: "deferred" },
    ],
  ]);
  const fetched = (): string[] =>
    s.world.host.sent
      .map((sent) => sent.url.split("?")[0]?.split("/").pop() ?? "")
      .filter((n) => n !== "wasm-cache.json");
  await s.worker.onMessage(PAGE, { type: "bind", files: s.list });
  await s.worker.onMessage(PAGE, { type: "prefetch" });
  assert.deepEqual(fetched(), ["Game.js", "pakchunk0-Wasm.ucas"]);
  await s.worker.onMessage(PAGE, { type: "prefetch-tier", tier: "forward" });
  await s.worker.onMessage(PAGE, { type: "prefetch-tier", tier: "mobile" });
  assert.deepEqual(fetched().slice(2), ["fwd.ucas"]);
  await s.worker.onMessage(PAGE, { type: "prefetch-late" });
  assert.deepEqual(fetched().slice(3), ["pakchunk1-Wasm.ucas"]);
});

test("a late file's range before the release is a network range; after it, the whole file loads", async () => {
  const late = "Game/Content/Paks/pakchunk1-Wasm.ucas";
  const s = await stage([[late, bytesOf(100), { late: true }]]);
  await s.worker.onMessage(PAGE, { type: "bind", files: s.list });
  await s.get(late, { headers: { Range: "bytes=0-9" } });
  assert.deepEqual(
    gets(s, late).map((sent) => sent.range),
    ["bytes=0-9"],
  );
  await s.worker.onMessage(PAGE, { type: "prefetch-late" });
  assert.deepEqual(
    gets(s, late).map((sent) => sent.range),
    ["bytes=0-9", null],
  );
});

test("a page that holds its prefetch: ranges are network ranges and start no load until its prefetch", async () => {
  const s = await stage([[PAK, bytesOf(100)]]);
  await s.worker.onMessage(PAGE, { type: "bind", files: s.list });
  await s.worker.onMessage(PAGE, { type: "hold-loads" });
  await s.get(PAK, { headers: { Range: "bytes=0-9" } });
  await s.get(PAK, { headers: { Range: "bytes=20-29" } });
  assert.deepEqual(
    gets(s, PAK).map((sent) => sent.range),
    ["bytes=0-9", "bytes=20-29"],
  );
  await s.worker.onMessage(PAGE, { type: "prefetch" });
  await s.get(PAK, { headers: { Range: "bytes=40-49" } });
  assert.deepEqual(
    gets(s, PAK).map((sent) => sent.range),
    ["bytes=0-9", "bytes=20-29", null],
  );
});

test("a stopped page's reads go to the network and store nothing", async () => {
  const s = await stage([[PAK, bytesOf(100)]]);
  await s.worker.onMessage(PAGE, { type: "bind", files: s.list });
  await s.worker.onMessage(PAGE, { type: "stop", why: "gpu" });
  await s.get(PAK, { headers: { Range: "bytes=0-9" } });
  assert.deepEqual(
    gets(s, PAK).map((sent) => sent.range),
    ["bytes=0-9"],
  );
  assert.ok(
    logLines(s.world).some((line) => line.startsWith("SW STOP gpu: 0 loads")),
  );
});

test("a restarted worker serves a bound page from its saved binding while the list fetch hangs", async () => {
  const s = await stage([[PAK, bytesOf(100)]]);
  await s.worker.onMessage(PAGE, { type: "bind", files: s.list });
  await s.get(PAK);
  s.world.host.respond = (url) =>
    url.endsWith("wasm-cache.json")
      ? new Promise<Response>(() => undefined)
      : undefined;
  const restarted = new DataCache(s.world.io, false);
  const response = await restarted.onFetch(
    new Request(`${SCOPE}${PAK}`, { headers: { Range: "bytes=0-9" } }),
    PAGE.id,
    () => {
      /* nothing to hold */
    },
  );
  assert.deepEqual(await bytesIn(response), bytesOf(100).slice(0, 10));
});

test("a restarted worker keeps the page's late release: a late range then loads the whole file", async () => {
  const late = "Game/Content/Paks/pakchunk1-Wasm.ucas";
  const s = await stage([[late, bytesOf(100), { late: true }]]);
  await s.worker.onMessage(PAGE, { type: "bind", files: s.list });
  await s.worker.onMessage(PAGE, { type: "prefetch-late" });
  await s.world.cache.delete(`${SCOPE}${late}?v=${s.list[0]?.sha256 ?? ""}`);
  const restarted = new DataCache(s.world.io, false);
  const held: Promise<unknown>[] = [];
  await restarted.onFetch(
    new Request(`${SCOPE}${late}`, { headers: { Range: "bytes=0-9" } }),
    PAGE.id,
    (work) => held.push(work),
  );
  await Promise.allSettled(held);
  assert.equal(
    gets(s, late).at(-1)?.range,
    null,
    "the whole file, not a network range",
  );
});

test("with isolation on, the game page's navigation gets COOP and COEP; without, the browser fetches it", async () => {
  const s = await stage([[PAK, bytesOf(10)]], true);
  s.world.host.files.set(SCOPE, new TextEncoder().encode("<html>"));
  const page = await s.get("", { mode: "same-origin" });
  assert.equal(page?.headers.get("Cross-Origin-Opener-Policy"), null);
  const navigation = await s.worker.onFetch(
    navigate(SCOPE),
    PAGE.id,
    () => undefined,
  );
  assert.equal(
    navigation?.headers.get("Cross-Origin-Embedder-Policy"),
    "require-corp",
  );
  const plain = await stage([[PAK, bytesOf(10)]]);
  assert.equal(
    plain.worker.onFetch(navigate(SCOPE), PAGE.id, () => undefined),
    undefined,
  );
});

/** Node's Request refuses mode "navigate", so the fake sets it on the instance. */
function navigate(url: string): Request {
  return Object.defineProperty(new Request(url), "mode", { value: "navigate" });
}

test("claim is skipped while a ?sw=0 page is open in scope", async () => {
  const s = await stage([[PAK, bytesOf(10)]]);
  s.world.pages.push({ id: "bypass", url: `${SCOPE}index.html?sw=0` });
  await s.worker.onMessage(PAGE, { type: "claim" });
  assert.deepEqual(s.world.events, []);
  assert.ok(
    logLines(s.world).some((line) => line.startsWith("SW CLAIM skipped")),
  );
});
