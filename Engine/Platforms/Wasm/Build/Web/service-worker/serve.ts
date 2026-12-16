// Answers reads of listed files: from a FileLoad, the network or the HTTP cache (the module), and reports what went wrong.
import { PIECE_BYTES, type CacheEntry } from "../shared/manifest.ts";
import type { WorkerToPage } from "../shared/messages.ts";
import type { Clients } from "./clients.ts";
import type { FileLoad } from "./file-load.ts";
import type { Io } from "./io.ts";
import { Loads } from "./loads.ts";
import { isCode, versionedUrl } from "./manifest.ts";
import { answerFacts, judgeAnswer, mismatchMessage, Mismatches, Told } from "./problems.ts";
import {
  arrivalPlan,
  RANGE_WAIT_STALL_MS,
  rangeResponse,
  readSource,
  refusalResponse,
  unsatisfiableResponse,
  wholeResponse,
  type RangeAsk,
  type Source,
} from "./reads.ts";
import { fits, MAX_STORED_FILE_BYTES, type Store } from "./store.ts";

export interface Read {
  readonly url: string;
  readonly entry: CacheEntry;
  readonly ask: RangeAsk;
  readonly rangeHeader: string | null;
  readonly clientId: string;
}

export interface ServeDeps {
  readonly io: Io;
  readonly store: Store;
  readonly clients: Clients;
  readonly log: (text: string) => void;
  readonly postAll: (message: WorkerToPage) => void;
}

/** Holds the worker alive until a promise settles: a browser stops a worker no event holds, breaking its loads. */
export type Hold = (work: Promise<unknown>) => void;

const nameOf = (url: string): string => url.slice(url.lastIndexOf("/") + 1);

export class FileServer {
  readonly loads: Loads;
  readonly mismatches = new Mismatches();
  private readonly told = new Told();
  storageLow = false;

  private readonly deps: ServeDeps;

  constructor(deps: ServeDeps) {
    this.deps = deps;
    this.loads = new Loads({
      store: deps.store,
      fetch: (url, init) => deps.io.fetch(url, init),
      digest: deps.io.digest,
      now: deps.io.now,
      progress: (url, loaded, cached) => {
        deps.postAll({ type: "progress", url, loaded, cached });
      },
      log: deps.log,
    });
  }

  async answer(read: Read, hold: Hold): Promise<Response> {
    const key = versionedUrl(read.url, read.entry);
    const id = Mismatches.id(key, read.entry);
    this.tellMismatches(this.deps.clients.pageOf(read.clientId), false);
    const load = this.loads.find(key);
    const source = this.sourceOf(read, id, load);
    switch (source) {
      case "refuse":
        return refusalResponse(read.url, this.mismatches.get(id));
      case "network":
        return this.network(read);
      case "load":
      case "new-load":
        return this.viaLoad(read, load, hold);
    }
  }

  private sourceOf(read: Read, id: string, load: FileLoad | undefined): Source {
    const page = this.deps.clients.pageOf(read.clientId);
    const tooLarge = read.entry.size > MAX_STORED_FILE_BYTES;
    if (tooLarge && this.told.first("log", `uncached ${id}`)) {
      this.deps.log(
        `SW UNCACHED ${nameOf(read.url)} ${String(read.entry.size)} bytes: read from the network as ranges`,
      );
    }
    return readSource({
      refused: this.mismatches.refuses(id),
      load: load?.state,
      tooLarge,
      pageStopped: this.deps.clients.isStopped(page),
      lateRange: read.entry.late === true && read.ask.kind === "range" && !this.deps.clients.release(page).released,
      heldRange: read.ask.kind === "range" && this.deps.clients.loadsHeld(page),
    });
  }

  /** A prefetch: loads the file if there is room (silently skipped if not) and resolves once the load is over. */
  async fill(url: string, entry: CacheEntry, page: string): Promise<void> {
    const key = versionedUrl(url, entry);
    if (this.deps.clients.isStopped(page) || entry.size > MAX_STORED_FILE_BYTES) {
      return;
    }
    if (!this.loads.find(key) && !(await this.roomFor(key, entry, false))) {
      this.deps.log(`SW PREFETCH ${nameOf(url)} skipped: no room now (it loads when read)`);
      return;
    }
    await this.start(url, entry, page).settled;
  }

  /** Loads of the game's code still running. */
  codeLoads(): Promise<unknown>[] {
    const scripts = this.loads.running().filter((load) => isCode(load.url, load.entry));
    return scripts.map((load) => load.settled);
  }

  /** Checks a network answer for a listed file and tells the reading page about a missing or short file, once. */
  report(read: Read, response: Response): void {
    const rangeStart = read.ask.kind === "range" ? read.ask.start : undefined;
    const verdict = judgeAnswer(answerFacts(response, read.entry, rangeStart));
    if (verdict.kind === "fine") {
      return;
    }
    const what = `${read.entry.url} HTTP ${String(response.status)}`;
    if (verdict.kind === "log") {
      this.deps.log(`SW RANGE_PAST_END ${what} ${read.rangeHeader ?? ""}: ${verdict.why} (not reported)`);
      return;
    }
    const bytes = `${String(verdict.got)} of ${String(read.entry.size)} bytes`;
    if (this.told.first("log", `${what} ${bytes}`)) {
      this.deps.log(`SW FILE_PROBLEM ${what}: ${verdict.why}, ${bytes}`);
    }
    const page = this.deps.clients.pageOf(read.clientId);
    if (this.told.first(page, `${what} ${bytes}`)) {
      this.deps.io.postTo(page, {
        type: "file-problem",
        url: read.entry.url,
        status: response.status,
        expected: read.entry.size,
        got: verdict.got,
      });
    }
  }

  /** Every mismatch this page has not heard of; `again` resends them all (the page's `mismatches` message). */
  tellMismatches(page: string, again: boolean): void {
    for (const message of this.mismatches.untold(page, again)) {
      this.deps.io.postTo(page, message);
    }
  }

  private async viaLoad(read: Read, joined: FileLoad | undefined, hold: Hold): Promise<Response> {
    const key = versionedUrl(read.url, read.entry);
    if (!joined && !(await this.roomFor(key, read.entry, true))) {
      return this.network(read);
    }
    const load = joined ?? this.start(read.url, read.entry, this.deps.clients.wanterOf(read.clientId));
    load.want(this.deps.clients.wanterOf(read.clientId));
    hold(load.settled);
    await load.untilChecked();
    if (load.state !== "downloading" && load.state !== "stored") {
      return this.answerAfter(read); // it failed before its first byte: the host's own answer says why
    }
    if (read.ask.kind === "unsatisfiable") {
      return unsatisfiableResponse(read.url, read.entry.size);
    }
    if (read.ask.kind === "whole") {
      return wholeResponse(read.url, read.entry.size, load.stream());
    }
    return this.range(read, load, read.ask);
  }

  private async range(read: Read, load: FileLoad, ask: { start: number; end: number }): Promise<Response> {
    const plan = arrivalPlan({
      size: read.entry.size,
      end: ask.end,
      availableEnd: load.availableEnd(),
      bytesPerSecond: load.bytesPerSecond(),
      msSinceLastByte: load.msSinceLastByte(),
    });
    if (plan === "network") {
      this.deps.log(`SW RANGE_NET ${nameOf(read.url)} ${read.rangeHeader ?? ""}`);
      return this.network(read);
    }
    const waited = await load.waitFor(ask.end, RANGE_WAIT_STALL_MS);
    if (waited !== "ready") {
      this.deps.log(`SW RANGE_${waited.toUpperCase()} ${nameOf(read.url)} ${read.rangeHeader ?? ""}: from the network`);
      return this.answerAfter(read);
    }
    try {
      return rangeResponse(read.url, read.entry.size, ask.start, await load.read(ask.start, ask.end));
    } catch (error) {
      this.unreadable(load, error);
      return this.network(read);
    }
  }

  /** A load that ended while a read waited: the read goes where a new read would (refused code, or the network). */
  private answerAfter(read: Read): Promise<Response> {
    const id = Mismatches.id(versionedUrl(read.url, read.entry), read.entry);
    return this.mismatches.refuses(id)
      ? Promise.resolve(refusalResponse(read.url, this.mismatches.get(id)))
      : this.network(read);
  }

  private unreadable(load: FileLoad, error: unknown): void {
    this.deps.log(`SW READ_FAILED ${load.url}: ${String(error)} (from the network from now on)`);
    if (load.state === "stored") {
      load.unreadable();
      void this.deps.store.deleteFile(load.key, load.entry);
    }
  }

  private network(read: Read): Promise<Response> {
    const init: RequestInit = read.rangeHeader === null ? {} : { headers: { Range: read.rangeHeader } };
    return this.deps.io.fetch(versionedUrl(read.url, read.entry), init);
  }

  /** A module the worker found differing from the list: its reads are refused instead of passed to the network. */
  refusesModule(url: string): boolean {
    return this.mismatches.refusesKey(url);
  }

  /**
   * Checks the HTTP cache's copy of the module once the page compiled it. Reading a clone while the page streams the
   * same response makes Chrome abort the page's copy, so the check waits for the compile.
   */
  async checkModule(url: string, entry: CacheEntry): Promise<void> {
    const key = versionedUrl(url, entry);
    const cached = await this.deps.io.fetch(key, { cache: "only-if-cached", mode: "same-origin" });
    // A visit whose download was aborted retried past the cache, so the cache may lack the module: reload refills it.
    const got = await this.versionOf(cached.ok ? cached : await this.deps.io.fetch(key, { cache: "reload" }));
    if (got.size === entry.size && got.sha256 === entry.sha256) {
      return;
    }
    const id = Mismatches.id(key, entry);
    this.mismatch(id, mismatchMessage(entry, true, got));
    // The page compiled these bytes already, so it is told; a second fetch past the HTTP cache repairs a stale copy there.
    const again = await this.versionOf(await this.deps.io.fetch(key, { cache: "reload" }));
    if (again.size === entry.size && again.sha256 === entry.sha256) {
      this.mismatches.clear(id);
      this.deps.log(`SW MISMATCH ${nameOf(url)}: the HTTP cache held a stale copy; the next load gets the listed one`);
    }
  }

  private async versionOf(response: Response): Promise<{ size: number; sha256: string }> {
    const bytes = new Uint8Array(await response.arrayBuffer());
    return { size: bytes.byteLength, sha256: await this.deps.io.digest(bytes) };
  }

  private mismatch(id: string, message: ReturnType<typeof mismatchMessage>): void {
    if (!this.mismatches.add(id, message)) {
      return;
    }
    const { expected, got } = message;
    this.deps.log(
      `SW MISMATCH ${message.kind} ${message.url}: listed ${String(expected.size)} bytes ${expected.sha256}, ` +
        `got ${String(got.size)} bytes ${got.sha256}`,
    );
    void this.deps.io.windows().then((pages) => {
      for (const page of pages) {
        this.tellMismatches(page.id, false);
      }
    });
  }

  private start(url: string, entry: CacheEntry, wanter: string): FileLoad {
    const key = versionedUrl(url, entry);
    const isNew = !this.loads.find(key);
    const load = this.loads.start({ url, key, entry, code: isCode(url, entry) }, wanter);
    if (isNew) {
      void load.settled.then(() => {
        this.ended(load);
      });
    }
    return load;
  }

  private ended(load: FileLoad): void {
    if (load.state === "mismatched" && load.got) {
      this.mismatch(
        Mismatches.id(load.key, load.entry),
        mismatchMessage(load.entry, isCode(load.url, load.entry), load.got),
      );
    }
    if (load.state === "failed") {
      const why = load.broken ? "the network broke (tried again on the next page load)" : `HTTP ${String(load.status)}`;
      this.deps.log(`SW ERROR ${load.url}: ${why}`);
    }
  }

  /**
   * Whether a load of this file may start: a stored file or the pieces a cut-off load kept need no room again. `mark`: a
   * read's own check marks the storage low and tells the pages; a prefetch only asks.
   */
  private async roomFor(key: string, entry: CacheEntry, mark: boolean): Promise<boolean> {
    if (await this.deps.store.isStored(key)) {
      return true;
    }
    if (this.storageLow) {
      return false;
    }
    const kept = await this.deps.store.keptPieces(key, entry);
    const estimate = await this.deps.io.estimate();
    if (fits(estimate, entry.size - kept * PIECE_BYTES)) {
      return true;
    }
    if (mark && estimate?.usage !== undefined && estimate.quota !== undefined) {
      this.storageLow = true;
      this.deps.log(
        `SW STORAGE_LOW usage ${String(estimate.usage)} of quota ${String(estimate.quota)}: from the network`,
      );
      this.deps.postAll({ type: "storage-low", usage: estimate.usage, quota: estimate.quota });
    }
    return false;
  }
}
