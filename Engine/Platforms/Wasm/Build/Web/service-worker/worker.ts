// The data cache: routes each request and page message, owns the list and the bindings, and turns itself off on request.
import type { CacheEntry } from "../shared/manifest.ts";
import { parseCacheList } from "../shared/manifest.ts";
import type { PageToWorker, WorkerToPage } from "../shared/messages.ts";
import { asMessage, Clients, inScopeFolder, mayClaim, savedBinding } from "./clients.ts";
import type { Io, PageClient } from "./io.ts";
import { isolate, needsIsolation } from "./isolation.ts";
import { fileUrlOf, ListSource, versionedUrl, type FileMap } from "./manifest.ts";
import { Prefetcher } from "./prefetch.ts";
import { headResponse, parseRange, routeOf } from "./reads.ts";
import { FileServer, type Hold } from "./serve.ts";
import { fileKeyOf, internalKey, pruneVictims, Store } from "./store.ts";

/** The `__sw` status keeps this many recent log lines. */
const RECENT_LOG_LINES = 50;

export class DataCache {
  private readonly store: Store;
  private readonly clients: Clients;
  private readonly list: ListSource;
  private readonly server: FileServer;
  private readonly prefetcher: Prefetcher;
  private readonly recentLog: string[] = [];
  private bindingsRead: Promise<void> | undefined;
  private killed = false;

  private readonly io: Io;
  private readonly isolating: boolean;

  constructor(io: Io, isolating: boolean) {
    this.io = io;
    this.isolating = isolating;
    const log = (text: string): void => {
      this.log(text);
    };
    this.store = new Store(io.openCache, async () => !this.killed && (await this.currentFiles()) !== undefined);
    this.clients = new Clients(io.scope);
    this.list = new ListSource({
      scope: io.scope,
      fetch: (url, init) => io.fetch(url, init),
      lastGood: () => this.lastGoodList(),
      keep: (list) => this.store.putJson(internalKey(io.scope, "list"), list),
      log,
      now: io.now,
    });
    const postAll = (message: WorkerToPage): void => void this.postAll(message);
    this.server = new FileServer({ io, store: this.store, clients: this.clients, log, postAll });
    this.prefetcher = new Prefetcher({
      clients: this.clients,
      saveRelease: (page) => this.saveBinding(page),
      filesFor: (page) => this.filesFor(page),
      isStored: (url, entry) => this.store.isStored(versionedUrl(url, entry)),
      fill: (url, entry, page) => this.server.fill(url, entry, page),
      codeLoads: () => this.server.codeLoads(),
      log,
      later: io.later,
    });
  }

  /** Answers a request, or returns undefined to let the browser fetch it untouched. */
  onFetch(request: Request, clientId: string, hold: Hold): Promise<Response> | undefined {
    switch (routeOf(request, this.io.scope)) {
      case "pass":
        return undefined;
      case "status":
        return this.status();
      case "navigate":
        return this.onNavigate(request, hold);
      case "module":
        return this.killed || !this.server.refusesModule(request.url) ? undefined : this.serve(request, clientId, hold);
      case "file":
        return this.killed ? undefined : this.serve(request, clientId, hold);
    }
  }

  onMessage(sender: PageClient, data: unknown): Promise<void> {
    const message = asMessage(data);
    if (!message || this.killed) {
      return Promise.resolve();
    }
    this.clients.sawWindow(sender.id);
    if (message.type === "hold-loads") {
      this.clients.holdLoads(sender.id, true); // until this page's `prefetch`
      return Promise.resolve();
    }
    return this.handle(sender, message);
  }

  private handle(sender: PageClient, message: Exclude<PageToWorker, { type: "hold-loads" }>): Promise<void> {
    switch (message.type) {
      case "bind":
        return this.bind(sender.id, message.files);
      case "claim":
        return this.claim(sender.id);
      case "prefetch":
        this.clients.holdLoads(sender.id, false);
        return this.prefetcher.startup(sender.id);
      case "prefetch-tier":
        return this.prefetcher.tier(sender.id, message.tier);
      case "prefetch-late":
        return this.prefetcher.release(sender.id, "ready", message.tier);
      case "module-compiled":
        return this.moduleCompiled(sender.id, message.url);
      case "mismatches":
        this.server.tellMismatches(sender.id, true);
        return Promise.resolve();
      case "stop":
        this.stop(sender.id, message.why);
        return Promise.resolve();
      case "off":
        return this.pageOff(sender);
    }
  }

  /** The worker keeps no copy of the module; it checks the HTTP cache's once the page is done reading it. */
  private async moduleCompiled(clientId: string, url: string): Promise<void> {
    const entry = (await this.filesFor(clientId))?.get(url);
    if (entry) {
      await this.server.checkModule(url, entry);
    }
  }

  private onNavigate(request: Request, hold: Hold): Promise<Response> | undefined {
    this.list.refresh();
    this.retryBroken();
    hold(this.currentFiles().then((files) => (files ? this.prune(files) : undefined)));
    return this.isolating && needsIsolation(request, this.io.scope) ? this.io.fetch(request).then(isolate) : undefined;
  }

  private async serve(request: Request, clientId: string, hold: Hold): Promise<Response> {
    const url = fileUrlOf(request.url);
    const entry = (await this.filesFor(clientId))?.get(url);
    if (!entry) {
      const response = await this.io.fetch(request);
      return this.isolating && needsIsolation(request, this.io.scope) ? isolate(response) : response;
    }
    if (request.method === "HEAD") {
      return headResponse(url, entry.size);
    }
    const rangeHeader = request.headers.get("Range");
    const read = { url, entry, ask: parseRange(rangeHeader, entry.size), rangeHeader, clientId };
    const response = await this.server.answer(read, hold);
    this.server.report(read, response);
    return response;
  }

  /** The list a client reads: its page's binding, a Worker client's matched page's, else the current list. */
  private async filesFor(clientId: string): Promise<FileMap | undefined> {
    await this.restoreBindings();
    const own = this.clients.filesFor(clientId);
    if (own) {
      return own;
    }
    if (clientId !== "" && (await this.io.isWorkerClient(clientId))) {
      const matched = this.clients.matchWorker(clientId, await this.liveIds());
      if (matched) {
        return matched;
      }
    }
    return this.currentFiles();
  }

  /** The current list's files; undefined once the kill switch is read. */
  private async currentFiles(): Promise<FileMap | undefined> {
    const answer = await this.list.get();
    if (answer.kind === "off") {
      await this.turnOff("the host turned the data cache off (wasm-cache.json is the kill switch)", true);
      return undefined;
    }
    return answer.files;
  }

  private async bind(id: string, files: unknown): Promise<void> {
    const list = this.bindList(files);
    if (!list) {
      return;
    }
    await this.restoreBindings();
    this.retryBroken(); // a page this worker did not see navigate (a claimed hard reload) binds before it reads
    this.clients.bind(id, { list, at: this.io.now() });
    await this.saveBinding(id);
  }

  private async saveBinding(id: string): Promise<void> {
    const saved = this.clients.saved(id);
    if (saved) {
      await this.store.putJson(internalKey(this.io.scope, `bind/${encodeURIComponent(id)}`), saved);
    }
  }

  private bindList(files: unknown): readonly CacheEntry[] | undefined {
    try {
      const parsed = parseCacheList(files);
      return parsed.kind === "files" ? parsed.files : undefined;
    } catch (error) {
      this.log(`SW BIND refused: ${String(error)}`);
      return undefined;
    }
  }

  /** Reads back the bindings a previous worker saved, once. */
  private restoreBindings(): Promise<void> {
    const prefix = internalKey(this.io.scope, "bind/");
    this.bindingsRead ??= (async () => {
      for (const url of await this.store.keys()) {
        const saved = url.startsWith(prefix) ? savedBinding(await this.store.readJson(url)) : undefined;
        if (saved) {
          this.clients.restore(decodeURIComponent(url.slice(prefix.length)), saved);
        }
      }
    })().catch(() => undefined);
    return this.bindingsRead;
  }

  private async lastGoodList(): Promise<readonly CacheEntry[]> {
    try {
      const parsed = parseCacheList(await this.store.readJson(internalKey(this.io.scope, "list")));
      return parsed.kind === "files" ? parsed.files : [];
    } catch {
      return [];
    }
  }

  /** Deletes every stored file that neither the current list nor a live page's list names, and gone pages' bindings. */
  private async prune(files: FileMap): Promise<void> {
    await this.restoreBindings();
    for (const id of this.clients.dropGone(await this.liveIds())) {
      await this.store.delete(internalKey(this.io.scope, `bind/${encodeURIComponent(id)}`));
    }
    const keep = new Set([...files].map(([url, entry]) => versionedUrl(url, entry)));
    for (const list of this.clients.boundLists()) {
      for (const entry of list) {
        keep.add(versionedUrl(new URL(entry.url, this.io.scope).href, entry));
      }
    }
    const victims = pruneVictims(await this.store.keys(), keep, internalKey(this.io.scope, ""));
    for (const url of victims) {
      await this.store.delete(url);
    }
    this.server.loads.forget(new Set(victims.map(fileKeyOf)));
  }

  private async claim(id: string): Promise<void> {
    if (mayClaim(await this.io.windows(), this.io.scope)) {
      await this.io.claim();
      return;
    }
    this.io.postTo(id, { type: "log", text: "SW CLAIM skipped: a ?sw=0 page is open in this scope" });
  }

  private stop(id: string, why: string): void {
    this.clients.stop(id);
    const aborted = this.server.loads.abandon(this.clients.isStopped);
    const names = aborted.map((url) => url.slice(url.lastIndexOf("/") + 1)).join(", ");
    this.log(`SW STOP ${why}: ${String(aborted.length)} loads only this page wanted aborted (${names})`);
  }

  private async pageOff(sender: PageClient): Promise<void> {
    if (!inScopeFolder(sender.url, this.io.scope)) {
      this.log(`SW OFF ignored: ${sender.url} is not in this worker's folder`);
      return;
    }
    await this.turnOff("the page turned the data cache off", false);
  }

  /** The kill switch: deletes this scope's cache and unregisters; requests go to the network from now on. */
  private async turnOff(why: string, tellPages: boolean): Promise<void> {
    if (this.killed) {
      return;
    }
    this.killed = true;
    this.log(`SW OFF ${why}`);
    if (tellPages) {
      await this.postAll({ type: "sw-off" });
    }
    this.server.loads.abandon(() => true);
    await this.io.deleteCache();
    await this.io.unregister();
  }

  private retryBroken(): void {
    const urls = this.server.loads.retryBroken();
    if (urls.length > 0) {
      this.log(`SW RETRY ${String(urls.length)} loads the network broke: ${urls.join(", ")}`);
    }
  }

  private async status(): Promise<Response> {
    const files = this.killed ? undefined : await this.currentFiles();
    return Response.json({
      cache: this.io.cacheName,
      killed: this.killed,
      storageLow: this.server.storageLow,
      files: files?.size ?? 0,
      storage: (await this.io.estimate()) ?? null,
      loads: this.server.loads.states(),
      mismatches: this.server.mismatches.all(),
      log: this.recentLog,
    });
  }

  private async liveIds(): Promise<Set<string>> {
    return new Set((await this.io.windows()).map((page) => page.id));
  }

  private log(text: string): void {
    this.recentLog.push(text);
    this.recentLog.splice(0, this.recentLog.length - RECENT_LOG_LINES);
    void this.postAll({ type: "log", text });
  }

  private async postAll(message: WorkerToPage): Promise<void> {
    for (const page of await this.io.windows()) {
      this.io.postTo(page.id, message);
    }
  }
}
