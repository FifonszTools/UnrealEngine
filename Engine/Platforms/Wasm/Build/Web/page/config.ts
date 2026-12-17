// The page's settings (the <meta> tags UAT fills from Project Settings) and query parameters, read once into one object.
import { PAGE_SETTINGS, MANIFESTS } from "../shared/contract.gen.ts";
import type { Tier } from "../shared/manifest.ts";

export type SettingName = keyof typeof PAGE_SETTINGS;
export type Settings = Readonly<Record<SettingName, string>>;

/** Allowed values for settings whose contract entry lists none; the rest are free text or numbers. */
const MORE_CHOICES: Partial<Record<SettingName, readonly string[]>> = {
  "ue-start": ["auto", "click"],
  "ue-mobile": ["warn", "block", "allow"],
  "ue-persist": ["load", "ready", "never"],
};

/** Settings that must read as a number of at least 0. */
const NUMBERS: readonly SettingName[] = [
  "ue-max-dpr",
  "ue-max-canvas-dpr",
  "ue-min-cpus",
  "ue-min-memory-gb",
  "ue-pool-ios",
  "ue-pool-android",
  "ue-pool-desktop",
  "ue-stage-chunk-kb",
];

export interface Params {
  readonly args: string;
  /** False only for ?sw=0. */
  readonly serviceWorker: boolean;
  readonly tier: Tier | null;
  readonly threads: "1" | "0" | null;
  readonly sound: "1" | "0" | null;
  readonly harness: boolean;
  readonly session: boolean;
}

export interface PageConfig {
  readonly settings: Settings;
  readonly params: Params;
  readonly project: string;
  readonly game: string;
  readonly title: string;
  /** One line per refused value, for the log. */
  readonly refused: readonly string[];
}

export interface ConfigSources {
  /** The content of <meta name=...>, or null when the tag is missing. */
  readonly meta: (name: string) => string | null;
  readonly search: string;
  readonly title: string;
}

/** A value UAT did not fill in still holds its %PLACEHOLDER%. */
const unfilled = (value: string): boolean => value.includes("%");

export function readConfig(sources: ConfigSources): PageConfig {
  const refused: string[] = [];
  const settings = {} as Record<SettingName, string>;
  for (const name of Object.keys(PAGE_SETTINGS) as SettingName[]) {
    const raw = sources.meta(name);
    const value = raw === null || unfilled(raw) ? PAGE_SETTINGS[name].default : raw.trim();
    const why = refusal(name, value);
    if (why) refused.push(`${name}=${value} refused (${why}), using ${PAGE_SETTINGS[name].default}`);
    settings[name] = why ? PAGE_SETTINGS[name].default : value;
  }
  const filled = (name: string): string => {
    const value = sources.meta(name) ?? "";
    return unfilled(value) ? "" : value.trim();
  };
  return {
    settings,
    params: readParams(new URLSearchParams(sources.search)),
    project: filled("ue-project"),
    game: filled("ue-game") || filled("ue-project"),
    title: unfilled(sources.title) ? "" : sources.title,
    refused,
  };
}

function refusal(name: SettingName, value: string): string {
  const entry = PAGE_SETTINGS[name];
  const choices: readonly string[] | undefined = "values" in entry ? entry.values : MORE_CHOICES[name];
  if (choices && !choices.includes(value)) return "not one of " + choices.join(", ");
  if (NUMBERS.includes(name) && !(Number(value) >= 0)) return "not a number";
  return "";
}

const oneOrZero = (value: string | null): "1" | "0" | null => (value === "1" || value === "0" ? value : null);

function readParams(query: URLSearchParams): Params {
  const tier = query.get("tier")?.toLowerCase() ?? "";
  return {
    args: query.get("args") ?? "",
    serviceWorker: query.get("sw") !== "0",
    tier: (MANIFESTS.tiers as readonly string[]).includes(tier) ? (tier as Tier) : null,
    threads: oneOrZero(query.get("threads")),
    sound: oneOrZero(query.get("sound")),
    harness: query.get("harness") === "1",
    session: query.get("ue-session") === "1",
  };
}

/** A "0"/"1" setting as a boolean. */
export const isOn = (settings: Settings, name: SettingName): boolean => settings[name] === "1";

/** A numeric setting (validated by readConfig). */
export const numberOf = (settings: Settings, name: SettingName): number => Number(settings[name]);

/** The storage key of one of this project's records (localStorage or sessionStorage). */
export const storageKey = (project: string, name: string): string => `ue.${project || "game"}.${name}`;
