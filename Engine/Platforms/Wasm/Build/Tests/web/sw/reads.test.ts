import { test } from "node:test";
import assert from "node:assert/strict";
import {
  arrivalPlan,
  contentType,
  headResponse,
  parseRange,
  RANGE_WAIT_BYTES,
  RANGE_WAIT_STALL_MS,
  readSource,
  routeOf,
  type ArrivalFacts,
  type SourceFacts,
} from "../../../Web/service-worker/reads.ts";
import { SCOPE } from "./fakes.ts";

const ROUTES: [
  string,
  { method: string; mode: string; url: string },
  string,
][] = [
  [
    "a crash-report POST goes on untouched",
    { method: "POST", mode: "cors", url: `${SCOPE}crash` },
    "pass",
  ],
  [
    "the serve session stream",
    { method: "GET", mode: "cors", url: "https://game.test/__ue/session?id=1" },
    "pass",
  ],
  [
    "the status endpoint",
    { method: "GET", mode: "cors", url: `${SCOPE}__sw` },
    "status",
  ],
  [
    "another folder's status path is a file",
    { method: "GET", mode: "cors", url: `${SCOPE}x/__sw` },
    "file",
  ],
  ["a page load", { method: "GET", mode: "navigate", url: SCOPE }, "navigate"],
  [
    "the module goes to the network directly",
    { method: "GET", mode: "cors", url: `${SCOPE}G/Binaries/Wasm/G.wasm?v=1` },
    "module",
  ],
  [
    "a HEAD may be a listed file",
    { method: "HEAD", mode: "cors", url: `${SCOPE}a.pak` },
    "file",
  ],
];

for (const [name, request, route] of ROUTES) {
  test(`route: ${name}`, () => {
    assert.equal(routeOf(request, SCOPE), route);
  });
}

const RANGES: [string | null, number, ReturnType<typeof parseRange>][] = [
  [null, 10, { kind: "whole" }],
  ["bytes=0-3", 10, { kind: "range", start: 0, end: 4 }],
  ["bytes=4-", 10, { kind: "range", start: 4, end: 10 }],
  ["bytes=8-100", 10, { kind: "range", start: 8, end: 10 }],
  ["bytes=-3", 10, { kind: "range", start: 7, end: 10 }],
  ["bytes=-30", 10, { kind: "range", start: 0, end: 10 }],
  ["bytes=10-", 10, { kind: "unsatisfiable" }],
  ["bytes=-0", 10, { kind: "unsatisfiable" }],
  ["bytes=0-1,4-5", 10, { kind: "whole" }],
  ["items=0-1", 10, { kind: "whole" }],
];

for (const [header, size, ask] of RANGES) {
  test(`Range ${String(header)} of ${String(size)} bytes`, () => {
    assert.deepEqual(parseRange(header, size), ask);
  });
}

const BIG = 64 * 1024 * 1024;
const arriving: ArrivalFacts = {
  size: BIG,
  end: 1024,
  availableEnd: 0,
  bytesPerSecond: 0,
  msSinceLastByte: 0,
};

const ARRIVALS: [string, Partial<ArrivalFacts>, string][] = [
  ["bytes already in are answered now", { availableEnd: 2048 }, "now"],
  [
    "a small file waits for its one load",
    { size: RANGE_WAIT_BYTES, end: RANGE_WAIT_BYTES },
    "wait",
  ],
  [
    "a stalled load sends even a small file's read to the network",
    { size: 1024, msSinceLastByte: RANGE_WAIT_STALL_MS },
    "network",
  ],
  ["an unknown rate on a large file goes to the network", {}, "network"],
  [
    "a read the load reaches soon waits",
    { bytesPerSecond: 10_000_000, end: 1_000_000 },
    "wait",
  ],
  [
    "a read far ahead goes to the network",
    { bytesPerSecond: 10_000_000, end: 40_000_000 },
    "network",
  ],
];

for (const [name, facts, plan] of ARRIVALS) {
  test(`arrival: ${name}`, () => {
    assert.equal(arrivalPlan({ ...arriving, ...facts }), plan);
  });
}

const fresh: SourceFacts = {
  refused: false,
  load: undefined,
  tooLarge: false,
  pageStopped: false,
  lateRange: false,
  heldRange: false,
};

const SOURCES: [string, Partial<SourceFacts>, string][] = [
  [
    "code that differed twice is refused",
    { refused: true, load: "stored" },
    "refuse",
  ],
  ["a stored copy answers", { load: "stored" }, "load"],
  [
    "an arriving copy answers, even for a stopped page",
    { load: "downloading", pageStopped: true },
    "load",
  ],
  [
    "a data mismatch is read from the network",
    { load: "mismatched" },
    "network",
  ],
  ["a failed load is read from the network", { load: "failed" }, "network"],
  [
    "a file over the store limit is network ranges",
    { tooLarge: true },
    "network",
  ],
  ["a stopped page starts no load", { pageStopped: true }, "network"],
  ["a late file's range before the release", { lateRange: true }, "network"],
  ["a range while the page holds its prefetch", { heldRange: true }, "network"],
  ["a held page's range still joins a load that is running", { heldRange: true, load: "downloading" }, "load"],
  ["anything else starts its whole-file load", {}, "new-load"],
];

for (const [name, facts, source] of SOURCES) {
  test(`source: ${name}`, () => {
    assert.equal(readSource({ ...fresh, ...facts }), source);
  });
}

test("content types come from the contract's MIME table", () => {
  assert.equal(contentType(`${SCOPE}Game.wasm`), "application/wasm");
  assert.equal(contentType(`${SCOPE}a.ucas`), "application/octet-stream");
});

test("HEAD reports the listed size and the isolation headers", () => {
  const response = headResponse(`${SCOPE}a.pak`, 1234);
  assert.equal(response.headers.get("Content-Length"), "1234");
  assert.equal(
    response.headers.get("Cross-Origin-Embedder-Policy"),
    "require-corp",
  );
  assert.equal(response.headers.get("X-UE-Cache"), "1");
});
