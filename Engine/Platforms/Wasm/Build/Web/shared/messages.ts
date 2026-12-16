// Messages between the page and the service worker. Both sides import these types; nothing else crosses.
import type { CacheEntry, Tier } from "./manifest.ts";

export type PageToWorker =
  /** Ties this tab to one build's file list; the worker serves only files on it. */
  | { readonly type: "bind"; readonly files: readonly CacheEntry[] }
  /** Take control of this tab now instead of on the next load. */
  | { readonly type: "claim" }
  /**
   * This page holds its `prefetch` for now (it has more urgent files of its own on the link): until that `prefetch`
   * arrives, a ranged read of a file with no load yet goes to the network and starts no whole-file load.
   */
  | { readonly type: "hold-loads" }
  /** Start downloading the files every tier needs. Ends a `hold-loads`. */
  | { readonly type: "prefetch" }
  /** Start downloading the files of the tier the page picked; a second one means the renderer fell back. */
  | { readonly type: "prefetch-tier"; readonly tier: Tier }
  /** The game is ready: start the late files. */
  | { readonly type: "prefetch-late"; readonly tier?: Tier }
  /** The module is compiled; the worker now checks the HTTP cache's copy against the list. */
  | { readonly type: "module-compiled"; readonly url: string }
  /** Resend every mismatch seen so far (the page may have missed them while loading). */
  | { readonly type: "mismatches" }
  /** The page stopped; abort downloads only this tab wanted. */
  | { readonly type: "stop"; readonly why: string }
  /** Kill switch from the page: delete this scope's cache and unregister. */
  | { readonly type: "off" };

export interface FileVersion {
  readonly size: number;
  readonly sha256: string;
}

export type WorkerToPage =
  | { readonly type: "progress"; readonly url: string; readonly loaded: number; readonly cached: boolean }
  /** A console line; the page prints `text` as is. */
  | { readonly type: "log"; readonly text: string }
  /** The host served bytes that don't match the list. `code` mismatches stop the page; `data` ones are reported. */
  | {
      readonly type: "mismatch";
      readonly kind: "code" | "data";
      readonly url: string;
      readonly expected: FileVersion;
      readonly got: FileVersion;
    }
  /** The host answered a listed file with an error status or short. `got` is -1 when no body counted. */
  | {
      readonly type: "file-problem";
      readonly url: string;
      readonly status: number;
      readonly expected: number;
      readonly got: number;
    }
  | { readonly type: "storage-low"; readonly usage: number; readonly quota: number }
  /** The worker turned itself off (kill switch); the page reloads once without it. */
  | { readonly type: "sw-off" };

export type PageToWorkerType = PageToWorker["type"];
export type WorkerToPageType = WorkerToPage["type"];
