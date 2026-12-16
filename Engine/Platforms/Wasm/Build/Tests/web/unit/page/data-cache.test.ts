import { test } from "node:test";
import assert from "node:assert/strict";
import type { PageToWorker } from "../../../../Web/shared/messages.ts";
import {
  CacheClient,
  listen,
  takeControl,
  turnOff,
  workerUrl,
  type DataCacheHost,
  type RegistrationLike,
  type WorkerLike,
} from "../../../../Web/page/data-cache.ts";

const SCOPE = "https://example.com/games/lyra/";
const worker = (sent: PageToWorker[]): WorkerLike => ({ scriptURL: SCOPE + "sw.js", postMessage: (m) => sent.push(m) });

function setup(opts: { controlled: boolean; registrations: string[]; unregister?: Promise<boolean> }) {
  const sent: PageToWorker[] = [];
  const unregistered: string[] = [];
  const registered: { url: string; type: string }[] = [];
  const listeners: Record<string, ((e: { data?: unknown }) => void)[]> = {};
  let controller: WorkerLike | null = opts.controlled ? worker(sent) : null;
  const registrations: RegistrationLike[] = opts.registrations.map((scope) => ({
    scope,
    active: worker(sent),
    unregister: () => {
      unregistered.push(scope);
      return opts.unregister ?? Promise.resolve(true);
    },
  }));
  const host: DataCacheHost = {
    container: {
      get controller() {
        return controller;
      },
      register: async (url, options) => {
        registered.push({ url, type: options.type });
        return registrations[0] ?? { scope: SCOPE, active: null, unregister: async () => true };
      },
      getRegistrations: async () => registrations,
      addEventListener: (type, l) => {
        (listeners[type] ??= []).push(l);
      },
    },
    scope: SCOPE,
    after: (_ms, run) => {
      setImmediate(run);
    },
    log: () => undefined,
  };
  const emit = (type: string, data?: unknown) => listeners[type]?.forEach((l) => l({ data }));
  return {
    host,
    sent,
    unregistered,
    registered,
    emit,
    take: () => {
      controller = worker(sent);
      emit("controllerchange");
    },
  };
}

test("?sw=0 unregisters only this folder's worker and says whether to reload", async () => {
  const s = setup({ controlled: true, registrations: [SCOPE, "https://example.com/games/"] });
  assert.equal(await turnOff(s.host, false), true);
  assert.deepEqual(s.unregistered, [SCOPE]);
  assert.deepEqual(s.sent, []);
});

test("the kill switch tells the worker to delete its cache first", async () => {
  const s = setup({ controlled: false, registrations: [SCOPE] });
  assert.equal(await turnOff(s.host, true), false);
  assert.deepEqual(s.sent, [{ type: "off" }]);
});

test("an unregister that never settles does not hold the page", async () => {
  const s = setup({ controlled: true, registrations: [SCOPE], unregister: new Promise(() => undefined) });
  assert.equal(await turnOff(s.host, false), true);
});

test("a hard reload asks the active worker to claim the page", async () => {
  const s = setup({ controlled: false, registrations: [SCOPE] });
  const control = takeControl(s.host, false);
  await new Promise((r) => setImmediate(r));
  assert.deepEqual(s.sent, [{ type: "claim" }]);
  s.take();
  assert.ok(await control);
});

test("the worker is registered as a classic script, which the browser fetches with the site's cookies", async () => {
  const s = setup({ controlled: true, registrations: [SCOPE] });
  await takeControl(s.host, true);
  assert.deepEqual(s.registered, [{ url: "sw.js?isolate=1", type: "classic" }]);
});

test("the isolation fallback registers the worker with its query", () => {
  assert.equal(workerUrl(true), "sw.js?isolate=1");
  assert.equal(workerUrl(false), "sw.js");
});

test("a controlled load binds, asks for earlier mismatches, prefetches; after a stop it sends nothing", () => {
  const sent: PageToWorker[] = [];
  const client = new CacheClient(worker(sent));
  client.start([]);
  assert.equal(client.prefetchTier("desktop"), true);
  assert.equal(client.prefetchTier("desktop"), false);
  assert.equal(client.prefetchTier("forward"), true);
  client.prefetchLate();
  client.prefetchLate();
  client.stop("gpu");
  client.moduleCompiled("x");
  assert.deepEqual(
    sent.map((m) => m.type),
    ["bind", "mismatches", "prefetch", "prefetch-tier", "prefetch-tier", "prefetch-late", "stop"],
  );
  assert.deepEqual(sent[5], { type: "prefetch-late", tier: "forward" });
});

test("worker messages reach their handler by type; other shapes are ignored", () => {
  const s = setup({ controlled: true, registrations: [] });
  const got: string[] = [];
  listen(s.host.container, {
    progress: (m) => got.push("progress " + m.url),
    log: (m) => got.push(m.text),
    mismatch: () => got.push("mismatch"),
    "file-problem": () => got.push("file"),
    "storage-low": () => got.push("low"),
    "sw-off": () => got.push("off"),
  });
  s.emit("message", { type: "log", text: "SW READY" });
  s.emit("message", "nonsense");
  s.emit("message", { type: "progress", url: "a", loaded: 1, cached: false });
  assert.deepEqual(got, ["SW READY", "progress a"]);
});
