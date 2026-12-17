import { test } from "node:test";
import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import {
  compileEarly,
  fetchGlue,
  refusedMismatch,
  type CompileHost,
} from "../../../../Web/page/module-loader.ts";
import type { CacheEntry } from "../../../../Web/shared/manifest.ts";

const GOOD = "var createUEModule;";
const hash = createHash("sha256").update(GOOD).digest("hex");
const listed: CacheEntry = {
  url: "G/Binaries/Wasm/G.js",
  size: GOOD.length,
  sha256: hash,
  pieces: [hash],
};
const sha256 = async (b: ArrayBuffer) => {
  const d = createHash("sha256").update(new Uint8Array(b)).digest();
  return d.buffer.slice(
    d.byteOffset,
    d.byteOffset + d.byteLength,
  ) as ArrayBuffer;
};
const serve = (bodies: (string | Error)[]) => {
  const inits: (RequestInit | undefined)[] = [];
  const fetch = async (_url: string, init?: RequestInit) => {
    inits.push(init);
    const body = bodies.shift() ?? GOOD;
    if (body instanceof Error) throw body;
    return new Response(body);
  };
  return { fetch, inits };
};

test("a glue that matches its list runs", async () => {
  assert.deepEqual(
    await fetchGlue(serve([GOOD]).fetch, listed, sha256, () => undefined),
    { type: "ok", text: GOOD },
  );
});

test("a glue that differs once is fetched again past the caches, and runs when that one matches", async () => {
  const s = serve(["old glue", GOOD]);
  const lines: string[] = [];
  assert.equal(
    (await fetchGlue(s.fetch, listed, sha256, (l) => lines.push(l))).type,
    "ok",
  );
  assert.equal(s.inits[1]?.cache, "reload");
  assert.equal(lines.length, 1);
});

test("a glue fetch that fails once is tried again past the caches, and runs", async () => {
  const s = serve([new Error("Failed to fetch"), GOOD]);
  const lines: string[] = [];
  assert.equal(
    (await fetchGlue(s.fetch, listed, sha256, (l) => lines.push(l))).type,
    "ok",
  );
  assert.equal(s.inits[1]?.cache, "reload");
  assert.equal(lines.length, 1);
});

test("a glue fetch that fails twice ends failed", async () => {
  const s = serve([new Error("offline"), new Error("offline")]);
  assert.equal(
    (await fetchGlue(s.fetch, listed, sha256, () => undefined)).type,
    "failed",
  );
});

test("a glue that differs twice, or whose second fetch fails, never runs", async () => {
  assert.equal(
    (
      await fetchGlue(
        serve(["old", "old"]).fetch,
        listed,
        sha256,
        () => undefined,
      )
    ).type,
    "mismatch",
  );
  assert.equal(
    (
      await fetchGlue(
        serve(["old", new Error("offline")]).fetch,
        listed,
        sha256,
        () => undefined,
      )
    ).type,
    "mismatch",
  );
});

test("the data cache's refusal stops at once with the worker's sizes", async () => {
  const header = JSON.stringify({
    expected: { size: 1, sha256: "a" },
    got: { size: 2, sha256: "b" },
  });
  const refused = new Response("", {
    status: 502,
    headers: { "X-UE-Mismatch": header },
  });
  assert.deepEqual(refusedMismatch(refused)?.got, { size: 2, sha256: "b" });
  const fetch = async () =>
    new Response("", { status: 502, headers: { "X-UE-Mismatch": header } });
  assert.deepEqual(await fetchGlue(fetch, listed, sha256, () => undefined), {
    type: "mismatch",
    got: { size: 2, sha256: "b" },
  });
});

const MODULE: CacheEntry = {
  url: "G/Binaries/Wasm/G.wasm",
  size: 4,
  sha256: "ab".repeat(32),
  pieces: ["ab".repeat(32)],
};

/** A body that sends `first` and then nothing, until the request's signal aborts it. */
const stalled = (
  first: Uint8Array,
  signal: AbortSignal | null | undefined,
): Response =>
  new Response(
    new ReadableStream<Uint8Array>({
      start(c) {
        c.enqueue(first);
        signal?.addEventListener("abort", () => {
          c.error(new DOMException("aborted", "AbortError"));
        });
      },
    }),
  );

const compileHost = (
  respond: (init: RequestInit | undefined) => Response,
  streamingFails: boolean,
  keepCodeCache = false,
) => {
  const inits: (RequestInit | undefined)[] = [];
  const fetched: Response[] = [];
  const streamed: Response[] = [];
  const timers: (() => void)[] = [];
  const problems: [number, number][] = [];
  const compiled: number[] = [];
  const host: CompileHost = {
    fetch: async (_url, init) => {
      inits.push(init);
      const response = respond(init);
      fetched.push(response);
      return response;
    },
    signal: new AbortController().signal,
    keepCodeCache,
    compileStreaming: async (r) => {
      streamed.push(await r);
      if (streamingFails)
        throw new TypeError("Response body loading was aborted");
      return {} as WebAssembly.Module;
    },
    compile: async (b) => {
      compiled.push(b.byteLength);
      return {} as WebAssembly.Module;
    },
    log: () => undefined,
    after: (_ms, run) => {
      timers.push(run);
      return () => {
        const i = timers.indexOf(run);
        if (i >= 0) timers.splice(i, 1);
      };
    },
    fileProblem: (status, got) => {
      problems.push([status, got]);
    },
  };
  return { host, inits, fetched, streamed, timers, problems, compiled };
};

test("the module compiles from a force-cache fetch when streaming works", async () => {
  const h = compileHost(() => new Response(new Uint8Array(4)), false);
  await compileEarly(h.host, MODULE);
  assert.deepEqual(
    h.inits.map((i) => i?.cache),
    ["force-cache"],
  );
});

test("the module streams without its URL, so the browser does not code-cache it", async () => {
  const h = compileHost(() => new Response(new Uint8Array(4)), false);
  await compileEarly(h.host, MODULE);
  const [streamed] = h.streamed;
  assert.ok(streamed);
  assert.notEqual(streamed, h.fetched[0]);
  assert.equal(streamed.url, "");
  assert.equal(streamed.headers.get("Content-Type"), "application/wasm");
  assert.equal((await streamed.arrayBuffer()).byteLength, 4);
});

test("with the code cache setting on, the fetched response itself streams, so the browser may code-cache it", async () => {
  const h = compileHost(() => new Response(new Uint8Array(4)), false, true);
  await compileEarly(h.host, MODULE);
  assert.equal(h.streamed[0], h.fetched[0]);
});

test("an error status streams as fetched, for the retry to report", async () => {
  const h = compileHost(() => new Response("", { status: 404 }), false);
  await compileEarly(h.host, MODULE);
  assert.equal(h.streamed[0], h.fetched[0]);
});

test("a failed streaming compile retries once past the HTTP cache and compiles the bytes", async () => {
  const h = compileHost(() => new Response(new Uint8Array(4)), true);
  await compileEarly(h.host, MODULE);
  assert.deepEqual(
    h.inits.map((i) => i?.cache),
    ["force-cache", "no-store"],
  );
  assert.deepEqual(h.compiled, [4]);
  assert.deepEqual(h.problems, []);
  assert.equal(
    h.timers.length,
    0,
    "the stall timer is cancelled once the retry is done",
  );
});

test("a retry that stalls is aborted and the module is reported incomplete", async () => {
  const h = compileHost(
    (init) =>
      init?.cache === "no-store"
        ? stalled(new Uint8Array(3), init.signal)
        : new Response(""),
    true,
  );
  const result = compileEarly(h.host, MODULE);
  while (h.timers.length === 0 || h.inits.length < 2)
    await new Promise((r) => setTimeout(r, 0));
  await new Promise((r) => setTimeout(r, 0));
  h.timers[0]?.();
  await assert.rejects(result);
  assert.deepEqual(h.problems, [[0, 3]]);
});
