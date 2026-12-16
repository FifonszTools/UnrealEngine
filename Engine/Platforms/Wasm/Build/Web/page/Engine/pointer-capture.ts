// The engine's mouse capture (high-precision mode), on the browser main thread. The page hook takes the lock on a
// click only while the game wants the mouse; ueWebPageWanted covers a call made before the hook exists.

/** The parts of the engine's Module this call reads and writes. */
export interface CaptureModule {
  ueWebPage?: { wanted: boolean; lock(): void };
  ueWebPageWanted?: boolean;
  /** The engine's cursor (WasmCursor.cpp) decides whether a held lock outlives the mouse look: see ueCursorWatch */
  canvas?: unknown;
}

export interface CaptureDocument {
  readonly pointerLockElement: object | null;
  exitPointerLock(): void;
}

/**
 * Enabling also tries the lock now. Disabling leaves a held lock to the engine's cursor (WasmCursor.cpp), which keeps it
 * for a game-drawn cursor so the browser's "press Esc" notice doesn't come back; without that cursor it releases the lock.
 */
export function setPointerCapture(module: CaptureModule, doc: CaptureDocument, enable: boolean): void {
  module.ueWebPageWanted = enable;
  const page = module.ueWebPage;
  if (page) page.wanted = enable;
  const canvas = module.canvas as KeptLockCanvas | null | undefined;
  if (enable) {
    if (canvas) canvas.ueCursorKept = false;
    page?.lock();
    return;
  }
  if (canvas?.ueCursorWatch) {
    // Only a lock held when the mouse look ends is the engine's to release later; the watch reads the cursor's mode
    canvas.ueCursorKept = doc.pointerLockElement !== null;
    canvas.ueCursorWatch();
  } else if (doc.pointerLockElement) {
    doc.exitPointerLock();
  }
}

/** The canvas's fields shared with WasmCursor.cpp's WasmCursor_SetCanvasCursorMode */
interface KeptLockCanvas {
  ueCursorWatch?: () => void;
  /** A lock kept when the engine's mouse look ended; the cursor releases it if the game then shows the system cursor */
  ueCursorKept?: boolean;
}
