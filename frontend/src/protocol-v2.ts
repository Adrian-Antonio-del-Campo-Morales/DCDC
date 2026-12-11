/** Shared JSON wire contract v2: the expedition, two floors by default and 2 to 5 configured.
 *
 * Source of truth: `contracts/expedition-v2.json` (messages) and `docs/protocol-v2.md`
 * (semantics). The shapes mirror `engine/include/simulation.hpp` `GameView`, which the core
 * agent owns; the host serializes exactly these fields.
 *
 * Rules a client must enforce before touching its baseline:
 *   * a delta is applied only when `session`, `runId`, `floorId` and `baseRevision` match the
 *     baseline and `revision` is newer; otherwise ask for a snapshot with `resync`;
 *   * a floor change, a phase change or a new run always arrives as a full snapshot, so a
 *     delta from the previous floor can never reach the new one;
 *   * ids, ticks, revisions and sequences are nonnegative safe integers; ids start at one.
 *
 * `src/game.ts` imports and re-exports these declarations, so the browser reads one copy of the
 * shapes.
 */

export const PROTOCOL_VERSION = 2 as const;

export type GamePhase = "selection" | "running" | "victory" | "defeat";
import type { CampaignView } from "./campaign";

export type ActorKind = "player" | "enemy";
export type WeaponKind = "melee" | "ranged";

/** An actor on the active floor. `boss` is engine-owned, never derived by the client. */
export type GameActor = {
  id: number;
  kind: ActorKind;
  boss: boolean;
  definition: string;
  x: number;
  y: number;
  hp: number;
};

/** One loadout slot. `cooldownTicks` is that weapon's cadence in ticks, fixed by content.
 *
 * `itemId` is the run-local item identity (the starting weapons take 1 and 2). `modifiers` are
 * every modifier reference ID installed on that item, in instance order, possibly empty: the
 * weapon's own references first, then the one rolled at purchase, and a repeated reference is
 * a distinct instance. Both are additive in this slice: an older v2 baseline omits them, so a
 * missing `itemId` is an unknown identity and a missing `modifiers` means the list is unknown,
 * not empty. `damage` stays the catalogue base; the client never derives the modifiers or the
 * final damage.
 *
 * `magic` is additive too: a magic weapon keeps the closed `melee`/`ranged` kind on the wire, so
 * an unchanged strict client still decodes the entry, and the engine marks it with this flag.
 * Absent means the baseline predates the field, which reads as an ordinary weapon.
 */
export type Weapon = {
  slot: number;
  definition: string;
  kind: WeaponKind;
  damage: number;
  range: number;
  cooldownTicks: number;
  itemId?: number;
  modifiers?: string[];
  magic?: boolean;
};

export type Floor = { rows: string[] };

/** One offer the floor shop sells right now. The wire carries the identity and the price; what
 * the offer does stays in the engine, which also decides when it appears and when it is gone.
 */
export type ShopOffer = { id: string; price: number };

/** The run's single equipped body item. `itemId` is the run-local item identity, allocated by
 * the engine at purchase and never derived by the client; `definition` is the catalogue id.
 */
export type Armor = {
  itemId: number;
  definition: string;
  /** Catalogue presentation tier (`common` or `rare`). Additive: older payloads omit it. */
  rarity?: string;
};

/** The floor's one uncollected loot drop. It has no run-local item identity until it is
 * collected, at which point `armor` carries the item. `characters` is the catalogue restriction
 * (empty means every character); the client states the requirement but never decides it.
 */
export type Loot = {
  definition: string;
  rarity: string;
  characters: string[];
  x: number;
  y: number;
};

/** One passive item the run acquired. `itemId` is the run-local item identity, allocated by the
 * engine at purchase and never derived by the client; `definition` is the catalogue id. Only
 * acquired items are listed: a character's innate passives are not republished here.
 */
export type AcquiredPassive = { itemId: number; definition: string };

/** One travelling enemy shot. `x`/`y` are the engine's authoritative tile; `dx`/`dy` is the
 * fixed cardinal direction chosen at fire time. `telegraphTicks` is the visible wind-up still
 * to spend, and `lifetimeTicks` is the finite number of moves left. The client draws the shot
 * where it is published and never integrates or advances it.
 */
export type Projectile = {
  id: number;
  owner: number;
  x: number;
  y: number;
  dx: number;
  dy: number;
  telegraphTicks: number;
  lifetimeTicks: number;
};

/** The run's one active ability. `definition`, `damage`, `radius` (Manhattan tiles) and
 * `cooldownTicks` are catalogue values published by the engine; the client never computes,
 * scales or pays for them.
 */
export type Ability = { definition: string; damage: number; radius: number; cooldownTicks: number };

/** The complete game state a snapshot carries. */
export type GameView = {
  phase: GamePhase;
  floor: Floor | null;
  playerId: number | null;
  characters: string[];
  entities: GameActor[];
  weapons: Weapon[];
  /** Selected slot, `-1` when the player holds no weapon. */
  activeWeaponSlot: number;
  playerHealth: number;
  /** Ticks left before another attack is accepted; `0` means ready. */
  ticksUntilAttack: number;
  /** True once the floor boss is defeated; the player then chooses when to leave. */
  exitAvailable: boolean;
  /** Coins carried by the run. Absent on a v1 host, which has no economy. */
  coins?: number;
  /** Offers the shop sells right now, whether or not the player can afford them. */
  shopOffers?: ShopOffer[];
  /** Equipped body armor. Absent on a v1 host or an older v2 baseline and null when the player
   * owns none. A delta omits the field when it did not change, so an omitted `armor` retains
   * the baseline item; an explicit null in a delta clears the slot.
   */
  armor?: Armor | null;
  /** The floor's uncollected drop. Absent means no drop; a delta omits it when unchanged and
   * publishes an explicit null when the pickup removed it.
   */
  loot?: Loot | null;
  /** Active ability, or null when the player has none. Absent on a v1 host or an older v2
   * baseline and null when the run's character declares no ability. A delta omits the field
   * when it did not change, so an omitted `ability` retains the baseline; an explicit null in a
   * delta clears it. `undefined` and `null` both mean no ability.
   */
  ability?: Ability | null;
  /** Passive items acquired during the run, in acquisition order. Absent on a v1 host or an
   * older v2 baseline and read as an empty list. A delta omits the field when the whole array
   * did not change, so an omitted `acquiredPassives` retains the baseline; a published array is
   * the complete list and replaces it, so an empty array clears it.
   */
  acquiredPassives?: AcquiredPassive[];
  /** Ticks left before the ability is usable again; `0` means ready. Absent reads as 0. */
  ticksUntilAbility?: number;
  /** Live travelling shots in ascending id order. A v1 host and an older v2 baseline omit the
   * field, which reads as no shots. In a delta an omitted field retains the baseline list and a
   * published array is complete, so an empty array clears the last shot. The client renders
   * these authoritative positions on Canvas.
   */
  projectiles?: Projectile[];
  campaign?: CampaignView | null;
};

/** Fields every server message repeats, so a stale message is recognisable on its own. */
export type GameEnvelope = {
  session: number;
  runId: number | null;
  floorId: number | null;
  tick: number;
  revision: number;
  ack: number;
};

export type Snapshot = GameEnvelope & GameView & { type: "snapshot" };

/** The fields a delta may carry; actors travel only in `upsert` and `remove`.
 *
 * When a delta carries `weapons`, it is the complete authoritative array and replaces the
 * baseline wholesale; an omitted `weapons` retains the baseline array.
 */
export type DeltaView = Omit<Partial<GameView>, "entities">;

/** A delta carries actor changes plus only the view fields that changed. */
export type Delta = GameEnvelope & {
  type: "delta";
  baseRevision: number;
  upsert: GameActor[];
  remove: number[];
  /** Changed fields; an omitted field keeps its previous value. */
  view: DeltaView | null;
};

export type ServerMessage =
  | Snapshot
  | Delta
  | { type: "error"; code: "unsupportedVersion" | "invalidMessage" };

export type Intent =
  | { kind: "selectCharacter"; definition: string }
  | { kind: "setMovement"; dx: number; dy: number }
  | { kind: "attack"; dx: number; dy: number }
  | { kind: "selectWeapon"; slot: number }
  | { kind: "buyOffer"; offer: string }
  | { kind: "pickUpLoot" }
  | { kind: "campaignAction"; action: "arena" | "equip" | "skill" | "reward" | "compare" | "branch" | "study" | "ablation" | "matrix" | "save" | "openStart" | "openPart" | "openFinish" | "setup" | "variant" | "history" | "pause" | "resume" | "stop" | "replace" | "unequip" | "studyMode" | "replayStudy" | "compareHistory" | "preview" | "pin" | "comparePinned"; id: string }
  | { kind: "useAbility" }
  | { kind: "advanceFloor" }
  | { kind: "returnToSelection" };

export type ClientMessage =
  | { type: "hello"; version: typeof PROTOCOL_VERSION }
  | { type: "resync"; session: number }
  | { type: "command"; session: number; runId: number | null; seq: number; intent: Intent };

/** Merge one delta into a snapshot, or return null when its baseline is incompatible. */
export function applyDelta(current: Snapshot, delta: Delta): Snapshot | null {
  if (delta.session !== current.session) return null;
  if (delta.runId !== current.runId) return null;
  // A delta from another floor is never applied to this baseline.
  if (delta.floorId !== current.floorId) return null;
  if (delta.baseRevision !== current.revision) return null;
  if (delta.revision <= current.revision) return null;

  const changed: DeltaView = delta.view ?? {};
  const removed = new Set(delta.remove);
  const incoming = new Map<number, GameActor>();
  for (const actor of delta.upsert) incoming.set(actor.id, actor);

  const entities: GameActor[] = [];
  for (const actor of current.entities) {
    if (removed.has(actor.id)) continue;
    const replacement = incoming.get(actor.id);
    if (replacement) {
      incoming.delete(actor.id);
      entities.push({ ...replacement });
    } else {
      entities.push(actor);
    }
  }
  for (const actor of incoming.values()) entities.push({ ...actor });

  return {
    ...current,
    ...changed,
    entities,
    tick: delta.tick,
    revision: delta.revision,
    ack: Math.max(current.ack, delta.ack),
  };
}
