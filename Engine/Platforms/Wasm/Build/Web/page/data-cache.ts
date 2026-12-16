// The page's side of the data cache (the service worker, sw.js): registering it, binding this load's file list, the
// prefetch messages, and turning it off for ?sw=0 or the host's kill switch ({"sw": "off"} in wasm-cache.json).
import type { CacheEntry, Tier } from "../shared/manifest.ts";
import type { PageToWorker, WorkerToPage } from "../shared/messages.ts";

export interface WorkerLike {
  readonly scriptURL: string;
  postMessage(message: PageToWorker): void;
}
export interface RegistrationLike {
  readonly scope: string;
  readonly active: WorkerLike | null;
  unregister(): Promise<boolean>;
}
export interface WorkerContainerLike {
  readonly controller: WorkerLike | null;
  register(url: string, options: { type: "classic" }): Promise<RegistrationLike>;
  getRegistrations(): Promise<readonly RegistrationLike[]>;
  addEventListener(type: "message" | "controllerchange", listener: (event: { data?: unknown }) => void): void;
}

export interface DataCacheHost {
  readonly container: WorkerContainerLike;
  /** The page's own folder, which is the worker's scope (another folder's worker belongs to another game). */
  readonly scope: string;
  after(ms: number, run: () => void): void;
  log(line: string): void;
}

/** A hard reload starts without a controller; an active worker may take the load over if asked. */
export const CLAIM_WAIT_MS = 2000;
/** A first visit's worker installs before it can control anything. */
export const INSTALL_WAIT_MS = 15000;
/** An unregister that never settles must not hold the page. */
export const UNREGISTER_WAIT_MS = 3000;

export const workerUrl = (isolate: boolean): string => (isolate ? "sw.js?isolate=1" : "sw.js");

const within = <T>(host: DataCacheHost, ms: number, work: Promise<T>, late: T): Promise<T> =>
  new Promise((resolve) => {
    host.after(ms, () => {
      resolve(late);
    });
    work.then(resolve, () => {
      resolve(late);
    });
  });

/** This folder's worker only: unregistering a parent folder's would turn off another game's cache. */
async function ownRegistrations(host: DataCacheHost): Promise<RegistrationLike[]> {
  const all = await within(host, UNREGISTER_WAIT_MS, host.container.getRegistrations(), []);
  return all.filter((r) => r.scope === host.scope);
}

/**
 * Turns the data cache off for this folder. With the kill switch the worker is also told to delete its cache. Returns
 * true when the page was under the worker's control, so it must reload once to load without it.
 */
export async function turnOff(host: DataCacheHost, kill: boolean): Promise<boolean> {
  const controlled = host.container.controller !== null;
  for (const registration of await ownRegistrations(host)) {
    if (kill) registration.active?.postMessage({ type: "off" });
    const gone = await within(host, UNREGISTER_WAIT_MS, registration.unregister(), false);
    host.log(
      `PAGE SW_OFF unregistered ${registration.scope}${gone ? "" : " (no answer)"}${kill ? ", cache deleted" : ""}`,
    );
  }
  return controlled;
}

const current = (container: WorkerContainerLike): WorkerLike | null => container.controller;

/** Registers the worker and waits until it controls this load. Returns the controller, or null for an uncached load. */
export async function takeControl(host: DataCacheHost, isolate: boolean): Promise<WorkerLike | null> {
  // A module worker script is fetched without cookies, so a host that signs visitors in by cookie refuses it.
  const registration = await host.container.register(workerUrl(isolate), { type: "classic" });
  if (host.container.controller) return host.container.controller;
  const active = registration.active;
  await new Promise<void>((resolve) => {
    host.container.addEventListener("controllerchange", () => {
      resolve();
    });
    active?.postMessage({ type: "claim" });
    host.after(active ? CLAIM_WAIT_MS : INSTALL_WAIT_MS, resolve);
  });
  // Read again: the controller changes while the page waits.
  const controller = current(host.container);
  host.log(
    controller ? "PAGE SW_CLAIMED: the worker took over this load" : "PAGE SW not controlling this load: uncached",
  );
  return controller;
}

export type WorkerHandlers = { readonly [K in WorkerToPage["type"]]: (m: Extract<WorkerToPage, { type: K }>) => void };

const isWorkerMessage = (data: unknown): data is WorkerToPage =>
  typeof data === "object" && data !== null && typeof (data as { type?: unknown }).type === "string";

/** Routes each worker message to its handler; one place for every shape (shared/messages.ts). */
export function listen(container: WorkerContainerLike, handlers: WorkerHandlers): void {
  container.addEventListener("message", (event) => {
    if (!isWorkerMessage(event.data)) return;
    const handler = handlers[event.data.type] as ((m: WorkerToPage) => void) | undefined;
    handler?.(event.data);
  });
}

/** The messages a controlled load sends, in order; after a stop it sends nothing more. */
export class CacheClient {
  private stopped = false;
  private lateSent = false;
  private tier: Tier | null = null;

  private readonly controller: WorkerLike;

  constructor(controller: WorkerLike) {
    this.controller = controller;
  }

  /** Ties the worker to this build's list, asks for anything it found before this page listened, and starts the download. */
  start(files: readonly CacheEntry[]): void {
    this.send({ type: "bind", files });
    this.send({ type: "mismatches" });
    this.send({ type: "prefetch" });
  }

  /** The tier's own files; a second, different tier means the RHI fell back. */
  prefetchTier(tier: Tier): boolean {
    if (tier === this.tier) return false;
    this.tier = tier;
    this.send({ type: "prefetch-tier", tier });
    return true;
  }

  /** At ready: the files the game loads later. */
  prefetchLate(): void {
    if (this.lateSent) return;
    this.lateSent = true;
    this.send(this.tier ? { type: "prefetch-late", tier: this.tier } : { type: "prefetch-late" });
  }

  moduleCompiled(url: string): void {
    this.send({ type: "module-compiled", url });
  }

  stop(why: string): void {
    this.send({ type: "stop", why });
    this.stopped = true;
  }

  private send(message: PageToWorker): void {
    if (!this.stopped) this.controller.postMessage(message);
  }
}
