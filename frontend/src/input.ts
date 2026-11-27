import type { Intent } from "./protocol";

/** Map key transitions to cardinal movement intents, releasing movement on blur.
 * Return a cleanup function that detaches all installed listeners.
 */
export declare function bindControls(target: Window, emit: (intent: Intent) => void): () => void;
