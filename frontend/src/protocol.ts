/** Shared JSON wire contract for the first playable slice. See docs/parallel-start.md.
 * IDs, ticks, sequences and revisions are nonnegative safe integers; IDs start at one.
 * Check incoming JSON at runtime before treating it as one of these types.
 */
export type Actor = {
  id: number; kind: "player" | "enemy"; definition: string;
  x: number; y: number; hp: number;
};
export type Intent =
  | { kind: "selectCharacter"; definition: string }
  | { kind: "setMovement"; dx: number; dy: number };
export type ClientMessage =
  | { type: "hello"; version: 1 }
  | { type: "resync"; session: number }
  | { type: "command"; session: number; runId: number | null; seq: number; intent: Intent };

type Envelope = {
  session: number; runId: number | null; floorId: number | null;
  tick: number; revision: number; ack: number;
};
export type Snapshot = Envelope & {
  type: "snapshot"; phase: "selection" | "running"; floor: { rows: string[] } | null;
  playerId: number | null; characters: string[]; entities: Actor[];
};
export type Delta = Envelope & {
  type: "delta"; baseRevision: number; upsert: Actor[]; remove: number[];
};
export type ServerMessage = Snapshot | Delta | { type: "error"; code: "unsupportedVersion" | "invalidMessage" };
