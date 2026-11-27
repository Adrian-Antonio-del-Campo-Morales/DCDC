import type { Delta, Snapshot } from "./protocol";

/** Apply one decoded delta atomically. Return null if its baseline is incompatible. */
export declare function applyDelta(current: Snapshot, delta: Delta): Snapshot | null;

/** Keep two coherent views for interpolation and a single outstanding resync request. */
export declare class ClientState {
  /** Install a full baseline and discard the previous interpolation history. */
  replace(snapshot: Snapshot): void;
  /** Return requestResync only on the first mismatch until replace() succeeds. */
  update(delta: Delta): "applied" | "requestResync" | "waiting";
  /** Return the previous and latest accepted views, oldest first. */
  views(): readonly Snapshot[];
}
