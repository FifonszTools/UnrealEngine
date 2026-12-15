/** The page global the engine polls: it counts the changes of the device's safe-area insets. */
export const SAFE_INSET_EPOCH = "ueSafeInsetEpoch";

/**
 * Two hidden boxes whose sizes are the four insets (--safe-* in page.css): the top-left one is as wide as the left inset and as
 * high as the top one, the bottom-right one likewise. A ResizeObserver on them reports an inset changing alone, which
 * the canvas's own size does not.
 */
export const SAFE_INSET_PROBES: readonly string[] = [
  "position:fixed;left:0;top:0;width:var(--safe-left);height:var(--safe-top);visibility:hidden;pointer-events:none",
  "position:fixed;right:0;bottom:0;width:var(--safe-right);height:var(--safe-bottom);visibility:hidden;pointer-events:none",
];

export function bumpSafeInsetEpoch(target: Record<string, unknown>): void {
  const epoch = target[SAFE_INSET_EPOCH];
  target[SAFE_INSET_EPOCH] = (typeof epoch === "number" ? epoch : 0) + 1;
}
