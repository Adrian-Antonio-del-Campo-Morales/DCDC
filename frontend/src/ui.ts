import type { Intent, Snapshot } from "./protocol";

/** Refresh connection status, character choices, and run indicators.
 * Menu actions go through emit; repeated updates must not accumulate handlers.
 */
export declare function renderUI(root: HTMLElement, state: Snapshot | null, status: string,
                                 emit: (intent: Intent) => void): void;
