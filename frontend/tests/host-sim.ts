import type {
  Ability, AcquiredPassive, Armor, GameActor, GameClientMessage, GameDelta, GameIntent, GamePhase,
  GameSnapshot, GameView, ShopOffer, Weapon,
} from "../src/game";

/** Wire version this stand-in speaks; mirrors PROTOCOL_VERSION in src/protocol-v2.ts.
 * Declared here so the demo host runs straight from Node without loading the browser bundle.
 */
export const SIM_VERSION = 2;

/** Scripted stand-in for the engine until the native host speaks the expedition contract.
 *
 * It owns the rules the client must not: walkable tiles, combat reach, weapon slots, the
 * floor exit, and the victory and defeat phases. Movement is one tile per intent, so the
 * fixed first-slice scenarios stay exactly reproducible; the native host keeps its own
 * six-tick cadence.
 *
 * Floor one is the frozen 5x5 fixture with one sentinel. Floor two is larger: a warden boss,
 * a sentinel behind it, and an "E" exit tile.
 */

export const FLOOR_ONE = ["#####", "#...#", "#.#.#", "#...#", "#####"];
export const FLOOR_TWO = [
  "###########",
  "#.....#..E#",
  "#.###.#.#.#",
  "#.#...#.#.#",
  "#.#.###.#.#",
  "#.........#",
  "###########",
];

export const LOADOUT: readonly Weapon[] = [
  { slot: 0, itemId: 1, definition: "iron-sword", kind: "melee", damage: 4, range: 1, cooldownTicks: 0, modifiers: [] },
  { slot: 1, itemId: 2, definition: "short-bow", kind: "ranged", damage: 3, range: 4, cooldownTicks: 6, modifiers: [] },
];

/** The magic shop weapon: the wire kind stays `ranged` and the additive `magic` flag marks it,
 *  so an unchanged strict client keeps decoding the weapon entry.
 */
export const EMBER_STAFF = {
  definition: "ember_staff",
  kind: "ranged" as const,
  magic: true as const,
  damage: 3,
  range: 4,
  cooldownTicks: 24,
  price: 6,
};

/** The one purchasable passive: the catalogue item appends one 3/2 multiplier for the run. */
export const FOCUSING_LENS = { definition: "focusing_lens", price: 6 } as const;

/** The one purchasable weapon of this slice, mirrored from the frozen weapon contract. */
export const ASHEN_EDGE = {
  definition: "ashen_edge",
  kind: "melee" as const,
  damage: 4,
  range: 1,
  cooldownTicks: 12,
  price: 6,
  rollPool: ["whetted_edge", "blade_focus"] as const,
};

const MASK_64 = (BigInt(1) << BigInt(64)) - BigInt(1);
const LOOT_TAG = BigInt(0x4c4f4f54);

/** The contract's locked splitmix64 loot roll: the run seed and the item id pick one entry. */
export function lootRoll(seed: number, itemId: number): bigint {
  let x = (BigInt(seed) ^ LOOT_TAG ^ BigInt(itemId)) & MASK_64;
  x = (x + BigInt("0x9E3779B97F4A7C15")) & MASK_64;
  x = ((x ^ (x >> BigInt(30))) * BigInt("0xBF58476D1CE4E5B9")) & MASK_64;
  x = ((x ^ (x >> BigInt(27))) * BigInt("0x94D049BB133111EB")) & MASK_64;
  return (x ^ (x >> BigInt(31))) & MASK_64;
}

export type Outbound = GameSnapshot | GameDelta;

export class HostSim {
  session = 0;
  ack = 0;
  revision = 0;
  tick = 0;
  phase: GamePhase = "selection";
  runId: number | null = null;
  floorId: number | null = null;
  playerId: number | null = null;
  rows: string[] | null = null;
  entities: GameActor[] = [];
  weapons: Weapon[] = [];
  activeWeaponSlot = -1;
  playerHealth = 0;
  ticksUntilAttack = 0;
  exitAvailable = false;
  /** Economy fields stay absent until a test publishes them, so v1 views keep their shop
   *  hidden; the armor slice turns them on explicitly. */
  coins?: number;
  shopOffers?: ShopOffer[];
  armor?: Armor | null;
  /** Acquired passives stay absent until a run buys one, so pre-slice snapshots are unchanged
   *  and the client's own default (an empty list) applies. */
  acquiredPassives?: AcquiredPassive[];
  /** Ability state stays absent until a run installs it, so older views stay unchanged. */
  ability?: Ability | null;
  ticksUntilAbility = 0;
  /** The run seed the loot roll reads, fixed at one like the reference expedition. */
  seed = 1;
  /** Test hook: publish an older v2 weapon entry with no itemId and no modifiers. */
  legacyWeapons = false;
  /** Transport hook: the peer and the demo host decide where messages go. */
  send: (message: Outbound) => void = () => undefined;

  private nextEntityId = 1;

  readonly characters: string[] = ["wanderer"];

  newSession(): void {
    this.session += 1;
    this.ack = 0;
    this.revision = 0;
  }

  private nextRunId = 1;

  private resetRun(): void {
    this.clearView();
  }

  /** Item ids 1 and 2 belong to the starting loadout, so the first purchase takes 3. */
  private nextItemId = 3;

  /** Back to the selection screen with no run, floor or loadout installed. */
  private clearView(): void {
    this.phase = "selection";
    this.runId = null;
    this.floorId = null;
    this.playerId = null;
    this.rows = null;
    this.entities = [];
    this.weapons = [];
    this.activeWeaponSlot = -1;
    this.playerHealth = 0;
    this.ticksUntilAttack = 0;
    this.exitAvailable = false;
    this.coins = undefined;
    this.shopOffers = undefined;
    this.armor = undefined;
    this.acquiredPassives = undefined;
    this.ability = undefined;
    this.ticksUntilAbility = 0;
    this.nextEntityId = 1;
    // A new run restores the starting loadout and both allocators.
    this.nextItemId = 3;
  }

  /** Test hook: change actors the way a delta would, so later rules see the new state. */
  upsert(actors: readonly GameActor[], remove: readonly number[] = []): void {
    const removed = new Set(remove);
    const next = this.entities.filter((actor) => !removed.has(actor.id));
    for (const actor of actors) {
      const index = next.findIndex((entry) => entry.id === actor.id);
      if (index === -1) next.push({ ...actor });
      else next[index] = { ...actor };
    }
    this.entities = next;
  }

  view(): GameView {
    const view: GameView = {
      phase: this.phase,
      floor: this.rows ? { rows: [...this.rows] } : null,
      playerId: this.playerId,
      characters: [...this.characters],
      entities: this.entities.map((actor) => ({ ...actor })),
      weapons: this.weapons.map((weapon) => {
        const copy: Weapon = { ...weapon, modifiers: [...(weapon.modifiers ?? [])] };
        if (this.legacyWeapons) {
          delete copy.itemId;
          delete copy.modifiers;
        }
        return copy;
      }),
      activeWeaponSlot: this.activeWeaponSlot,
      playerHealth: this.playerHealth,
      ticksUntilAttack: this.ticksUntilAttack,
      exitAvailable: this.exitAvailable,
    };
    if (this.coins !== undefined) view.coins = this.coins;
    if (this.shopOffers !== undefined) view.shopOffers = this.shopOffers.map((offer) => ({ ...offer }));
    if (this.armor !== undefined) view.armor = this.armor === null ? null : { ...this.armor };
    if (this.acquiredPassives !== undefined) {
      view.acquiredPassives = this.acquiredPassives.map((passive) => ({ ...passive }));
    }
    if (this.ability !== undefined) {
      view.ability = this.ability === null ? null : { ...this.ability };
      view.ticksUntilAbility = this.ticksUntilAbility;
    }
    return view;
  }

  snapshot(): GameSnapshot {
    return {
      type: "snapshot",
      session: this.session,
      runId: this.runId,
      floorId: this.floorId,
      tick: this.tick,
      revision: this.revision,
      ack: this.ack,
      ...this.view(),
    };
  }

  publishSnapshot(): void {
    this.revision += 1;
    this.send(this.snapshot());
  }

  publishDelta(upsert: GameActor[] = [], remove: number[] = [], view: Partial<GameView> | null = null): void {
    const baseRevision = this.revision;
    this.revision += 1;
    const delta: GameDelta = {
      type: "delta",
      session: this.session,
      runId: this.runId,
      floorId: this.floorId,
      tick: this.tick,
      revision: this.revision,
      ack: this.ack,
      baseRevision,
      upsert: upsert.map((actor) => ({ ...actor })),
      remove: [...remove],
      view,
    };
    this.send(delta);
  }

  handleCommand(session: number, runId: number | null, seq: number, intent: GameIntent): void {
    if (session !== this.session) return;
    if (runId !== this.runId) return;
    if (!Number.isInteger(seq) || seq <= this.ack) return;
    this.ack = seq;
    switch (intent.kind) {
      case "selectCharacter": this.select(intent.definition); return;
      case "setMovement": this.move(intent.dx, intent.dy); return;
      case "attack": this.attack(intent.dx, intent.dy); return;
      case "selectWeapon": this.selectWeapon(intent.slot); return;
      case "buyOffer": this.buyOffer(intent.offer); return;
      case "useAbility": this.useAbility(); return;
      case "returnToSelection":
        if (this.phase === "victory" || this.phase === "defeat") {
          this.resetRun();
          this.publishSnapshot();
        }
        return;
      case "advanceFloor": this.advance(); return;
    }
  }

  /** Test and demo hook: publish damage the way an enemy hit would. */
  hurtPlayer(amount: number): void {
    if (this.phase !== "running") return;
    const player = this.player();
    if (!player) return;
    player.hp = Math.max(0, player.hp - amount);
    this.playerHealth = player.hp;
    if (player.hp === 0) {
      this.phase = "defeat";
      this.publishSnapshot();
      return;
    }
    this.tick += 3;
    this.publishDelta([{ ...player }], [], { playerHealth: this.playerHealth });
  }

  /** One published three-tick step: both cooldowns drain, like the engine's tick start. */
  private advanceTicks(): Partial<GameView> {
    this.tick += 3;
    this.ticksUntilAttack = Math.max(0, this.ticksUntilAttack - 3);
    if (this.ability === undefined) return { ticksUntilAttack: this.ticksUntilAttack };
    this.ticksUntilAbility = Math.max(0, this.ticksUntilAbility - 3);
    return { ticksUntilAttack: this.ticksUntilAttack, ticksUntilAbility: this.ticksUntilAbility };
  }

  /** Fixed damage inside the published Manhattan radius; the use spends the cooldown even with
   *  no target in reach, and defeat accounting stays in this scripted finalize.
   */
  private useAbility(): void {
    if (this.phase !== "running") return;
    const ability = this.ability;
    const player = this.player();
    if (!ability || !player || this.ticksUntilAbility > 0) return;

    const ticks = this.advanceTicks();
    this.ticksUntilAbility = ability.cooldownTicks;
    const view: Partial<GameView> = { ...ticks, ticksUntilAbility: this.ticksUntilAbility };

    const upsert: GameActor[] = [];
    const remove: number[] = [];
    let bossDefeated = false;
    for (const target of this.entities) {
      if (target.kind !== "enemy" || target.hp === 0) continue;
      const distance = Math.abs(target.x - player.x) + Math.abs(target.y - player.y);
      if (distance > ability.radius) continue;
      target.hp = Math.max(0, target.hp - ability.damage);
      if (target.hp === 0) {
        remove.push(target.id);
        bossDefeated = bossDefeated || target.boss;
      } else {
        upsert.push({ ...target });
      }
    }
    this.entities = this.entities.filter((actor) => !remove.includes(actor.id));

    if (bossDefeated && this.floorId === 2) {
      this.phase = "victory";
      this.exitAvailable = false;
      this.publishSnapshot();
      return;
    }
    if (bossDefeated || !this.entities.some((actor) => actor.kind === "enemy")) {
      this.exitAvailable = true;
      view.exitAvailable = true;
    }
    this.publishDelta(upsert, remove, view);
  }

  private player(): GameActor | null {
    if (this.playerId === null) return null;
    return this.entities.find((actor) => actor.id === this.playerId) ?? null;
  }

  private tileAt(x: number, y: number): string | undefined {
    const row = this.rows?.[y];
    if (row === undefined || x < 0 || x >= row.length) return undefined;
    return row.charAt(x);
  }

  private blocked(x: number, y: number, movingId: number): boolean {
    const tile = this.tileAt(x, y);
    if (tile === undefined || tile === "#") return true;
    return this.entities.some((actor) => actor.id !== movingId && actor.x === x && actor.y === y);
  }

  private select(definition: string): void {
    if (this.phase !== "selection" || definition !== "wanderer") return;
    this.clearView();
    this.phase = "running";
    this.runId = this.nextRunId++;
    this.floorId = 1;
    this.rows = [...FLOOR_ONE];
    this.playerId = 1;
    this.nextEntityId = 3;
    this.entities = [
      { id: 1, kind: "player", boss: false, definition: "wanderer", x: 1, y: 1, hp: 10 },
      { id: 2, kind: "enemy", boss: false, definition: "sentinel", x: 3, y: 1, hp: 5 },
    ];
    this.weapons = LOADOUT.map((weapon) => ({ ...weapon }));
    this.activeWeaponSlot = 0;
    this.playerHealth = 10;
    // The wanderer is the character with the catalogue ability; vanguard has none.
    this.ability = { definition: "sunder", damage: 2, radius: 2, cooldownTicks: 180 };
    this.ticksUntilAbility = 0;
    this.tick = 1;
    this.publishSnapshot();
  }

  private move(dx: number, dy: number): void {
    if (this.phase !== "running") return;
    if (Math.abs(dx) + Math.abs(dy) !== 1) return;
    const player = this.player();
    if (!player) return;
    const ticks = this.advanceTicks();
    const x = player.x + dx;
    const y = player.y + dy;
    if (this.blocked(x, y, player.id)) {
      this.publishDelta([], [], ticks);
      return;
    }
    player.x = x;
    player.y = y;
    this.publishDelta([{ ...player }], [], ticks);
  }

  private attack(dx: number, dy: number): void {
    if (this.phase !== "running") return;
    if (Math.abs(dx) + Math.abs(dy) !== 1) return;
    const weapon = this.weapons.find((entry) => entry.slot === this.activeWeaponSlot);
    const player = this.player();
    if (!weapon || !player) return;

    const ticks = this.advanceTicks();
    this.ticksUntilAttack = weapon.cooldownTicks;
    ticks.ticksUntilAttack = this.ticksUntilAttack;

    let target: GameActor | null = null;
    for (let step = 1; step <= weapon.range; step += 1) {
      const x = player.x + dx * step;
      const y = player.y + dy * step;
      const tile = this.tileAt(x, y);
      if (tile === undefined || tile === "#") break;
      const occupant = this.entities.find((actor) => actor.id !== player.id && actor.x === x && actor.y === y);
      if (occupant) {
        target = occupant;
        break;
      }
    }

    if (!target) {
      this.publishDelta([], [], ticks);
      return;
    }

    target.hp = Math.max(0, target.hp - weapon.damage);
    const defeated = target.hp === 0;
    let upsert: GameActor[] = [];
    const remove: number[] = [];
    if (defeated) {
      const wasBoss = target.boss === true;
      remove.push(target.id);
      this.entities = this.entities.filter((actor) => actor.id !== target.id);
      if (wasBoss && this.floorId === 2) {
        this.phase = "victory";
        this.exitAvailable = false;
        this.publishSnapshot();
        return;
      }
      if (wasBoss || !this.entities.some((actor) => actor.kind === "enemy")) {
        this.exitAvailable = true;
      }
    } else {
      upsert = [{ ...target }];
    }
    this.publishDelta(upsert, remove, { ...ticks, exitAvailable: this.exitAvailable });
  }

  private selectWeapon(slot: number): void {
    if (this.phase !== "running") return;
    if (!this.weapons.some((weapon) => weapon.slot === slot)) return;
    this.activeWeaponSlot = slot;
    this.publishDelta([], [], { activeWeaponSlot: slot });
  }

  /** The stand-in owns only this slice's offers: the other offers are scripted by each test. */
  private buyOffer(offerId: string): void {
    if (this.phase !== "running") return;
    const offer = this.shopOffers?.find((entry) => entry.id === offerId);
    if (!offer) return;
    if ((this.coins ?? 0) < offer.price) return;

    // A passive is appended once and needs no weapon slot; the owned definition is the whole
    // once-per-run authority, so a rebuy is refused before an item id is allocated.
    if (offerId === FOCUSING_LENS.definition) {
      if (this.acquiredPassives?.some(
        (passive) => passive.definition === FOCUSING_LENS.definition)) return;
      this.acquiredPassives = [
        ...(this.acquiredPassives ?? []),
        { itemId: this.nextItemId, definition: FOCUSING_LENS.definition },
      ];
      this.nextItemId += 1;
      this.coins = (this.coins ?? 0) - offer.price;
      this.shopOffers = this.shopOffers?.filter((entry) => entry.id !== offer.id);
      this.tick += 3;
      this.publishDelta([], [], {
        acquiredPassives: this.acquiredPassives.map((passive) => ({ ...passive })),
        coins: this.coins,
        shopOffers: (this.shopOffers ?? []).map((entry) => ({ ...entry })),
      });
      return;
    }

    const slot = this.activeWeaponSlot;
    if (!this.weapons.some((weapon) => weapon.slot === slot)) return;

    let replacement: Weapon;
    if (offerId === ASHEN_EDGE.definition) {
      // The once-per-run authority is the loadout itself: one ashen_edge can never be owned.
      if (this.weapons.some((weapon) => weapon.definition === ASHEN_EDGE.definition)) return;
      // Allocate the identity first, then roll once from the run seed and that identity.
      const itemId = this.nextItemId;
      const index = Number(lootRoll(this.seed, itemId) % BigInt(ASHEN_EDGE.rollPool.length));
      replacement = {
        slot,
        itemId,
        definition: ASHEN_EDGE.definition,
        kind: ASHEN_EDGE.kind,
        damage: ASHEN_EDGE.damage,
        range: ASHEN_EDGE.range,
        cooldownTicks: ASHEN_EDGE.cooldownTicks,
        modifiers: [ASHEN_EDGE.rollPool[index] ?? ASHEN_EDGE.rollPool[0]],
      };
    } else if (offerId === EMBER_STAFF.definition) {
      if (this.weapons.some((weapon) => weapon.definition === EMBER_STAFF.definition)) return;
      // No roll: the catalogue stats are fixed, so the purchase has nothing to preview.
      replacement = {
        slot,
        itemId: this.nextItemId,
        definition: EMBER_STAFF.definition,
        kind: EMBER_STAFF.kind,
        magic: EMBER_STAFF.magic,
        damage: EMBER_STAFF.damage,
        range: EMBER_STAFF.range,
        cooldownTicks: EMBER_STAFF.cooldownTicks,
        modifiers: [],
      };
    } else {
      return;
    }
    this.weapons = this.weapons.map((weapon) => (weapon.slot === slot ? replacement : weapon));
    this.nextItemId += 1;
    this.coins = (this.coins ?? 0) - offer.price;
    this.shopOffers = this.shopOffers?.filter((entry) => entry.id !== offer.id);
    this.tick += 3;
    // The changed weapons array is the complete authoritative list, never a patch of one slot.
    this.publishDelta([], [], {
      weapons: this.weapons.map((weapon) => ({ ...weapon, modifiers: [...(weapon.modifiers ?? [])] })),
      coins: this.coins,
      shopOffers: (this.shopOffers ?? []).map((entry) => ({ ...entry })),
    });
  }

  private advance(): void {
    if (this.phase !== "running" || !this.exitAvailable) return;
    if (this.floorId === 1) {
      this.installSecondFloor();
      this.publishSnapshot();
      return;
    }
    this.phase = "victory";
    this.publishSnapshot();
  }

  private installSecondFloor(): void {
    this.floorId = 2;
    this.rows = [...FLOOR_TWO];
    this.tick += 3;
    this.ticksUntilAttack = 0;
    // A floor transition clears the ability cooldown, exactly like the engine.
    this.ticksUntilAbility = 0;
    this.exitAvailable = false;
    this.entities = [
      {
        id: this.playerId ?? 1,
        kind: "player",
        boss: false,
        definition: "wanderer",
        x: 1,
        y: 1,
        hp: this.playerHealth,
      },
      { id: this.nextEntityId++, kind: "enemy", boss: true, definition: "warden", x: 5, y: 1, hp: 12 },
      { id: this.nextEntityId++, kind: "enemy", boss: false, definition: "sentinel", x: 8, y: 5, hp: 5 },
    ];
  }
}

/** Handshake, resync and command dispatch shared by the demo host and the test peer. */
export function dispatch(sim: HostSim, message: GameClientMessage): "ok" | "unsupported" {
  switch (message.type) {
    case "hello":
      if (message.version !== SIM_VERSION) return "unsupported";
      sim.newSession();
      sim.publishSnapshot();
      return "ok";
    case "resync":
      if (message.session === sim.session) sim.publishSnapshot();
      return "ok";
    case "command":
      sim.handleCommand(message.session, message.runId, message.seq, message.intent);
      return "ok";
  }
}
