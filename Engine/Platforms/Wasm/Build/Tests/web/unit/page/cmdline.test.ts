import { test } from "node:test";
import assert from "node:assert/strict";
import {
  buildCommandLine,
  extraArgs,
  isMap,
  languageArgs,
  linkArgs,
  profileArgs,
  splitArgs,
  stagedArgs,
  type CommandLineSources,
} from "../../../../Web/page/cmdline.ts";
import { describeDevice } from "../../../../Web/page/device.ts";
import { UA } from "./fixtures.ts";

test("arguments split as a shell splits them", () => {
  assert.deepEqual(splitArgs(' /Game/Map  -ExecCmds="stat fps, stat unit" -x'), [
    "/Game/Map",
    "-ExecCmds=stat fps, stat unit",
    "-x",
  ]);
  assert.deepEqual(splitArgs('""'), [""]);
});

const LINK: [string, string[], string, string[], number][] = [
  [
    "safe keeps the map and the page switches",
    ["/Game/Maps/Arena", "-culture=fr-CA", "-WebQualityPreset=3", "-WebScreenPercentage=85"],
    "safe",
    ["/Game/Maps/Arena", "-culture=fr-CA", "-WebQualityPreset=3", "-WebScreenPercentage=85"],
    0,
  ],
  ["safe drops -ExecCmds and -ini:", ["-ExecCmds=quit", "-ini:Engine:[X]:Y=1"], "safe", [], 2],
  ["off lets nothing through", ["/Game/Maps/Arena"], "off", [], 1],
  ["all lets everything through", ["-ExecCmds=quit"], "all", ["-ExecCmds=quit"], 0],
];
for (const [name, args, mode, kept, dropped] of LINK) {
  test(`?args=: ${name}`, () => {
    assert.deepEqual(linkArgs(args, mode), { kept, dropped });
  });
}

const sources = (change: Partial<CommandLineSources>): CommandLineSources => ({
  link: [],
  staged: [],
  extra: [],
  page: [],
  picked: [],
  canvas: { width: 1280, height: 720 },
  tail: [],
  fellBack: false,
  ...change,
});

test("the staged map comes first, and a link's map replaces it", () => {
  assert.equal(buildCommandLine(sources({ staged: ["/Game/Staged", "-a"] })).args[0], "/Game/Staged");
  const args = buildCommandLine(sources({ link: ["/Game/Link"], staged: ["/Game/Staged", "-a"] })).args;
  assert.deepEqual(args.slice(0, 2), ["/Game/Link", "-a"]);
});

test("sources keep their order, then the picked switches, the resolution and the tail", () => {
  const args = buildCommandLine(
    sources({ link: ["-l"], staged: ["-s"], extra: ["-e"], page: ["-p"], picked: ["-WebGPUNoSM5"], tail: ["-t"] }),
  ).args;
  assert.deepEqual(args, [
    "-l",
    "-s",
    "-e",
    "-p",
    "-WebGPUNoSM5",
    "-resx=1280",
    "-resy=720",
    "-windowed",
    "-ForceRes",
    "-t",
  ]);
});

test("a project's own worker count replaces the page's cap", () => {
  const args = buildCommandLine(
    sources({ page: ["-webworkerthreads=6"], picked: ["-WebWorkerThreads=2", "-WebGPUNoSM5"] }),
  ).args;
  assert.deepEqual(
    args.filter((a) => /workerthreads/i.test(a)),
    ["-webworkerthreads=6"],
  );
});

test("after a fallback, outside tier switches are dropped and noted", () => {
  const line = buildCommandLine(sources({ link: ["-WebGPUSM5"], page: ["-NoLogThread"], fellBack: true }));
  assert.ok(!line.args.includes("-WebGPUSM5"));
  assert.match(line.notes[0] ?? "", /^PAGE ARGS dropped -WebGPUSM5 \(the link's \?args=\)/);
});

test("a '/' tier switch is not a map", () => {
  assert.equal(isMap("/WebGPUSM5"), false);
  assert.equal(isMap("/Game/Map"), true);
});

test("the browser language goes as -WebBrowserLang unless a -culture is given", () => {
  assert.deepEqual(languageArgs("fr-CA", []), ["-WebBrowserLang=fr-CA"]);
  assert.deepEqual(languageArgs("fr-CA", ["-culture=de"]), []);
  assert.deepEqual(languageArgs("x;y", []), []);
});

const CHROMEOS =
  "Mozilla/5.0 (X11; CrOS x86_64 14541.0.0) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/140.0.0.0 Safari/537.36";
const PROFILE_ROWS: readonly (readonly [string, string, number, string])[] = [
  ["iPhone", UA.iphone, 5, "Wasm_IOS"],
  ["iPad asking for the desktop site", UA.safariMac, 5, "Wasm_IOS"],
  ["Android phone", UA.pixel, 5, "Wasm_Android"],
  ["Android tablet", UA.androidTablet, 5, "Wasm_Android"],
  ["Windows", UA.chromeWin, 0, "Wasm_Windows"],
  ["Mac", UA.safariMac, 0, "Wasm_Mac"],
  ["Linux", UA.firefoxLinux, 0, "Wasm_Linux"],
  ["ChromeOS", CHROMEOS, 0, "Wasm_Linux"],
  ["an unknown desktop", "Mozilla/5.0 (Unknown) Gecko/20100101 Firefox/141.0", 0, "Wasm_Desktop"],
  ["an unknown mobile", "Mozilla/5.0 (Unknown; Mobile) Gecko/20100101 Firefox/141.0", 5, "Wasm_Mobile"],
];
for (const [name, userAgent, maxTouchPoints, profile] of PROFILE_ROWS)
  test(`${name} gets the ${profile} device profile`, () => {
    assert.deepEqual(profileArgs(describeDevice({ userAgent, maxTouchPoints }), []), [`-WebBrowserProfile=${profile}`]);
  });

test("a -dp or -DeviceProfile given anywhere keeps the page's device profile out", () => {
  const device = describeDevice({ userAgent: UA.chromeWin, maxTouchPoints: 0 });
  assert.deepEqual(profileArgs(device, ["-dp=Wasm_Mobile"]), []);
  assert.deepEqual(profileArgs(device, ["-DeviceProfile=Wasm"]), []);
  assert.deepEqual(profileArgs(device, ["-WebBrowserLang=en"]), ["-WebBrowserProfile=Wasm_Windows"]);
});

test("the device profile switch is not one the engine would take as -dp or -DeviceProfile", () => {
  const [arg = ""] = profileArgs(describeDevice({ userAgent: UA.chromeWin, maxTouchPoints: 0 }), []);
  assert.ok(arg && !/deviceprofile=|dp=/i.test(arg), arg);
});

test("a string window.ueExtraArgs is one argument", () => {
  assert.deepEqual(extraArgs("-a -b"), ["-a -b"]);
  assert.deepEqual(extraArgs(["-a", 3, "-b"]), ["-a", "-b"]);
});

test("the staged -project= stays only for UnrealGame", () => {
  assert.deepEqual(stagedArgs("/Game/M -project=X.uproject", "Lyra"), ["/Game/M"]);
  assert.deepEqual(stagedArgs("-project=X.uproject", "UnrealGame"), ["-project=X.uproject"]);
});
