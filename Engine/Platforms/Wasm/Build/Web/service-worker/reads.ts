// Read policy: what a request is, where a listed file's read is answered from, and the responses the worker builds.
import { HEADERS_ALL, MIME } from "../shared/contract.gen.ts";
import type { LoadState } from "./file-load.ts";
import { MODULE_PATH } from "./manifest.ts";
import type { Bytes } from "./pieces.ts";

export type Route = "pass" | "status" | "navigate" | "module" | "file";

export interface RequestFacts {
  readonly method: string;
  readonly mode: string;
  readonly url: string;
}

/** First matching row wins. */
const ROUTES: readonly (readonly [string, (r: RequestFacts, scope: string) => boolean, Route])[] = [
  ["only reads are served (a crash-report POST goes on untouched)", (r) => !["GET", "HEAD"].includes(r.method), "pass"],
  ["the uewasm serve session stream never ends, so it is not wrapped", (r) => isPath(r.url, "/__ue/session"), "pass"],
  ["the worker's status", (r, scope) => isPath(r.url, `${new URL(scope).pathname}__sw`), "status"],
  ["a page load", (r) => r.mode === "navigate", "navigate"],
  // The worker keeps no copy of the module, and Chrome may stop a just-installed worker mid-download, cutting it off.
  [
    "the module goes to the browser's network and HTTP cache directly",
    (r) => MODULE_PATH.test(new URL(r.url).pathname),
    "module",
  ],
  ["anything else may be a listed file", () => true, "file"],
];

const isPath = (url: string, path: string): boolean => new URL(url).pathname === path;

export function routeOf(request: RequestFacts, scope: string): Route {
  return ROUTES.find(([, matches]) => matches(request, scope))?.[2] ?? "pass";
}

export type RangeAsk =
  | { readonly kind: "whole" }
  /** Bytes [start, end). */
  | { readonly kind: "range"; readonly start: number; readonly end: number }
  | { readonly kind: "unsatisfiable" };

const RANGE_HEADER = /^bytes=(?:(\d+)-(\d*)|-(\d+))$/;

/** Parses a Range header against the file's size. A header this cannot parse asks for the whole file, as HTTP says. */
export function parseRange(header: string | null, size: number): RangeAsk {
  const match = RANGE_HEADER.exec(header?.trim() ?? "");
  if (!match) {
    return { kind: "whole" };
  }
  const [, first, last, suffix] = match;
  const start = first === undefined ? Math.max(0, size - Number(suffix)) : Number(first);
  const end = first === undefined || last === "" ? size : Math.min(size, Number(last) + 1);
  return start < end ? { kind: "range", start, end } : { kind: "unsatisfiable" };
}

/** A file this small is read whole by the fetch backend's first read; its one compressed load costs fewer bytes. */
export const RANGE_WAIT_BYTES = 4 * 1024 * 1024;
/** A range whose bytes arrive within this time waits for the load instead of going to the network. */
export const RANGE_WAIT_SECONDS = 0.5;
/** A load that has brought no byte for this long sends its waiting reads, and later ones, to the network. */
export const RANGE_WAIT_STALL_MS = 1000;

export interface ArrivalFacts {
  readonly size: number;
  readonly end: number;
  readonly availableEnd: number;
  readonly bytesPerSecond: number;
  readonly msSinceLastByte: number;
}

export type ArrivalPlan = "now" | "wait" | "network";

/** For a range of a file still downloading. First matching row wins. */
const ARRIVAL_RULES: readonly (readonly [string, (f: ArrivalFacts) => boolean, ArrivalPlan])[] = [
  ["its bytes are in", (f) => f.availableEnd >= f.end, "now"],
  ["the load has stalled", (f) => f.msSinceLastByte >= RANGE_WAIT_STALL_MS, "network"],
  ["a small file is cheaper to wait for", (f) => f.size <= RANGE_WAIT_BYTES, "wait"],
  [
    "its bytes arrive soon at the load's rate",
    (f) => f.bytesPerSecond > 0 && (f.end - f.availableEnd) / f.bytesPerSecond < RANGE_WAIT_SECONDS,
    "wait",
  ],
  ["the network answers sooner", () => true, "network"],
];

export function arrivalPlan(facts: ArrivalFacts): ArrivalPlan {
  return ARRIVAL_RULES.find(([, matches]) => matches(facts))?.[2] ?? "network";
}

export interface SourceFacts {
  /** Game code that differed from the list twice. */
  readonly refused: boolean;
  /** The state of a load this read can join, if any. */
  readonly load: LoadState | undefined;
  /** Over the size the worker stores. */
  readonly tooLarge: boolean;
  readonly pageStopped: boolean;
  /** A range of a late file before this page released its late files: the whole file loads later. */
  readonly lateRange: boolean;
  /** A range from a page that holds its prefetch (`hold-loads`): the whole file loads once the page says so. */
  readonly heldRange: boolean;
}

export type Source = "refuse" | "load" | "network" | "new-load";

/** Where a listed file's read is answered from. First matching row wins. */
const SOURCE_RULES: readonly (readonly [string, (f: SourceFacts) => boolean, Source])[] = [
  ["code that differs is never handed to a page", (f) => f.refused, "refuse"],
  ["a stored or arriving copy answers", (f) => ["checking", "downloading", "stored"].includes(f.load ?? ""), "load"],
  ["a load that ended without a stored copy", (f) => f.load !== undefined, "network"],
  ["the worker does not store files this large", (f) => f.tooLarge, "network"],
  ["a stopped page starts no load", (f) => f.pageStopped, "network"],
  ["a late file's early range", (f) => f.lateRange, "network"],
  ["a range while the page holds its prefetch", (f) => f.heldRange, "network"],
  ["otherwise its one whole-file load starts", () => true, "new-load"],
];

export function readSource(facts: SourceFacts): Source {
  return SOURCE_RULES.find(([, matches]) => matches(facts))?.[2] ?? "network";
}

export function contentType(url: string): string {
  const extension = /\.[^./]+$/.exec(new URL(url).pathname)?.[0] ?? "";
  return (MIME as Record<string, string | undefined>)[extension] ?? "application/octet-stream";
}

/** Headers on every answer the worker makes itself. X-UE-Cache tells the worker's own answers from the host's. */
export function workerHeaders(url: string, extra: Record<string, string>): Headers {
  return new Headers({
    ...HEADERS_ALL,
    "Content-Type": contentType(url),
    "Accept-Ranges": "bytes",
    "X-UE-Cache": "1",
    ...extra,
  });
}

/** HEAD is answered from the list, so a host's precompressed copy never reports its compressed length. */
export function headResponse(url: string, size: number): Response {
  return new Response(null, { headers: workerHeaders(url, { "Content-Length": String(size) }) });
}

export function wholeResponse(url: string, size: number, body: ReadableStream<Bytes>): Response {
  return new Response(body, { headers: workerHeaders(url, { "Content-Length": String(size) }) });
}

export function rangeResponse(url: string, size: number, start: number, bytes: Bytes): Response {
  const range = `bytes ${String(start)}-${String(start + bytes.byteLength - 1)}/${String(size)}`;
  const headers = workerHeaders(url, { "Content-Range": range, "Content-Length": String(bytes.byteLength) });
  return new Response(bytes, { status: 206, headers });
}

export function unsatisfiableResponse(url: string, size: number): Response {
  return new Response(null, {
    status: 416,
    headers: workerHeaders(url, { "Content-Range": `bytes */${String(size)}` }),
  });
}

/** Every read of game code that still differed after its second fetch; the page names the file from the header. */
export function refusalResponse(url: string, report: unknown): Response {
  const text = JSON.stringify(report);
  const headers = workerHeaders(url, { "Content-Type": "text/plain; charset=utf-8", "X-UE-Mismatch": text });
  return new Response(`This file differs from wasm-cache.json: ${text}`, { status: 502, headers });
}
