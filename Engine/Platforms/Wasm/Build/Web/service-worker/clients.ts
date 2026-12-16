// Which build each tab reads: page bindings, Worker clients matched to their page, and pages that stopped.
import { parseCacheList, type CacheEntry } from "../shared/manifest.ts";
import type { PageToWorker } from "../shared/messages.ts";
import { indexFiles, type FileMap } from "./manifest.ts";
import { NOT_RELEASED, type Release } from "./schedule.ts";

export interface Binding {
  readonly list: readonly CacheEntry[];
  readonly files: FileMap;
  /** When the page bound (wall clock): a Worker is matched to the newest live page. */
  readonly at: number;
}

/** What a binding looks like in Cache Storage, so a restarted worker keeps serving each tab its build. */
export interface SavedBinding {
  readonly list: readonly CacheEntry[];
  readonly at: number;
  /** Saved with the binding so a worker Chrome stopped and restarted still knows what the page released. */
  readonly release?: Release;
}

const isRelease = (value: unknown): value is Release => {
  const r = value as Partial<Release> | undefined;
  return typeof r?.released === "boolean" && typeof r.ready === "boolean" && Array.isArray(r.lateTiers);
};

/** A saved binding read back from Cache Storage, or undefined if it is not one. */
export function savedBinding(value: unknown): SavedBinding | undefined {
  const saved = value as { list?: unknown; at?: unknown; release?: unknown } | undefined;
  try {
    const list = parseCacheList(saved?.list);
    if (list.kind !== "files" || typeof saved?.at !== "number") {
      return undefined;
    }
    return isRelease(saved.release)
      ? { list: list.files, at: saved.at, release: saved.release }
      : { list: list.files, at: saved.at };
  } catch {
    return undefined;
  }
}

/** The newest binding among live pages, for a Worker client the worker has not matched yet. */
export function newestLive(bound: ReadonlyMap<string, Binding>, live: ReadonlySet<string>): string | undefined {
  const candidates = [...bound].filter(([id]) => live.has(id)).sort(([, a], [, b]) => b.at - a.at);
  return candidates[0]?.[0];
}

export interface PageFacts {
  readonly url: string;
}

/** `clients.claim()` takes every page in scope, so a `?sw=0` page open there would lose its bypass: then nothing is claimed. */
export function mayClaim(pages: readonly PageFacts[], scope: string): boolean {
  return !pages.some((page) => page.url.startsWith(scope) && new URL(page.url).searchParams.get("sw") === "0");
}

/** The page's `off` counts only from this worker's own folder; a page deeper down under this worker is another stage. */
export const inScopeFolder = (pageUrl: string, scope: string): boolean => new URL(".", pageUrl).href === scope;

const MESSAGE_TYPES: ReadonlySet<string> = new Set<PageToWorker["type"]>([
  "bind",
  "claim",
  "hold-loads",
  "prefetch",
  "prefetch-tier",
  "prefetch-late",
  "module-compiled",
  "mismatches",
  "stop",
  "off",
]);

/** The message if it is one of shared/messages.ts; anything else is ignored. A bind's list is checked when it is used. */
export function asMessage(data: unknown): PageToWorker | undefined {
  const type = (data as { type?: unknown } | null)?.type;
  return typeof type === "string" && MESSAGE_TYPES.has(type) ? (data as PageToWorker) : undefined;
}

export class Clients {
  private readonly bound = new Map<string, Binding>();
  private readonly workerPage = new Map<string, string>();
  private readonly windows = new Set<string>();
  private readonly stopped = new Set<string>();
  private readonly releases = new Map<string, Release>();
  /** Pages that sent `hold-loads` and no `prefetch` yet. Not saved: a restarted worker starts loads as usual. */
  private readonly holding = new Set<string>();

  private readonly scope: string;

  constructor(scope: string) {
    this.scope = scope;
  }

  /** A window that has posted a message is a page; its reads count toward its own loads and its stop. */
  sawWindow(id: string): void {
    this.windows.add(id);
  }

  bind(id: string, saved: SavedBinding): void {
    this.windows.add(id);
    this.bound.set(id, { list: saved.list, files: indexFiles(saved.list, this.scope), at: saved.at });
  }

  /** A binding read back from Cache Storage after a restart; one made in this worker's life wins. */
  restore(id: string, saved: SavedBinding): void {
    if (!this.bound.has(id)) {
      this.bind(id, saved);
      if (saved.release) {
        this.releases.set(id, saved.release);
      }
    }
  }

  /** What to save for a page: its binding and its release, or undefined for a page with no binding. */
  saved(page: string): SavedBinding | undefined {
    const binding = this.bound.get(page);
    return binding && { list: binding.list, at: binding.at, release: this.release(page) };
  }

  /** The files a client's reads come from: its own binding, or its page's for a Worker client matched before. */
  filesFor(clientId: string): FileMap | undefined {
    const page = this.bound.has(clientId) ? clientId : this.workerPage.get(clientId);
    return page === undefined ? undefined : this.bound.get(page)?.files;
  }

  /** Matches a Worker client to the newest live page, once; it keeps that page from then on. */
  matchWorker(workerId: string, live: ReadonlySet<string>): FileMap | undefined {
    const page = newestLive(this.bound, live);
    if (page !== undefined) {
      this.workerPage.set(workerId, page);
    }
    return this.filesFor(workerId);
  }

  /** Who a client's reads start loads for; `""` is a client the worker cannot tie to a page, which never stops. */
  wanterOf(clientId: string): string {
    return this.windows.has(clientId) ? clientId : "";
  }

  /** The page a client belongs to (a Worker client's matched page), or the client itself when no page is known. */
  pageOf(clientId: string): string {
    return this.bound.has(clientId) ? clientId : (this.workerPage.get(clientId) ?? clientId);
  }

  stop(id: string): void {
    this.stopped.add(id);
  }

  isStopped = (id: string): boolean => this.stopped.has(id);

  release(page: string): Release {
    return this.releases.get(page) ?? NOT_RELEASED;
  }

  setRelease(page: string, release: Release): void {
    this.releases.set(page, release);
  }

  /** The page's `hold-loads` (true) and the `prefetch` that ends it (false). */
  holdLoads(page: string, held: boolean): void {
    if (held) {
      this.holding.add(page);
    } else {
      this.holding.delete(page);
    }
  }

  loadsHeld(page: string): boolean {
    return this.holding.has(page);
  }

  /** Drops the bindings of pages that are gone. Returns their ids, so their saved bindings can go too. */
  dropGone(live: ReadonlySet<string>): string[] {
    const gone = [...this.bound.keys()].filter((id) => !live.has(id));
    for (const id of gone) {
      this.bound.delete(id);
      this.releases.delete(id);
      this.holding.delete(id);
    }
    return gone;
  }

  /** Every list a live page is bound to: a tab on build N keeps build N's files after the deploy of N+1. */
  boundLists(): (readonly CacheEntry[])[] {
    return [...this.bound.values()].map((binding) => binding.list);
  }
}
