import type {
  Armor, GameActor, GameClientMessage, GameDelta, GameIntent, GamePhase, GameSnapshot, GameView, ShopOffer,
  Weapon,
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
  { slot: 0, definition: "iron-sword", kind: "melee", damage: 4, range: 1, cooldownTicks: 0 },
  { slot: 1, definition: "short-bow", kind: "ranged", damage: 3, range: 4, cooldownTicks: 6 },
];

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
    this.nextEntityId = 1;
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
      weapons: this.weapons.map((weapon) => ({ ...weapon })),
      activeWeaponSlot: this.activeWeaponSlot,
      playerHealth: this.playerHealth,
      ticksUntilAttack: this.ticksUntilAttack,
      exitAvailable: this.exitAvailable,
    };
    if (this.coins !== undefined) view.coins = this.coins;
    if (this.shopOffers !== undefined) view.shopOffers = this.shopOffers.map((offer) => ({ ...offer }));
    if (this.armor !== undefined) view.armor = this.armor === null ? null : { ...this.armor };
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
    this.tick = 1;
    this.publishSnapshot();
  }

  private move(dx: number, dy: number): void {
    if (this.phase !== "running") return;
    if (Math.abs(dx) + Math.abs(dy) !== 1) return;
    const player = this.player();
    if (!player) return;
    this.tick += 3;
    this.ticksUntilAttack = Math.max(0, this.ticksUntilAttack - 3);
    const x = player.x + dx;
    const y = player.y + dy;
    if (this.blocked(x, y, player.id)) {
      this.publishDelta([], [], { ticksUntilAttack: this.ticksUntilAttack });
      return;
    }
    player.x = x;
    player.y = y;
    this.publishDelta([{ ...player }], [], { ticksUntilAttack: this.ticksUntilAttack });
  }

  private attack(dx: number, dy: number): void {
    if (this.phase !== "running") return;
    if (Math.abs(dx) + Math.abs(dy) !== 1) return;
    const weapon = this.weapons.find((entry) => entry.slot === this.activeWeaponSlot);
    const player = this.player();
    if (!weapon || !player) return;

    this.tick += 3;
    this.ticksUntilAttack = weapon.cooldownTicks;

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
      this.publishDelta([], [], { ticksUntilAttack: this.ticksUntilAttack });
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
    this.publishDelta(upsert, remove, {
      ticksUntilAttack: this.ticksUntilAttack,
      exitAvailable: this.exitAvailable,
    });
  }

  private selectWeapon(slot: number): void {
    if (this.phase !== "running") return;
    if (!this.weapons.some((weapon) => weapon.slot === slot)) return;
    this.activeWeaponSlot = slot;
    this.publishDelta([], [], { activeWeaponSlot: slot });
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
