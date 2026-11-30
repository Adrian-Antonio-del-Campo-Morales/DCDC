import type { Decoded } from "./connection";
import { applyDelta as mergeSharedDelta } from "./protocol-v2";
import type {
  Ability, AcquiredPassive, Armor, ClientMessage, Delta, Floor, GameActor, GameEnvelope, GamePhase,
  GameView, Intent, Loot, Projectile, ShopOffer, Snapshot, Weapon,
} from "./protocol-v2";


/** Browser side of the v2 game contract for the expedition (two floors by default, 2 to 5
 * configured).
 *
 * The wire shapes live in src/protocol-v2.ts, whose fixtures are contracts/expedition-v2.json;
 * that module is the single copy of the contract. This one adds the strict decoder, the delta
 * merge entry point and the view helpers the renderer, input and HUD share.
 *
 * Missing v2 fields are treated as absent, so the current v1 host still decodes: such a view
 * has no weapons, no exit and only the selection/running phases. Combat controls stay
 * disabled because the server never advertises a weapon.
 */

export { PROTOCOL_VERSION } from "./protocol-v2";
export type {
  Ability, AcquiredPassive, Armor, Floor, GameActor, GamePhase, GameView, Loot, Projectile,
  ShopOffer, Weapon,
} from "./protocol-v2";

export type GameSnapshot = Snapshot;
export type GameDelta = Delta;
export type GameMessage = Snapshot | Delta;
export type GameIntent = Intent;
export type GameClientMessage = ClientMessage;

const LABELS: Readonly<Record<string, string>> = {
  wanderer: "Wanderer",
  sentinel: "Sentinel",
  warden: "Warden",
  warden_ascendant: "Warden Ascendant",
  "iron-sword": "Iron sword",
  "short-bow": "Short bow",
  bandage: "Bandage",
  sharpen: "Sharpen",
  spiked_vest: "Spiked vest",
  focusing_lens: "Focusing lens",
  ember_staff: "Ember staff",
  duelist_coat: "Duelist coat",
  sunder: "Sunder",
};

/** Human label for a character, enemy or weapon definition published by the engine. */
export function labelFor(definition: string): string {
  const known = LABELS[definition];
  if (known !== undefined) return known;
  return definition.charAt(0).toUpperCase() + definition.slice(1).replace(/[-_]+/g, " ");
}

type JsonObject = { [key: string]: unknown };

function fail(path: string, expectation: string): never {
  throw new Error(`Invalid server message: ${path} must be ${expectation}`);
}

function asObject(value: unknown, path: string): JsonObject {
  if (typeof value !== "object" || value === null || Array.isArray(value)) fail(path, "an object");
  return value as JsonObject;
}

function asArray(value: unknown, path: string): unknown[] {
  if (!Array.isArray(value)) fail(path, "an array");
  return value;
}

function asInteger(value: unknown, path: string, minimum: number): number {
  if (typeof value !== "number" || !Number.isSafeInteger(value) || value < minimum) {
    fail(path, `a safe integer >= ${minimum}`);
  }
  return value;
}

function asText(value: unknown, path: string): string {
  if (typeof value !== "string" || value.length === 0) fail(path, "a non-empty string");
  return value;
}

function asBoolean(value: unknown, path: string): boolean {
  if (typeof value !== "boolean") fail(path, "a boolean");
  return value;
}

function optional<T>(value: unknown, read: (input: unknown) => T, fallback: T): T {
  return value === undefined || value === null ? fallback : read(value);
}

function decodeActor(value: unknown, path: string): GameActor {
  const actor = asObject(value, path);
  const kind = actor.kind;
  if (kind !== "player" && kind !== "enemy") fail(`${path}.kind`, '"player" or "enemy"');
  return {
    id: asInteger(actor.id, `${path}.id`, 1),
    kind,
    boss: actor.boss === undefined ? false : asBoolean(actor.boss, `${path}.boss`),
    definition: asText(actor.definition, `${path}.definition`),
    x: asInteger(actor.x, `${path}.x`, 0),
    y: asInteger(actor.y, `${path}.y`, 0),
    hp: asInteger(actor.hp, `${path}.hp`, 0),
  };
}

function decodeFloor(value: unknown, path: string): Floor {
  const floor = asObject(value, path);
  const rows = asArray(floor.rows, `${path}.rows`).map((entry, index) => {
    if (typeof entry !== "string" || entry.length === 0) {
      fail(`${path}.rows[${index}]`, "a non-empty string");
    }
    return entry;
  });
  if (rows.length === 0) fail(`${path}.rows`, "at least one row");
  const columns = rows[0].length;
  for (const [index, row] of rows.entries()) {
    if (row.length !== columns) fail(`${path}.rows[${index}]`, `a row of ${columns} tiles`);
  }
  return { rows };
}

function decodeWeapon(value: unknown, path: string): Weapon {
  const weapon = asObject(value, path);
  const kind = weapon.kind;
  if (kind !== "melee" && kind !== "ranged") fail(`${path}.kind`, '"melee" or "ranged"');
  // The item identity and the installed modifiers are additive. An older v2 baseline omits
  // both, so they stay absent instead of being invented, and an omitted key in a delta is
  // never folded into an empty list.
  const itemId = weapon.itemId === undefined || weapon.itemId === null
    ? undefined
    : asInteger(weapon.itemId, `${path}.itemId`, 1);
  const modifiers = weapon.modifiers === undefined || weapon.modifiers === null
    ? undefined
    : asArray(weapon.modifiers, `${path}.modifiers`)
      .map((entry, index) => asText(entry, `${path}.modifiers[${index}]`));
  // Additive like the roll: an older v2 entry omits `magic`, so it stays absent instead of
  // being asserted false, and the closed melee/ranged kind is unaffected either way.
  const magic = weapon.magic === undefined || weapon.magic === null
    ? undefined
    : asBoolean(weapon.magic, `${path}.magic`);
  return {
    slot: asInteger(weapon.slot, `${path}.slot`, 0),
    definition: asText(weapon.definition, `${path}.definition`),
    kind,
    damage: asInteger(weapon.damage, `${path}.damage`, 0),
    range: asInteger(weapon.range, `${path}.range`, 0),
    cooldownTicks: asInteger(weapon.cooldownTicks, `${path}.cooldownTicks`, 0),
    ...(itemId === undefined ? {} : { itemId }),
    ...(modifiers === undefined ? {} : { modifiers }),
    ...(magic === undefined ? {} : { magic }),
  };
}

function decodeShopOffer(value: unknown, path: string): ShopOffer {
  const offer = asObject(value, path);
  return {
    id: asText(offer.id, `${path}.id`),
    price: asInteger(offer.price, `${path}.price`, 1),
  };
}

function decodeArmor(value: unknown, path: string): Armor {
  const armor = asObject(value, path);
  const rarity = armor.rarity === undefined || armor.rarity === null
    ? undefined
    : asText(armor.rarity, `${path}.rarity`);
  return {
    itemId: asInteger(armor.itemId, `${path}.itemId`, 1),
    definition: asText(armor.definition, `${path}.definition`),
    ...(rarity === undefined ? {} : { rarity }),
  };
}

function decodeLoot(value: unknown, path: string): Loot {
  const loot = asObject(value, path);
  return {
    definition: asText(loot.definition, `${path}.definition`),
    rarity: asText(loot.rarity, `${path}.rarity`),
    characters: asArray(loot.characters, `${path}.characters`)
      .map((entry, index) => asText(entry, `${path}.characters[${index}]`)),
    x: asInteger(loot.x, `${path}.x`, 0),
    y: asInteger(loot.y, `${path}.y`, 0),
  };
}

function decodeAcquiredPassive(value: unknown, path: string): AcquiredPassive {
  const passive = asObject(value, path);
  return {
    itemId: asInteger(passive.itemId, `${path}.itemId`, 1),
    definition: asText(passive.definition, `${path}.definition`),
  };
}

/** The list is complete whenever it is published: an empty array is the run's real empty
 * inventory, never "unknown". A v1 host and an older v2 snapshot omit the key, which reads as
 * empty as well.
 */
function decodeAcquiredPassives(value: unknown, path: string): AcquiredPassive[] {
  return asArray(value, path)
    .map((entry, index) => decodeAcquiredPassive(entry, `${path}[${index}]`));
}

function decodeAbility(value: unknown, path: string): Ability {
  const ability = asObject(value, path);
  return {
    definition: asText(ability.definition, `${path}.definition`),
    damage: asInteger(ability.damage, `${path}.damage`, 0),
    radius: asInteger(ability.radius, `${path}.radius`, 0),
    cooldownTicks: asInteger(ability.cooldownTicks, `${path}.cooldownTicks`, 0),
  };
}

/** One live travelling shot. The tile and direction are engine-owned; both small integers are
 * validated so a malformed message never reaches the renderer.
 */
function decodeProjectile(value: unknown, path: string): Projectile {
  const projectile = asObject(value, path);
  const direction = (entry: unknown, entryPath: string): number => {
    const value = asInteger(entry, entryPath, -1);
    if (value > 1) fail(entryPath, "-1, 0 or 1");
    return value;
  };
  return {
    id: asInteger(projectile.id, `${path}.id`, 1),
    owner: asInteger(projectile.owner, `${path}.owner`, 1),
    x: asInteger(projectile.x, `${path}.x`, 0),
    y: asInteger(projectile.y, `${path}.y`, 0),
    dx: direction(projectile.dx, `${path}.dx`),
    dy: direction(projectile.dy, `${path}.dy`),
    telegraphTicks: asInteger(projectile.telegraphTicks, `${path}.telegraphTicks`, 0),
    lifetimeTicks: asInteger(projectile.lifetimeTicks, `${path}.lifetimeTicks`, 0),
  };
}

function decodeProjectiles(value: unknown, path: string): Projectile[] {
  return asArray(value, path)
    .map((entry, index) => decodeProjectile(entry, `${path}[${index}]`));
}

/** The economy fields are optional on input: a v1 host publishes neither, so both stay
 * undefined and the HUD keeps its shop hidden instead of showing a zero balance.
 */
function decodeOffers(value: unknown, path: string): ShopOffer[] | undefined {
  if (value === undefined || value === null) return undefined;
  return asArray(value, path).map((entry, index) => decodeShopOffer(entry, `${path}[${index}]`));
}

function decodePhase(value: unknown): GamePhase {
  if (value !== "selection" && value !== "running" && value !== "victory" && value !== "defeat") {
    fail("phase", '"selection", "running", "victory" or "defeat"');
  }
  return value;
}

function decodeEnvelope(message: JsonObject): GameEnvelope {
  const nullable = (value: unknown, path: string): number | null =>
    value === null ? null : asInteger(value, path, 0);
  return {
    session: asInteger(message.session, "session", 1),
    runId: nullable(message.runId, "runId"),
    floorId: nullable(message.floorId, "floorId"),
    tick: asInteger(message.tick, "tick", 0),
    revision: asInteger(message.revision, "revision", 1),
    ack: asInteger(message.ack, "ack", 0),
  };
}

function decodeView(message: JsonObject): GameView {
  const entities = asArray(message.entities, "entities")
    .map((entry, index) => decodeActor(entry, `entities[${index}]`));
  const playerId = message.playerId === null || message.playerId === undefined
    ? null
    : asInteger(message.playerId, "playerId", 1);
  const player = playerId === null ? null : entities.find((actor) => actor.id === playerId) ?? null;
  return {
    phase: decodePhase(message.phase),
    floor: message.floor === null || message.floor === undefined ? null : decodeFloor(message.floor, "floor"),
    playerId,
    characters: asArray(message.characters, "characters")
      .map((entry, index) => asText(entry, `characters[${index}]`)),
    entities,
    weapons: optional(message.weapons, (value) =>
      asArray(value, "weapons").map((entry, index) => decodeWeapon(entry, `weapons[${index}]`)), []),
    activeWeaponSlot: optional(message.activeWeaponSlot, (value) =>
      asInteger(value, "activeWeaponSlot", -1), -1),
    playerHealth: optional(message.playerHealth, (value) =>
      asInteger(value, "playerHealth", 0), player?.hp ?? 0),
    ticksUntilAttack: optional(message.ticksUntilAttack, (value) =>
      asInteger(value, "ticksUntilAttack", 0), 0),
    exitAvailable: optional(message.exitAvailable, (value) => asBoolean(value, "exitAvailable"), false),
    coins: message.coins === undefined || message.coins === null
      ? undefined
      : asInteger(message.coins, "coins", 0),
    shopOffers: decodeOffers(message.shopOffers, "shopOffers"),
    // A v1 host and an older v2 snapshot publish no `armor`; both mean no body armor.
    armor: message.armor === undefined || message.armor === null
      ? null
      : decodeArmor(message.armor, "armor"),
    // A snapshot without a drop is a floor with nothing to pick up, exactly like an older v2
    // baseline; a delta keeps the baseline unless it publishes the field.
    loot: message.loot === undefined || message.loot === null
      ? null
      : decodeLoot(message.loot, "loot"),
    // A v1 host and an older v2 snapshot publish no `ability`; both mean no ability and a ready
    // cooldown, which is exactly what the next use request is gated on.
    ability: message.ability === undefined || message.ability === null
      ? null
      : decodeAbility(message.ability, "ability"),
    ticksUntilAbility: optional(message.ticksUntilAbility, (value) =>
      asInteger(value, "ticksUntilAbility", 0), 0),
    // A v1 host and an older v2 snapshot publish no acquired passives; both read as an empty
    // list, which is the run's whole inventory because innate passives are never published.
    acquiredPassives: message.acquiredPassives === undefined || message.acquiredPassives === null
      ? []
      : decodeAcquiredPassives(message.acquiredPassives, "acquiredPassives"),
    // Missing on v1 and older v2 baselines, both of which have no travelling shots.
    projectiles: message.projectiles === undefined || message.projectiles === null
      ? []
      : decodeProjectiles(message.projectiles, "projectiles"),
  };
}

function decodeViewDelta(value: unknown): Partial<GameView> {
  const view = asObject(value, "delta.view");
  const partial: Partial<GameView> = {};
  if (view.phase !== undefined) partial.phase = decodePhase(view.phase);
  if (view.floor !== undefined) {
    partial.floor = view.floor === null ? null : decodeFloor(view.floor, "delta.view.floor");
  }
  if (view.playerId !== undefined) {
    partial.playerId = view.playerId === null ? null : asInteger(view.playerId, "delta.view.playerId", 1);
  }
  if (view.characters !== undefined) {
    partial.characters = asArray(view.characters, "delta.view.characters")
      .map((entry, index) => asText(entry, `delta.view.characters[${index}]`));
  }
  if (view.entities !== undefined) {
    partial.entities = asArray(view.entities, "delta.view.entities")
      .map((entry, index) => decodeActor(entry, `delta.view.entities[${index}]`));
  }
  if (view.weapons !== undefined) {
    partial.weapons = asArray(view.weapons, "delta.view.weapons")
      .map((entry, index) => decodeWeapon(entry, `delta.view.weapons[${index}]`));
  }
  if (view.activeWeaponSlot !== undefined) {
    partial.activeWeaponSlot = asInteger(view.activeWeaponSlot, "delta.view.activeWeaponSlot", -1);
  }
  if (view.playerHealth !== undefined) {
    partial.playerHealth = asInteger(view.playerHealth, "delta.view.playerHealth", 0);
  }
  if (view.ticksUntilAttack !== undefined) {
    partial.ticksUntilAttack = asInteger(view.ticksUntilAttack, "delta.view.ticksUntilAttack", 0);
  }
  if (view.exitAvailable !== undefined) {
    partial.exitAvailable = asBoolean(view.exitAvailable, "delta.view.exitAvailable");
  }
  if (view.coins !== undefined) {
    partial.coins = asInteger(view.coins, "delta.view.coins", 0);
  }
  const offers = decodeOffers(view.shopOffers, "delta.view.shopOffers");
  if (offers !== undefined) partial.shopOffers = offers;
  if (view.loot !== undefined) {
    partial.loot = view.loot === null ? null : decodeLoot(view.loot, "delta.view.loot");
  }
  if (view.armor !== undefined) {
    // Only an absent key retains the equipped item; an explicit null clears the slot, so the
    // null must survive decoding instead of being folded into "absent".
    partial.armor = view.armor === null ? null : decodeArmor(view.armor, "delta.view.armor");
  }
  if (view.ability !== undefined) {
    // Same rule as armor: an omitted key retains the published definition, and only an explicit
    // null in a delta clears the ability.
    partial.ability = view.ability === null ? null : decodeAbility(view.ability, "delta.view.ability");
  }
  if (view.ticksUntilAbility !== undefined) {
    partial.ticksUntilAbility = asInteger(view.ticksUntilAbility, "delta.view.ticksUntilAbility", 0);
  }
  if (view.acquiredPassives !== undefined) {
    // Only a published array touches the baseline: an omitted key retains it, and an empty
    // array is the complete list, so it clears the passive HUD instead of being ignored.
    partial.acquiredPassives = view.acquiredPassives === null
      ? []
      : decodeAcquiredPassives(view.acquiredPassives, "delta.view.acquiredPassives");
  }
  if (view.projectiles !== undefined) {
    // Same whole-list rule: an omitted key keeps the baseline shots and an empty array clears
    // them after the last impact, wall collision or expiry.
    partial.projectiles = view.projectiles === null
      ? []
      : decodeProjectiles(view.projectiles, "delta.view.projectiles");
  }
  return partial;
}

/** Decode one socket payload into a validated game message or a transport fault. */
export function decodeGameMessage(text: string): Decoded<GameMessage> {
  if (typeof text !== "string") throw new Error("Invalid server message: payload must be text");
  let parsed: unknown;
  try {
    parsed = JSON.parse(text);
  } catch {
    throw new Error("Invalid server message: payload must be JSON");
  }
  const message = asObject(parsed, "message");
  switch (message.type) {
    case "snapshot": {
      const envelope = decodeEnvelope(message);
      const snapshot: GameSnapshot = { type: "snapshot", ...envelope, ...decodeView(message) };
      return { kind: "snapshot", session: envelope.session, ack: envelope.ack, message: snapshot };
    }
    case "delta": {
      const envelope = decodeEnvelope(message);
      const delta: GameDelta = {
        type: "delta",
        ...envelope,
        baseRevision: asInteger(message.baseRevision, "delta.baseRevision", 0),
        upsert: asArray(message.upsert, "delta.upsert")
          .map((entry, index) => decodeActor(entry, `delta.upsert[${index}]`)),
        remove: asArray(message.remove, "delta.remove")
          .map((entry, index) => asInteger(entry, `delta.remove[${index}]`, 1)),
        view: message.view === undefined || message.view === null ? null : decodeViewDelta(message.view),
      };
      return { kind: "delta", session: envelope.session, message: delta };
    }
    case "error": {
      const code = message.code;
      if (code !== "unsupportedVersion" && code !== "invalidMessage") {
        fail("error.code", '"unsupportedVersion" or "invalidMessage"');
      }
      return { kind: "error", code, message: null };
    }
    default:
      return fail("message.type", '"snapshot", "delta" or "error"');
  }
}

/** Apply one decoded delta atomically. Return null if its baseline is incompatible.
 * The shared contract owns the merge rule: session, run, floor, base revision and a newer
 * revision must all agree before any field is replaced.
 */
export function applyGameDelta(current: GameSnapshot, delta: GameDelta): GameSnapshot | null {
  return mergeSharedDelta(current, delta);
}

/** Keep the last two coherent views and ask for one snapshot after a mismatch. */
export class GameClientState {
  private history: GameSnapshot[] = [];
  private awaitingSnapshot = false;

  /** Install a full baseline. New geometry and a new phase discard interpolation history. */
  replace(snapshot: GameSnapshot): void {
    this.history = [snapshot];
    this.awaitingSnapshot = false;
  }

  /** Return requestResync only on the first mismatch until replace() succeeds. */
  update(delta: GameDelta): "applied" | "requestResync" | "waiting" {
    if (this.awaitingSnapshot) return "waiting";
    const current = this.history[this.history.length - 1];
    if (!current) {
      this.awaitingSnapshot = true;
      return "requestResync";
    }
    const next = applyGameDelta(current, delta);
    if (!next) {
      this.awaitingSnapshot = true;
      return "requestResync";
    }
    this.history = [current, next];
    return "applied";
  }

  /** Return the previous and latest accepted views, oldest first. */
  views(): readonly GameSnapshot[] {
    return this.history;
  }
}

export function playerOf(view: GameView): GameActor | null {
  if (view.playerId === null) return null;
  return view.entities.find((actor) => actor.id === view.playerId) ?? null;
}

export function bossOf(view: GameView): GameActor | null {
  return view.entities.find((actor) => actor.boss) ?? null;
}

/** The distinct boss the five-floor expedition summons after its last floor boss falls. The
 * engine publishes it with the ordinary `boss` flag, so the shipped definition is the only
 * extra signal; null before it arrives and for every ordinary floor boss.
 */
export const FINAL_ENCOUNTER_DEFINITION = "warden_ascendant";

export function finalEncounterOf(view: GameView): GameActor | null {
  const boss = bossOf(view);
  return boss !== null && boss.definition === FINAL_ENCOUNTER_DEFINITION ? boss : null;
}

export function activeWeaponOf(view: GameView): Weapon | null {
  return view.weapons.find((weapon) => weapon.slot === view.activeWeaponSlot) ?? null;
}

/** Every modifier reference ID the engine published for an item: its own references followed
 * by the one rolled at purchase, a repeated reference kept as a distinct instance. Undefined
 * when this baseline predates the field and the list is therefore unknown rather than empty.
 */
export function weaponModifiersOf(weapon: Weapon): readonly string[] | undefined {
  return weapon.modifiers;
}

/** The equipped body item, or null. An absent field (v1 or an older v2 baseline) and an
 * explicit null both mean the player wears no body armor.
 */
export function equippedArmorOf(view: GameView): Armor | null {
  return view.armor ?? null;
}

/** The floor's uncollected loot drop, or null. An absent field (v1 or an older v2 baseline) and
 * an explicit null both mean there is nothing to pick up.
 */
export function lootOf(view: GameView): Loot | null {
  return view.loot ?? null;
}

/** Live travelling shots in the order the engine published them; no shots while absent. */
export function projectilesOf(view: GameView): readonly Projectile[] {
  return view.projectiles ?? [];
}

/** The run's active ability, or null. An absent field (v1 or an older v2 baseline), an explicit
 * null and a run whose character declares no ability all read as no ability.
 */
export function abilityOf(view: GameView): Ability | null {
  return view.ability ?? null;
}
