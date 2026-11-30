// Expedition against the real engine. The spec starts dcdc_host.exe on its own port, plays
// the published run through the browser client with keyboard input only, and fails unless the
// victory screen appears. Every position, hit and phase comes from the engine: the spec reads
// the page's own socket and presses keys, nothing else.
//
// The walk is the reference one from engine/HOST.md: hold the direction toward the floor
// boss, kill whatever blocks the step, take the exit when it opens. It never waits for a
// "safe" moment, because a slower walker is simply a bigger target.
//
// The second route covers the permanent-progression behavior in docs/architecture.md:
// a victory earned by a host started with --profile is committed to that SQLite file, the
// host process is stopped and started again on the same file, and the next run's first
// blade hit must remove one more health because the committed victory grants `vigor`.
//
// The third route covers the run economy: every defeat observed on the wire must be paid
// once (2 for an enemy, 5 for a boss), the shop must open with the exit, the sharpen offer
// must cost 5 and add exactly one point to the next hit, the balance and the remaining offers
// must survive a reconnect inside the shop window, and the balance must carry to the next
// floor while the shop stays empty there.
//
// The fourth route runs the same host with `--floors 5`: five generated floors from character
// selection to the victory screen, buying at each of the four real shop windows, with a walk
// budget that scales with the longer route rather than with retries. It buys at each of the four
// real shop windows and keeps the reference walk's own combat: Sunder whenever it is ready plus
// ranged shots while it closes. Because it starts with
// `--profile`, the same host restarts on the profile its victory wrote and the next run's first
// boss hit must remove exactly one more health: the one vigor level a five-floor victory grants.
// That route also covers the floor five final encounter end to end, from the wire the page
// receives: killing the warden leaves the run running with the exit shut and publishes one
// distinct `warden_ascendant` boss (its own entity id, catalogue health and HUD name), no
// publication shows victory while it lives, and the victory only follows its death.
//
// The fifth route covers the run-long `hit_echo` acquisition: the first boss's own five coins buy
// the clearly labelled offer, the offer is withdrawn for the rest of the run, the purchase and the
// installed effect survive both a reconnect and the floor change, and the next blade hit removes
// exactly one more health than the run's own control.
//
// The sixth route covers the body armor: an unarmored control hit on the floor-one boss, the
// purchase at its published price once that floor's purse can pay it, the withdrawn offer, the
// new balance, the equipped item in the snapshot and the HUD, a reconnect that keeps the same run,
// floor, balance and item identity, the floor change that keeps the item and adds its one point to
// the next blade hit, the victory, and a new run that starts unarmored again. The route reads the
// item identity the engine publishes instead of assuming a number, because only the shipped
// catalogue makes the vest item three.
//
// The seventh route covers the run's one active ability, `sunder`: the published definition and
// its fixed damage against the same boss the blade control measures, the cooldown that blocks a
// second request, the published countdown that survives a reconnect instead of re-arming, the
// floor change that clears a still-running cooldown, and the new run that starts it ready again.
//
// The eighth route covers the one rolled weapon, `ashen_edge`: an unrolled blade control on the
// floor-one boss (blade 3 + keen_edge 2 = 5), the weapon offer bought at its published price of 6
// with only the boss coins plus one earned enemy, the item identity and the single pool modifier
// the engine publishes, the active slot replaced while the inactive wand is untouched, the roll
// and balance surviving a reconnect and the floor change, and one floor-two boss hit of exactly
// 7 (whetted_edge: 4 + 2 + 1) or 9 (blade_focus: (4 + 2) * 3/2) with no other bonus bought. The
// route's own control hit and coin farming spend health the reference walk does not, so either
// terminal phase is accepted before `Play again`, and the next run must start both items unrolled.
//
// The ninth route covers the one magic weapon, `ember_staff`: the wand in slot 1 is made active and
// its bolt on a full-health sentinel is the control (wand 2 + keen_edge 2 = 4), the blade keeps item 1
// in the other slot while the 6-coin offer replaces the active slot without a roll, the wire keeps
// the closed `ranged` kind and adds `magic: true` with the engine's item identity, and the HUD says
// `magic` for that weapon only. The purchase and the withdrawn offer survive a reconnect, the item
// is carried to floor two, and the first staff bolt on that floor's boss removes exactly 5 (staff 3
// + keen_edge 2) with the ability never used. The route's own control hit and one enemy fight spend
// health the reference walk does not, so either terminal phase is accepted before `Play again`.
//
// The tenth route covers the one purchasable passive, `focusing_lens`: an unmodified blade control
// on the floor-one boss (blade 3 + keen_edge 2 = 5), the 6-coin purchase from real earned coins
// with the offer withdrawn and the engine's run-local item identity, a reconnect that keeps the
// same run and item, the floor change that carries it, one floor-two boss hit of exactly 7
// (floor((3 + 2) * 3/2)) with no other bonus bought, and a new run whose acquired list is empty.

import { spawn, type ChildProcess } from "node:child_process";
import { existsSync, mkdtempSync, rmSync } from "node:fs";
import { connect } from "node:net";
import { tmpdir } from "node:os";
import { delimiter, join } from "node:path";
import { fileURLToPath } from "node:url";
import type { Page } from "@playwright/test";
import {
  applyGameDelta, decodeGameMessage, FINAL_ENCOUNTER_DEFINITION, type GameActor, type GameDelta,
  type GameSnapshot,
} from "../src/game";
import { expect, hud, test } from "./page";

const PORT = Number(process.env.DCDC_EXPEDITION_PORT ?? 8790);
/** Fixed seed for the recorded run; override only to look for a friendlier floor. */
const SEED = Number(process.env.DCDC_EXPEDITION_SEED ?? 2);
const HOST_URL = `ws://127.0.0.1:${PORT}/`;
const EXE = process.env.DCDC_HOST_EXE ?? fileURLToPath(new URL(
  "../../build/host-agent/dcdc_host" + (process.platform === "win32" ? ".exe" : ""), import.meta.url));
const ROOT = fileURLToPath(new URL("../..", import.meta.url));
const MSYS2_BIN = "C:/msys64/mingw64/bin";
const BUDGET_MS = 150_000;
// The five-floor route is 2.5x the two-floor walk, so its budget is 2.5x BUDGET_MS. The extra
// time comes from the route's length, never from a retry.
const FIVE_FLOOR_BUDGET_MS = 375_000;
const FIVE_FLOOR_TIMEOUT_MS = 450_000;
/** Fixed seed for the documented five-floor route (engine/HOST.md). The override exists only
 *  to re-pick a friendly floor; it never changes the character or the catalogue. */
const FIVE_FLOOR_SEED = Number(process.env.DCDC_FIVE_FLOOR_SEED ?? 28);
const PROBE_MS = 60_000;
// The client reconnects with a 500 ms to 4 s backoff, so ten seconds without a published tick
// cannot be a healthy session. Pressing keys at a frozen page would only turn a host failure
// into a misleading "never reached the boss".
const STALL_MS = 10_000;
const KEY = { "1,0": "ArrowRight", "-1,0": "ArrowLeft", "0,1": "ArrowDown", "0,-1": "ArrowUp" } as const;

const built = existsSync(EXE);
const sleep = (ms: number) => new Promise((resolve) => setTimeout(resolve, ms));

function listening(): Promise<boolean> {
  return new Promise((resolve) => {
    const socket = connect({ host: "127.0.0.1", port: PORT });
    let settled = false;
    const settle = (value: boolean) => {
      if (settled) return;
      settled = true;
      socket.destroy();
      resolve(value);
    };
    socket.setTimeout(300, () => settle(false));
    socket.once("connect", () => settle(true));
    socket.once("error", () => settle(false));
  });
}

/** The client's own view, rebuilt from the messages its socket receives. */
class Wire {
  view: GameSnapshot | null = null;
  /** Coins the contract owes for defeats this route has observed: 2 per enemy, 5 per boss. */
  earned = 0;
  private known = new Map<number, boolean>();
  private trackedFloor: number | null = null;

  private ingest(text: string): void {
    const decoded = decodeGameMessage(text);
    if (decoded.kind === "snapshot") this.view = decoded.message as GameSnapshot;
    else if (decoded.kind === "delta" && this.view) {
      this.view = applyGameDelta(this.view, decoded.message as GameDelta) ?? this.view;
    } else {
      return;
    }
    this.track();
  }

  /** Count each actor that leaves the view once, at the contract's own rate. */
  private track(): void {
    const view = this.view;
    if (!view) return;
    if (view.floorId !== this.trackedFloor) {
      // A floor change replaces every actor; nothing on the new floor has been defeated yet.
      this.trackedFloor = view.floorId;
      this.known.clear();
    }
    const present = new Set<number>();
    for (const actor of view.entities) {
      if (actor.id === view.playerId) continue;
      present.add(actor.id);
      if (!this.known.has(actor.id)) this.known.set(actor.id, actor.boss);
    }
    for (const [id, boss] of [...this.known]) {
      if (present.has(id)) continue;
      this.known.delete(id);
      this.earned += boss ? 5 : 2;
    }
  }

  async pull(page: Page): Promise<void> {
    const batch = await page.evaluate(
      () => (window as unknown as { __wire?: string[] }).__wire?.splice(0) ?? [],
    );
    for (const text of batch) this.ingest(text);
  }

  player(): GameActor | null {
    if (!this.view) return null;
    return this.view.entities.find((actor) => actor.id === this.view?.playerId) ?? null;
  }

  enemies(): GameActor[] {
    return this.view ? this.view.entities.filter((actor) => actor.kind === "enemy") : [];
  }

  boss(): GameActor | null {
    return this.enemies().find((actor) => actor.boss) ?? null;
  }

  coins(): number {
    return this.view?.coins ?? 0;
  }

  /** Offer ids the engine publishes right now, in its fixed order. */
  offers(): string[] {
    return (this.view?.shopOffers ?? []).map((offer) => offer.id);
  }
}

/** Regular (non-boss) enemy definitions the wire publishes right now, in published order. */
function regularDefinitions(wire: Wire): string[] {
  return wire.enemies().filter((actor) => !actor.boss).map((actor) => actor.definition);
}

type Vec = { dx: number; dy: number };
const keyFor = (direction: Vec) => KEY[`${direction.dx},${direction.dy}` as keyof typeof KEY];

async function equip(page: Page, wire: Wire, slot: number): Promise<void> {
  // A switch is only real once the engine publishes it, so the wait follows the published slot
  // instead of a fixed number of presses: the walk's own queued keys can delay one press.
  const deadline = Date.now() + 3_000;
  while (Date.now() < deadline) {
    await wire.pull(page);
    if (wire.view?.activeWeaponSlot === slot) return;
    await page.keyboard.press(slot === 0 ? "1" : "2");
    await sleep(60);
  }
  await wire.pull(page);
}

function solid(wire: Wire, x: number, y: number): boolean {
  const rows = wire.view?.floor?.rows ?? [];
  if (y < 0 || y >= rows.length) return true;
  const row = rows[y];
  if (x < 0 || x >= row.length) return true;
  return row[x] === "#";
}

/** Let a diagonal pursuer close the gap instead of exchanging columns every movement tick. */
function canApproach(wire: Wire, target: GameActor): boolean {
  const me = wire.player();
  return me !== null && Math.abs(target.x - me.x) === 1 && Math.abs(target.y - me.y) === 1
    && (!solid(wire, me.x, target.y) || !solid(wire, target.x, me.y));
}

/** Whether `actor` stands on the cardinal ray `direction` from `me`, within `range` tiles, with
 *  no solid tile between the two. The engine's ranged attack uses this same geometry. */
function onRay(wire: Wire, me: GameActor, direction: Vec, actor: GameActor, range: number): boolean {
  const dx = actor.x - me.x;
  const dy = actor.y - me.y;
  if (direction.dx !== 0) {
    if (direction.dx !== Math.sign(dx) || dy !== 0) return false;
  } else if (direction.dy !== Math.sign(dy) || dx !== 0) {
    return false;
  }
  const distance = Math.abs(dx) + Math.abs(dy);
  if (distance < 1 || distance > range) return false;
  for (let step = 1; step < distance; step += 1) {
    if (solid(wire, me.x + direction.dx * step, me.y + direction.dy * step)) return false;
  }
  return true;
}

/** Breadth-first search toward `goal`, optionally ignoring actors so a body on the next
 *  tile becomes something to hit instead of a detour. */
function firstStep(
  wire: Wire,
  goal: (x: number, y: number) => boolean,
  ignoreActors: boolean,
): Vec | null {
  const me = wire.player();
  if (!me) return null;
  const start = `${me.x},${me.y}`;
  const queue: [number, number][] = [[me.x, me.y]];
  const seen = new Set([start]);
  const parent = new Map<string, string>();
  const dirs: [number, number][] = [[1, 0], [-1, 0], [0, 1], [0, -1]];
  const blockedTile = (x: number, y: number) => solid(wire, x, y)
    || (!ignoreActors && wire.view!.entities.some(
      (actor) => actor.id !== wire.view!.playerId && actor.x === x && actor.y === y,
    ));
  while (queue.length > 0) {
    const [x, y] = queue.shift()!;
    if (`${x},${y}` !== start && goal(x, y)) {
      let current = `${x},${y}`;
      let previous = parent.get(current);
      while (previous && previous !== start) {
        current = previous;
        previous = parent.get(current);
      }
      const [cx, cy] = current.split(",").map(Number);
      return { dx: cx - me.x, dy: cy - me.y };
    }
    for (const [dx, dy] of dirs) {
      const nx = x + dx;
      const ny = y + dy;
      const key = `${nx},${ny}`;
      if (seen.has(key) || blockedTile(nx, ny)) continue;
      seen.add(key);
      parent.set(key, `${x},${y}`);
      queue.push([nx, ny]);
    }
  }
  return null;
}

/** Swing at `id` while it stays adjacent, aiming each time in its direction. */
async function swing(page: Page, wire: Wire, id: number, facing: Vec): Promise<Vec> {
  for (let attempt = 0; attempt < 80; attempt += 1) {
    await wire.pull(page);
    const target = wire.view?.entities.find((actor) => actor.id === id);
    const me = wire.player();
    if (!target || !me) return facing;
    const dx = target.x - me.x;
    const dy = target.y - me.y;
    if (Math.abs(dx) + Math.abs(dy) !== 1) return facing;
    const direction = { dx, dy };
    if (facing.dx !== direction.dx || facing.dy !== direction.dy) {
      await page.keyboard.press(keyFor(direction));
      facing = direction;
    }
    // The client drops a swing the engine cannot take yet, so pressing every loop lands
    // the next hit on the first tick the cooldown allows instead of one publication later.
    await page.keyboard.press("Space");
    await sleep(10);
  }
  return facing;
}

type Strike = { facing: Vec; damage: number | null };

/** Land exactly one hit on `id` while it stays adjacent, returning the health that hit removed
 *  and the direction used. The press waits for the engine's published cooldown, so the swing it
 *  measures is one the engine can take; a press that resolves nothing is repeated only while the
 *  target is still adjacent, never after health has already been removed. */
async function strike(page: Page, wire: Wire, id: number, facing: Vec): Promise<Strike> {
  const deadline = Date.now() + 5_000;
  while (Date.now() < deadline) {
    await wire.pull(page);
    const me = wire.player();
    const target = wire.view?.entities.find((actor) => actor.id === id);
    if (!me || !target) return { facing, damage: null };
    const dx = target.x - me.x;
    const dy = target.y - me.y;
    if (Math.abs(dx) + Math.abs(dy) !== 1) return { facing, damage: null };
    if (facing.dx !== dx || facing.dy !== dy) {
      // The client attacks in the last direction it moved, so a press toward the target is what
      // aims the swing; the occupied tile still blocks the step.
      await page.keyboard.press(keyFor({ dx, dy }));
      facing = { dx, dy };
      await sleep(10);
      continue;
    }
    if ((wire.view?.ticksUntilAttack ?? 0) > 0) {
      await sleep(15);
      continue;
    }
    const before = target.hp;
    await page.keyboard.press("Space");
    for (let poll = 0; poll < 50; poll += 1) {
      await sleep(20);
      await wire.pull(page);
      const after = wire.view?.entities.find((actor) => actor.id === id);
      if (!after || after.hp < before) return { facing, damage: before - (after?.hp ?? 0) };
      const now = wire.player();
      if (!now || Math.abs(after.x - now.x) + Math.abs(after.y - now.y) !== 1) break;
    }
  }
  return { facing, damage: null };
}

/** Press the ability key once and return the health the resolved use removed from `id`. The
 *  press happens only when the published view says the ability is ready, so a returned number
 *  is a real engine resolution; `null` means the use did not land inside the wait. */
async function abilityHit(page: Page, wire: Wire, id: number): Promise<number | null> {
  await wire.pull(page);
  const target = wire.view?.entities.find((actor) => actor.id === id);
  if (!target || (wire.view?.ticksUntilAbility ?? 0) > 0) return null;
  const before = target.hp;
  await page.keyboard.press("e");
  for (let poll = 0; poll < 60; poll += 1) {
    await sleep(20);
    await wire.pull(page);
    const after = wire.view?.entities.find((actor) => actor.id === id);
    if (!after) return before;
    if (after.hp < before) return before - after.hp;
  }
  return null;
}

type Played = {
  phase: GameSnapshot["phase"] | undefined;
  floorId: number | null | undefined;
  health: number | undefined;
  bossAlive: boolean;
  /** Health removed by the first strike this walk landed on a floor boss; null if none landed. */
  firstBossHit: number | null;
  tick: number | undefined;
};

type PlayOptions = {
  /** Wall-clock walk budget; the two-floor routes keep the shared default. */
  budgetMs?: number;
  /** Weapon slot the walk keeps active for combat; the reference walk uses slot 0 (the blade). */
  slot?: number;
  /** Slot switched to for the measured first boss strike only; defaults to `slot`, so a route
   *  can measure a bought weapon without fighting the whole floor with it. */
  measureSlot?: number;
  /** Run once per shop window, before the route takes that floor's exit. */
  shop?: (floor: number) => Promise<void>;
  /** Called once with the first publication of each floor the walk reaches. */
  onFloor?: (floor: number) => void;
  /** Awaited once per authoritative publication, before the walk decides from it. A route uses
   *  this to sample the engine's own boss chain without pressing a key of its own. */
  onView?: (wire: Wire) => Promise<void>;
  /** Stop trading health for speed: spend the ability whenever it is ready and fire the ranged
   *  slot down the axis the walk is already holding. The measurement routes keep the plain walk. */
  fight?: boolean;
};

/** Play until the run reaches a terminal phase, holding the route to the floor boss. */
async function play(page: Page, wire: Wire, options: PlayOptions = {}): Promise<Played> {
  const deadline = Date.now() + (options.budgetMs ?? BUDGET_MS);
  const slot = options.slot ?? 0;
  const measureSlot = options.measureSlot ?? slot;
  let seen = "";
  let facing: Vec = { dx: 1, dy: 0 };
  let held: string | null = null;
  const release = async () => {
    if (held === null) return;
    await page.keyboard.up(held);
    held = null;
  };

  let firstStrike: number | null = null;
  let session: number | null = null;
  const observedFloors = new Set<number>();
  let lastTick = -1;
  let stuckSince = Date.now();
  // The publication a positional decision was last made from. The host publishes every third
  // tick, so the loop can run three times on one view; turning keys or swinging twice from it
  // acts on positions the engine has already left and costs both movement and health.
  let decisionTick = -1;

  while (Date.now() < deadline) {
    await wire.pull(page);
    const view = wire.view;
    if (!view) {
      await sleep(30);
      continue;
    }
    // A new session means the host cleared the held direction. Forget the local key and press
    // it again on the next step, or the walker holds a key the engine no longer remembers.
    if (view.session !== session) {
      if (session !== null) await release();
      session = view.session;
      lastTick = view.tick;
      stuckSince = Date.now();
    }
    const me = wire.player();
    const state = `floor ${view.floorId} hp ${view.playerHealth} enemies ${wire.enemies().length} boss hp ${wire.boss()?.hp ?? "-"} exit ${view.exitAvailable}`;
    if (state !== seen) {
      console.log(`[walk] ${state} at ${me ? `${me.x},${me.y}` : "?"} tick ${view.tick}`);
      seen = state;
    }
    if (view.phase === "victory" || view.phase === "defeat") break;
    if (typeof view.floorId === "number" && !observedFloors.has(view.floorId)) {
      observedFloors.add(view.floorId);
      options.onFloor?.(view.floorId);
    }
    if (view.tick !== lastTick) {
      lastTick = view.tick;
      stuckSince = Date.now();
    } else {
      await assertEnginePublishing(page, stuckSince, lastTick, "the walk to the floor boss");
    }
    if (!me) {
      await sleep(30);
      continue;
    }
    if (view.tick === decisionTick) {
      // Keep the held direction while waiting: the engine keeps stepping it, so the walk only
      // spends the wait it would have spent sleeping, and it never re-decides on this view.
      await sleep(5);
      continue;
    }
    decisionTick = view.tick;
    await options.onView?.(wire);

    if (view.exitAvailable) {
      await release();
      if (options.shop) await options.shop(view.floorId ?? 0);
      await page.keyboard.press("Enter");
      await sleep(250);
      continue;
    }

    const enemies = wire.enemies();
    if (enemies.length === 0) {
      await sleep(40);
      continue;
    }
    if (options.fight && view.ability && (view.ticksUntilAbility ?? 0) === 0
      && enemies.some((actor) =>
        Math.abs(actor.x - me.x) + Math.abs(actor.y - me.y) <= view.ability!.radius)) {
      // The ability has its own cadence and its own fixed damage, so a hit inside its radius is
      // free damage that never delays a weapon swing. The gentler wait keeps the walk intact if
      // the page has not rendered the button yet; the key itself is the same one a player uses.
      await page.keyboard.press("e");
    }

    // The boss opens the exit, so it is the destination; the nearest enemy is the fallback
    // when no route to the boss exists.
    const boss = enemies.find((actor) => actor.boss);
    const nearest = [...enemies].sort(
      (a, b) => Math.abs(a.x - me.x) + Math.abs(a.y - me.y) - Math.abs(b.x - me.x) - Math.abs(b.y - me.y),
    )[0];
    const adjacent = [boss, nearest].find(actor =>
      actor && Math.abs(actor.x - me.x) + Math.abs(actor.y - me.y) === 1);
    if (adjacent) {
      await release();
      await equip(page, wire, slot);
      // The first strike this walk lands on a floor boss is the damage measurement: the walk has
      // to reach and kill that boss anyway, so measuring adds no detour and no extra combat.
      if (adjacent.boss && firstStrike === null) {
        if (measureSlot !== slot) {
          await equip(page, wire, measureSlot);
          await wire.pull(page);
          if (wire.view?.activeWeaponSlot !== measureSlot) {
            throw new Error(`the walk could not select slot ${measureSlot} for the measurement`);
          }
        }
        const measured = await strike(page, wire, adjacent.id, facing);
        facing = measured.facing;
        if (measured.damage !== null) {
          firstStrike = measured.damage;
          console.log(`[walk] first boss strike removed ${firstStrike} health`);
        }
        if (measureSlot !== slot) await equip(page, wire, slot);
      } else {
        facing = await swing(page, wire, adjacent.id, facing);
      }
      continue;
    }
    const goalFor = (actor: GameActor) => (x: number, y: number) =>
      Math.abs(x - actor.x) + Math.abs(y - actor.y) === 1;
    // Actors do not block the search: a body on the next tile is hit, not walked around.
    const target = boss ?? nearest;
    if (canApproach(wire, target)) {
      await release();
      // A diagonal target can close the gap by itself, but standing still while it decides
      // lets every chaser land a free hit and delays the first swing. Take the cardinal step
      // toward it when the floor allows one, so the next publication starts a real swing.
      const toward = [
        { dx: Math.sign(target.x - me.x), dy: 0 },
        { dx: 0, dy: Math.sign(target.y - me.y) },
      ].find((step) => !solid(wire, me.x + step.dx, me.y + step.dy));
      if (toward) {
        await page.keyboard.press(keyFor(toward));
        facing = toward;
      }
      await sleep(15);
      continue;
    }
    let route = firstStep(wire, goalFor(target), true);
    if (!route && boss) route = firstStep(wire, goalFor(nearest), true);
    if (!route) {
      await release();
      await sleep(40);
      continue;
    }

    const ahead = { x: me.x + route.dx, y: me.y + route.dy };
    const blocker = enemies.find((actor) => actor.x === ahead.x && actor.y === ahead.y);
    if (blocker) {
      await release();
      await equip(page, wire, slot);
      facing = await swing(page, wire, blocker.id, facing);
      continue;
    }

    const key = keyFor(route);
    if (held !== key) {
      await release();
      await page.keyboard.down(key);
      held = key;
    }
    // Holding the key keeps the engine stepping every movement tick; only the direction
    // changes wake the loop, so the tile rate stays at the engine's own cadence.
    facing = route;
    if (options.fight && enemies.some((actor) => onRay(wire, me, route, actor, 4))) {
      // A body on the axis the walk already faces is in ranged reach: switch to the ranged slot
      // and fire without leaving the route. The swing key is pressed every decision cycle because
      // the published cooldown is one publication old; the page refuses a press it knows is early,
      // so repeats cost nothing and let the engine take the shot on the first tick it allows.
      if (wire.view?.activeWeaponSlot !== 1) await equip(page, wire, 1);
      await page.keyboard.press("Space");
    }
    await sleep(15);
  }

  await release();
  return {
    phase: wire.view?.phase,
    floorId: wire.view?.floorId,
    health: wire.view?.playerHealth,
    bossAlive: wire.enemies().some((actor) => actor.boss),
    firstBossHit: firstStrike,
    tick: wire.view?.tick,
  };
}

/** Walk to the floor boss with the weapon in `slot` (the blade by default), land exactly one strike
 *  with `measureSlot` (the same weapon unless a route measures another) and return the health that
 *  strike removed. The walk kills blockers like the shared route does, so the probe spends no more
 *  combat than `play` already would; only the first hit on the boss is measured, and the rest of the
 *  fight stays with `play`. */
async function firstBossHit(
  page: Page, wire: Wire, slot = 0, measureSlot = slot,
  pick: (wire: Wire) => GameActor | null = (current) => current.boss(),
): Promise<number> {
  const deadline = Date.now() + PROBE_MS;
  let facing: Vec = { dx: 1, dy: 0 };
  let held: string | null = null;
  let session: number | null = null;
  let lastTick = -1;
  let stuckSince = Date.now();
  const release = async () => {
    if (held === null) return;
    await page.keyboard.up(held);
    held = null;
  };

  let decisionTick = -1;

  while (Date.now() < deadline) {
    await wire.pull(page);
    const view = wire.view;
    if (!view) {
      await sleep(30);
      continue;
    }
    // Same rule as the walk: a reconnected session starts without the held direction.
    if (view.session !== session) {
      if (session !== null) await release();
      session = view.session;
      lastTick = view.tick;
      stuckSince = Date.now();
    }
    if (view.phase !== "running") {
      throw new Error(`probe: the run ended as ${view.phase} before the boss was reached`);
    }
    if (view.tick !== lastTick) {
      lastTick = view.tick;
      stuckSince = Date.now();
    } else {
      await assertEnginePublishing(page, stuckSince, lastTick, "the probe to the floor boss");
    }
    const me = wire.player();
    const boss = pick(wire);
    if (!me || !boss) throw new Error("probe: the measured target is not published");
    // The shared walk's rule: one positional decision per authoritative publication.
    if (view.tick === decisionTick) {
      await sleep(5);
      continue;
    }
    decisionTick = view.tick;

    if (Math.abs(boss.x - me.x) + Math.abs(boss.y - me.y) === 1) {
      await release();
      await equip(page, wire, measureSlot);
      if (measureSlot !== slot) {
        await wire.pull(page);
        if (wire.view?.activeWeaponSlot !== measureSlot) {
          throw new Error(`the probe could not select slot ${measureSlot} for the measurement`);
        }
      }
      const before = boss.hp;
      const measured = await strike(page, wire, boss.id, facing);
      facing = measured.facing;
      if (measured.damage !== null) {
        console.log(`[probe] boss ${before} -> ${before - measured.damage} hp`);
        return measured.damage;
      }
      // The boss stepped away before the swing resolved; walk up to it again.
      continue;
    }

    if (canApproach(wire, boss)) {
      await release();
      await sleep(15);
      continue;
    }
    const route = firstStep(
      wire,
      (x, y) => Math.abs(x - boss.x) + Math.abs(y - boss.y) === 1,
      true,
    );
    if (!route) {
      await release();
      await sleep(40);
      continue;
    }
    const ahead = { x: me.x + route.dx, y: me.y + route.dy };
    const blocker = wire.enemies().find((actor) => actor.x === ahead.x && actor.y === ahead.y);
    if (blocker) {
      await release();
      await equip(page, wire, slot);
      facing = await swing(page, wire, blocker.id, facing);
      continue;
    }
    const key = keyFor(route);
    if (held !== key) {
      await release();
      await page.keyboard.down(key);
      held = key;
    }
    facing = route;
    await sleep(15);
  }

  await release();
  throw new Error("probe: never reached the floor boss");
}

/** Fight non-boss enemies until the purse covers `goal`. The floor-one boss pays five coins,
 *  which is one short of the vest's price, so the route has to earn the difference on the same
 *  floor instead of assuming a richer purse. The exit stays open while this runs, so the pinned
 *  shop window is unaffected. */
async function earnCoins(page: Page, wire: Wire, goal: number): Promise<void> {
  const deadline = Date.now() + PROBE_MS;
  let facing: Vec = { dx: 1, dy: 0 };
  let held: string | null = null;
  const release = async () => {
    if (held === null) return;
    await page.keyboard.up(held);
    held = null;
  };

  let decisionTick = -1;

  while (Date.now() < deadline) {
    await wire.pull(page);
    if (wire.coins() >= goal) break;
    const me = wire.player();
    if (!me) {
      await sleep(30);
      continue;
    }
    // One positional decision per publication, as in the shared walk.
    if (wire.view?.tick === decisionTick) {
      await sleep(5);
      continue;
    }
    decisionTick = wire.view?.tick ?? -1;
    const foes = wire.enemies()
      .filter((actor) => !actor.boss)
      .sort((a, b) => Math.abs(a.x - me.x) + Math.abs(a.y - me.y)
        - Math.abs(b.x - me.x) - Math.abs(b.y - me.y));
    const target = foes[0];
    if (!target) {
      await release();
      return;
    }
    if (Math.abs(target.x - me.x) + Math.abs(target.y - me.y) === 1) {
      await release();
      facing = await swing(page, wire, target.id, facing);
      continue;
    }
    const route = firstStep(
      wire,
      (x, y) => Math.abs(x - target.x) + Math.abs(y - target.y) === 1,
      true,
    );
    if (!route) {
      await release();
      await sleep(40);
      continue;
    }
    const ahead = { x: me.x + route.dx, y: me.y + route.dy };
    const blocker = wire.enemies().find((actor) => actor.x === ahead.x && actor.y === ahead.y);
    if (blocker) {
      await release();
      facing = await swing(page, wire, blocker.id, facing);
      continue;
    }
    const key = keyFor(route);
    if (held !== key) {
      await release();
      await page.keyboard.down(key);
      held = key;
    }
    facing = route;
    await sleep(15);
  }

  await release();
}

let host: ChildProcess | null = null;
let hostLog = "";

async function startHost(extra: readonly string[] = []): Promise<void> {
  hostLog = "";
  host = spawn(
    EXE,
    [
      "--content", "data", "--scenario", "expedition", "--seed", String(SEED),
      ...extra, "--port", String(PORT),
    ],
    {
      cwd: ROOT,
      env: { ...process.env, PATH: `${MSYS2_BIN}${delimiter}${process.env.PATH ?? ""}` },
      stdio: ["ignore", "pipe", "pipe"],
    },
  );
  host.stdout?.setEncoding("utf8");
  host.stderr?.setEncoding("utf8");
  host.stdout?.on("data", (chunk: string) => { hostLog += chunk; });
  host.stderr?.on("data", (chunk: string) => { hostLog += chunk; });
  const deadline = Date.now() + 10_000;
  while (Date.now() < deadline) {
    if (await listening()) return;
    await sleep(100);
  }
  throw new Error(`dcdc_host did not listen on ${HOST_URL}:\n${hostLog}`);
}

/** Stop the host and wait for the process to leave, so a restart can own the port and the
 *  profile file again. */
async function stopHost(): Promise<void> {
  const stopping = host;
  host = null;
  if (!stopping || stopping.exitCode !== null || stopping.signalCode !== null) return;
  const exited = new Promise<void>((resolve) => stopping.once("exit", () => resolve()));
  stopping.kill();
  const forceStop = setTimeout(() => stopping.kill("SIGKILL"), 5000);
  try {
    await exited;
  } finally {
    clearTimeout(forceStop);
  }
}

/** Read the HUD connection status without letting a missing HUD hide the real failure. */
async function currentStatus(page: Page): Promise<string> {
  try {
    return (await hud(page, "status").textContent({ timeout: 1_000 }))?.trim() ?? "";
  } catch {
    return "unavailable";
  }
}

/** How the spawned host ended, or an empty string while it is still running. */
function hostExitDescription(): string {
  if (!host) return ", host not running";
  if (host.exitCode !== null) return `, host exited with code ${host.exitCode}`;
  if (host.signalCode !== null) return `, host killed by ${host.signalCode}`;
  return "";
}

/** Fail with the evidence when the engine stops publishing. A live session publishes every
 *  third tick and the client's reconnect backoff caps at 4 s, so a frozen view is a failure of
 *  the host or the link, not a slow walk. The budget is unchanged; the host output and the
 *  page status replace the misleading "never reached the boss" that a blind loop produces. */
async function assertEnginePublishing(
  page: Page, stuckSince: number, lastTick: number, where: string,
): Promise<void> {
  const stalled = Date.now() - stuckSince;
  if (stalled < STALL_MS) return;
  const status = await currentStatus(page);
  throw new Error(
    `${where}: the engine published nothing for ${stalled} ms (last tick ${lastTick}, ` +
    `page status "${status}"${hostExitDescription()})\n` +
    `${hostLog.trim() || "(the host printed nothing)"}`,
  );
}

/** Record only the game socket: the Vite dev client opens its own WebSocket for HMR. */
async function recordWire(page: Page): Promise<void> {
  await page.addInitScript((gameHost: string) => {
    const Native = window.WebSocket;
    const wire: string[] = [];
    const sockets: WebSocket[] = [];
    (window as unknown as { __wire: string[] }).__wire = wire;
    (window as unknown as { __gameSockets: WebSocket[] }).__gameSockets = sockets;
    class Tracked extends Native {
      constructor(...args: ConstructorParameters<typeof Native>) {
        super(...args);
        if (!String(args[0]).startsWith(gameHost)) return;
        // Keep the live socket so a check can interrupt the transport exactly as a flaky link
        // would; the client has to recover on the same run by itself.
        sockets.push(this);
        this.addEventListener("message", (event) => wire.push(String(event.data)));
      }
    }
    (window as unknown as { WebSocket: unknown }).WebSocket = Tracked;
  }, HOST_URL);
}

/** Close the page's live game socket and leave recovery to the client. */
async function dropGameSocket(page: Page): Promise<void> {
  const closed = await page.evaluate(() => {
    const sockets = (window as unknown as { __gameSockets?: WebSocket[] }).__gameSockets;
    const socket = sockets?.[sockets.length - 1];
    if (!socket || socket.readyState === WebSocket.CLOSED) return false;
    socket.close();
    return true;
  });
  expect(closed, "the page must hold an open game socket to interrupt").toBe(true);
}

async function openExpedition(page: Page): Promise<void> {
  await page.goto(`/?ws=${encodeURIComponent(HOST_URL)}`);
  await expect(hud(page, "status")).toHaveText("Connected", { timeout: 20_000 });
  await expect(hud(page, "phase")).toHaveText("Selection", { timeout: 20_000 });
}

async function chooseWanderer(page: Page): Promise<void> {
  await page.locator('#screen button[data-character="wanderer"]').click();
  await expect(hud(page, "phase")).toHaveText("Running", { timeout: 20_000 });
}

test.describe("expedition against the real engine", () => {
  // The walk presses keys on a wall clock, so its timing varies between runs. Each test gets a
  // fresh host with the same seed, which keeps the check repeatable.
  test.beforeEach(async () => {
    test.skip(!built, `No host binary at ${EXE}. Build it first; see engine/HOST.md.`);
  });

  test.afterEach(async () => {
    await stopHost();
  });

  test("plays both floors to the victory screen", async ({ page }) => {
    test.setTimeout(180_000);
    await startHost();
    const errors: string[] = [];
    page.on("pageerror", (error) => errors.push(String(error)));
    await recordWire(page);

    await openExpedition(page);
    await chooseWanderer(page);

    const wire = new Wire();
    // The reference route fights: Sunder whenever it is ready and ranged shots while it closes.
    // It used to walk past every enemy it did not have to kill and pay for that with health.
    const played = await play(page, wire, { fight: true });

    expect(played.floorId, `reached floor ${played.floorId} at ${played.health} HP, tick ${played.tick}`).toBe(2);
    expect(played.health, "the walker must survive").toBeGreaterThan(0);
    expect(played.phase, `the run ended as ${played.phase} on floor ${played.floorId}`).toBe("victory");
    expect(played.bossAlive, "the floor-two boss must be dead").toBe(false);

    await expect(hud(page, "phase")).toHaveText("Victory");
    await expect(page.locator("#screen")).toBeVisible();
    await expect(hud(page, "screen-title")).toHaveText("Victory");
    await expect(hud(page, "floor")).toHaveText("2");
    await page.getByRole("button", { name: "Play again" }).click();
    await expect(hud(page, "phase")).toHaveText("Selection");
    await page.locator('#screen button[data-character="wanderer"]').click();
    await expect(hud(page, "run")).toHaveText("2");
    expect(errors).toEqual([]);
  });

  test("pays coins for defeats and buys the floor-one shop's sharpen", async ({ page }) => {
    test.setTimeout(240_000);
    await startHost();
    const errors: string[] = [];
    page.on("pageerror", (error) => errors.push(String(error)));
    await recordWire(page);

    await openExpedition(page);
    await chooseWanderer(page);

    const wire = new Wire();
    await wire.pull(page);
    expect(wire.view?.coins, "a run starts with an empty purse").toBe(0);
    expect(wire.offers(), "the shop is shut before the first boss").toEqual([]);

    // The first blade hit on the floor-one boss is the control for the floor-two hit.
    const plainHit = await firstBossHit(page, wire);
    const boss = wire.boss();
    if (!boss) throw new Error("the floor-one boss left before the shop could open");
    await swing(page, wire, boss.id, { dx: 1, dy: 0 });

    // The boss death opens the exit and the shop in the same publication.
    await expect(hud(page, "exit")).toHaveText(/Open/);
    const sharpen = page.getByRole("button", { name: /sharpen/i });
    const bandage = page.getByRole("button", { name: /bandage/i });
    await expect(sharpen).toBeVisible();
    // Every defeat the wire observed must be paid exactly once; the expectation is evaluated
    // against the same accumulated count instead of a snapshot taken before the poll.
    await expect.poll(async () => { await wire.pull(page); return wire.coins() === wire.earned; })
      .toBe(true);
    const coinsAtShop = wire.coins();
    expect(coinsAtShop, "the floor-one defeats must pay their coins").toBeGreaterThanOrEqual(5);
    await expect(hud(page, "coins")).toHaveText(String(coinsAtShop));

    // Availability follows health; affordability never hides an offer.
    const missing = 10 - (wire.player()?.hp ?? 10);
    if (missing > 0) await expect(bandage).toBeVisible();
    else await expect(bandage).toHaveCount(0);

    await expect(sharpen).toBeEnabled();
    await sharpen.click();
    await expect.poll(async () => { await wire.pull(page); return wire.view?.coins; })
      .toBe(coinsAtShop - 5);
    await expect(sharpen).toHaveCount(0); // each offer is bought once per shop
    if (missing > 0) {
      await expect(bandage).toBeVisible(); // still listed, even without the coins to buy it
      if (wire.coins() < 4) await expect(bandage).toBeDisabled();
    }

    const spent = coinsAtShop - wire.coins();

    // Reconnect inside the shop window. A new session must restore the same run and floor, the
    // already-spent balance and the remaining offers from the server snapshot, and must not
    // resurrect the bought offer. This is the documented recovery path, not a retry of the
    // purchase.
    const beforeReconnect = wire.player();
    const runBefore = wire.view?.runId;
    const floorBefore = wire.view?.floorId;
    const sessionBefore = wire.view?.session;
    await dropGameSocket(page);
    await expect.poll(async () => {
      await wire.pull(page);
      return wire.view !== null && wire.view.session !== sessionBefore;
    }, { timeout: 20_000 }).toBe(true);
    await expect(hud(page, "status")).toHaveText("Connected");
    expect(wire.view?.runId, "the reconnect keeps the run").toBe(runBefore);
    expect(wire.view?.floorId, "the reconnect keeps the floor").toBe(floorBefore);
    expect(wire.coins(), "the reconnect keeps the spent balance").toBe(coinsAtShop - spent);
    await expect(hud(page, "coins")).toHaveText(String(coinsAtShop - spent));
    expect(wire.offers(), "the reconnect keeps only the unbought offers").not.toContain("sharpen");
    await expect(page.getByRole("button", { name: /sharpen/i })).toHaveCount(0);
    // The bandage is offered only while health is missing, exactly as before the reconnect.
    if ((wire.player()?.hp ?? 10) < 10) expect(wire.offers()).toContain("bandage");
    await expect(hud(page, "exit")).toHaveText(/Open/);
    expect(beforeReconnect, "the player must be published before the reconnect").not.toBeNull();
    expect(wire.player()?.x, "the reconnected baseline keeps the player tile")
      .toBe(beforeReconnect?.x);
    expect(wire.player()?.y).toBe(beforeReconnect?.y);

    // Leave floor one: the exit is the same window as the shop.
    const deadline = Date.now() + 20_000;
    while (Date.now() < deadline && wire.view?.floorId === 1) {
      await page.keyboard.press("Enter");
      await sleep(150);
      await wire.pull(page);
    }
    expect(wire.view?.floorId, "the exit leads to floor two").toBe(2);
    expect(wire.coins(), "coins are carried across the floor change").toBe(wire.earned - spent);
    expect(wire.offers(), "the shop is empty outside its window").toEqual([]);
    await expect(page.getByRole("button", { name: /sharpen/i })).toHaveCount(0);

    // With sharpen bought, the next blade hit is worth one more health than the control. The
    // measurement is the first strike the victory walk lands on the floor-two boss, which it
    // has to reach and kill anyway, so the check takes no second detour and no extra combat.
    const played = await play(page, wire);
    expect(played.phase, `the shop run ended as ${played.phase}`).toBe("victory");
    expect(played.firstBossHit, `sharpen changed the hit from ${plainHit} to ${played.firstBossHit}`)
      .toBe(plainHit + 1);
    expect(played.bossAlive, "the floor-two boss must be dead").toBe(false);
    expect(errors).toEqual([]);
  });

  test("buys the floor-one shop's hit echo and carries it to floor two", async ({ page }) => {
    test.setTimeout(240_000);
    await startHost();
    const errors: string[] = [];
    page.on("pageerror", (error) => errors.push(String(error)));
    await recordWire(page);

    await openExpedition(page);
    await chooseWanderer(page);

    const wire = new Wire();
    await wire.pull(page);

    // The first blade hit on the floor-one boss is this run's own control for the echo's point.
    const plainHit = await firstBossHit(page, wire);
    const boss = wire.boss();
    if (!boss) throw new Error("the floor-one boss left before the shop could open");
    await swing(page, wire, boss.id, { dx: 1, dy: 0 });

    // The boss death opens the exit and the shop in the same publication. This route buys only
    // the echo, so the boss's five coins are exactly its price.
    await expect(hud(page, "exit")).toHaveText(/Open/);
    const echo = page.locator('button[data-offer="hit_echo"]');
    await expect(echo).toBeVisible();
    await expect(echo).toBeEnabled();
    // The label is the player-facing contract: what the effect does and what it costs.
    await expect(echo).toContainText("1 extra damage");
    await expect(echo).toHaveAttribute("aria-label", /Hit echo for 5 coins: .*1 extra damage/);

    await expect.poll(async () => { await wire.pull(page); return wire.offers(); })
      .toContain("hit_echo");
    const coinsAtShop = wire.coins();
    expect(coinsAtShop, "the floor-one boss must pay the echo's price").toBeGreaterThanOrEqual(5);
    const afterEcho = coinsAtShop - 5;

    await echo.click();
    await expect.poll(async () => { await wire.pull(page); return wire.view?.coins; })
      .toBe(afterEcho);
    // Once bought for the run, the offer is withdrawn in the same publication and cannot return.
    await expect.poll(async () => { await wire.pull(page); return wire.offers(); })
      .not.toContain("hit_echo");
    await expect(echo).toHaveCount(0);
    await expect(hud(page, "coins")).toHaveText(String(afterEcho));

    // Reconnect inside the shop window: the same run and floor come back with the spent balance
    // and without the bought offer. The effect is state of the run, not of the socket.
    const runBefore = wire.view?.runId;
    const floorBefore = wire.view?.floorId;
    const sessionBefore = wire.view?.session;
    await dropGameSocket(page);
    await expect.poll(async () => {
      await wire.pull(page);
      return wire.view !== null && wire.view.session !== sessionBefore;
    }, { timeout: 20_000 }).toBe(true);
    await expect(hud(page, "status")).toHaveText("Connected");
    expect(wire.view?.runId, "the reconnect keeps the run").toBe(runBefore);
    expect(wire.view?.floorId, "the reconnect keeps the floor").toBe(floorBefore);
    expect(wire.coins(), "the reconnect keeps the spent balance").toBe(afterEcho);
    expect(wire.offers(), "the reconnect does not resurrect a bought run-long offer")
      .not.toContain("hit_echo");
    await expect(page.locator('button[data-offer="hit_echo"]')).toHaveCount(0);
    await expect(hud(page, "exit")).toHaveText(/Open/);

    // Leave floor one: the echo is carried by the player, not by the shop window.
    const deadline = Date.now() + 20_000;
    while (Date.now() < deadline && wire.view?.floorId === 1) {
      await page.keyboard.press("Enter");
      await sleep(150);
      await wire.pull(page);
    }
    expect(wire.view?.floorId, "the exit leads to floor two").toBe(2);
    expect(wire.offers(), "the shop is empty outside its window").toEqual([]);

    // The installed echo adds its one point to the next blade hit on the floor-two boss, with no
    // second offer and no shop purchase in between. The walk has to kill that boss anyway.
    const played = await play(page, wire);
    expect(played.phase, `the echo run ended as ${played.phase}`).toBe("victory");
    expect(played.firstBossHit, `the echo changed the hit from ${plainHit} to ${played.firstBossHit}`)
      .toBe(plainHit + 1);
    expect(played.bossAlive, "the floor-two boss must be dead").toBe(false);
    expect(errors).toEqual([]);
  });

  test("a victory with --profile unlocks vanguard across a host restart", async ({ page }) => {
    // A selection without a profile, a full expedition on a fresh profile and the walk to the
    // floor-one boss in separate host processes. The wanderer run is the control; the restart
    // has to bring the unlock and the vigor level back from the SQLite file.
    test.setTimeout(300_000);
    const directory = mkdtempSync(join(tmpdir(), "dcdc-profile-"));
    const profile = join(directory, "profile.sqlite");
    const errors: string[] = [];
    page.on("pageerror", (error) => errors.push(String(error)));
    await recordWire(page);

    try {
      // Without --profile the published selection stays exactly as before: one character and
      // no unlock-gated card.
      await startHost();
      await openExpedition(page);
      const noProfile = new Wire();
      await noProfile.pull(page);
      expect(noProfile.view?.characters, "a run without a profile still offers only wanderer")
        .toEqual(["wanderer"]);
      await expect(page.locator('#screen button[data-character="vanguard"]')).toHaveCount(0);
      await stopHost();

      // A fresh profile: vanguard is locked until a victory commits its unlock.
      await startHost(["--profile", profile]);
      await openExpedition(page);
      const locked = new Wire();
      await locked.pull(page);
      expect(locked.view?.characters, "a fresh profile still locks vanguard").toEqual(["wanderer"]);
      await expect(page.locator('#screen button[data-character="vanguard"]')).toHaveCount(0);

      await chooseWanderer(page);
      const firstRun = new Wire();
      // The profile starts empty, so this run has no permanent bonus yet: its first blade
      // hit is the control for the unlocked character after the restart.
      const before = await firstBossHit(page, firstRun);
      const played = await play(page, firstRun);
      expect(played.phase, `the profile run ended as ${played.phase}, not victory`).toBe("victory");
      await expect(hud(page, "phase")).toHaveText("Victory");

      // A true restart: the unlock and the upgrade have to come back from the SQLite file,
      // not from the process that earned them.
      await stopHost();
      await startHost(["--profile", profile]);
      await openExpedition(page);

      const selection = new Wire();
      await selection.pull(page);
      expect(
        [...(selection.view?.characters ?? [])].sort(),
        "the committed victory unlock adds vanguard to the selection",
      ).toEqual(["vanguard", "wanderer"]);
      const vanguard = page.locator('#screen button[data-character="vanguard"]');
      await expect(vanguard).toBeVisible();
      await expect(vanguard).toBeEnabled();
      await vanguard.click();
      await expect(hud(page, "phase")).toHaveText("Running");

      const secondRun = new Wire();
      await secondRun.pull(page);
      const vanguardView = secondRun.view;
      expect(secondRun.player()?.definition, "the selected character starts the run").toBe("vanguard");
      expect(vanguardView?.playerHealth, "vanguard starts from its own 14 HP").toBe(14);
      expect(
        vanguardView?.weapons.map((weapon) => weapon.definition),
        "vanguard carries the single blade slot and no second weapon",
      ).toEqual(["blade"]);
      expect(vanguardView?.activeWeaponSlot).toBe(0);
      // vanguard's catalogue ability is cleave: fixed 5 damage in the four neighbouring tiles,
      // a 240-tick cooldown. The definition and its numbers are the engine's publication.
      expect(vanguardView?.ability, "vanguard publishes its catalogue ability").toEqual({
        definition: "cleave", damage: 5, radius: 1, cooldownTicks: 240,
      });
      expect(vanguardView?.ticksUntilAbility, "a new run starts with cleave ready").toBe(0);
      await expect(hud(page, "ability")).toHaveText("Cleave — 5 dmg, radius 1");
      await expect(hud(page, "ability-state")).toHaveText("Ready");
      await expect(page.locator('[data-role="ability-button"]')).toBeEnabled();
      await expect(hud(page, "health")).toHaveText("14");
      await expect(hud(page, "player")).toHaveText("Vanguard · 14 HP");
      await expect(hud(page, "weapon")).toHaveText("Blade");
      await expect(hud(page, "weapons").locator("li")).toHaveCount(1);

      const after = await firstBossHit(page, secondRun);

      // Wanderer's own blade hit is unchanged (blade 3 + keen_edge 2). Vanguard has no
      // passive, so its hit is the blade's 3 plus the one committed vigor level: exactly 4.
      expect(before, "the empty profile's wanderer must remove the catalogue's own 5").toBe(5);
      expect(
        after,
        `vanguard's first hit removed ${after}, wanderer's control removed ${before}`,
      ).toBe(4);

      // The committed vigor level reaches the blade (4) but not cleave: the same adjacent boss
      // loses exactly the catalogue's fixed 5, and one real `e` press starts the published
      // cooldown. This adds no walk, no heal and no second fight; the boss is the one the
      // control hit just measured.
      const cleaveBoss = secondRun.boss();
      if (!cleaveBoss) throw new Error("the floor-one boss left before cleave could be used");
      const cleave = await abilityHit(page, secondRun, cleaveBoss.id);
      expect(cleave, `cleave removed ${cleave} after the blade control removed ${after}`).toBe(5);
      await expect.poll(async () => {
        await secondRun.pull(page);
        return secondRun.view?.ticksUntilAbility ?? 0;
      }).toBeGreaterThan(0);
      const remaining = secondRun.view?.ticksUntilAbility ?? 0;
      expect(remaining, "the published cleave cooldown cannot exceed the catalogue's 240")
        .toBeLessThanOrEqual(240);
      await expect(hud(page, "ability-state")).toHaveText(/^Recovering \(\d+\)$/);
      await expect(page.locator('[data-role="ability-button"]')).toBeDisabled();
      expect(errors).toEqual([]);
    } finally {
      await stopHost();
      rmSync(directory, { recursive: true, force: true, maxRetries: 5, retryDelay: 100 });
    }
  });

  // Tagged for the explicit smoke run (`-g "@smoke"`, retries 0) recorded in docs/verification.md.
  test("@smoke plays five configured floors with --profile to a victory that strengthens the next run", async ({ page }) => {
    // A longer expedition, not a slower one: the same reference walk, five floors instead of
    // two, and the real shop at each of the four windows it passes. The host then restarts on
    // the profile the victory wrote, and the next run's first boss hit is one higher: exactly
    // the one vigor level a five-floor victory grants.
    test.setTimeout(FIVE_FLOOR_TIMEOUT_MS);
    const directory = mkdtempSync(join(tmpdir(), "dcdc-five-floor-"));
    const profile = join(directory, "profile.sqlite");
    const errors: string[] = [];
    page.on("pageerror", (error) => errors.push(String(error)));
    await recordWire(page);

    try {
      await startHost(["--floors", "5", "--seed", String(FIVE_FLOOR_SEED), "--profile", profile]);

      await openExpedition(page);
      await chooseWanderer(page);
      const wire = new Wire();
      await wire.pull(page);
      const runId = wire.view?.runId ?? null;
      expect(runId, "character selection must open a run").not.toBeNull();
      // The authoritative roster of each floor's first publication. Defeats remove actors from
      // later views, so every floor is sampled once, before this walk can remove any of them.
      const rosters = new Map<number, string[]>();
      const recordFloor = (floor: number) => {
        if (!rosters.has(floor)) rosters.set(floor, regularDefinitions(wire));
      };
      recordFloor(1);
      // The profile starts empty, so this run's first boss hit is the control for the run after
      // the restart. It is the same measurement the preserved profile route already uses.
      const before = await firstBossHit(page, wire);

      // The floor-five encounter sampled from the wire while the walk runs. The warden's death has
      // to leave the run running with the exit shut and publish one distinct ascendant, no
      // publication may report victory while that ascendant lives, and the HUD has to name it from
      // the published definition. The recorder presses no key of its own.
      type BossSighting = {
        floor: number;
        tick: number;
        id: number;
        definition: string;
        hp: number;
        phase: GameSnapshot["phase"];
        exit: boolean;
      };
      const bosses: BossSighting[] = [];
      const sighted = new Set<number>();
      let ascendantViews = 0;
      let ascendantLastHp = -1;
      let gated = true;
      let cue = "";
      const onView = async (current: Wire): Promise<void> => {
        const view = current.view;
        if (!view) return;
        const live = current.enemies().filter((actor) => actor.boss);
        const ascendant = live.find((actor) => actor.definition === FINAL_ENCOUNTER_DEFINITION);
        if (ascendant) {
          ascendantViews += 1;
          ascendantLastHp = ascendant.hp;
          if (view.phase === "victory") gated = false;
        }
        for (const actor of live) {
          if (sighted.has(actor.id)) continue;
          sighted.add(actor.id);
          bosses.push({
            floor: view.floorId ?? 0, tick: view.tick, id: actor.id, definition: actor.definition,
            hp: actor.hp, phase: view.phase, exit: view.exitAvailable,
          });
          if (actor.definition === FINAL_ENCOUNTER_DEFINITION) {
            // The browser cue, read from the HUD the moment the engine publishes the encounter.
            cue = (await hud(page, "boss").textContent({ timeout: 2_000 }))?.trim() ?? "";
          }
        }
      };

      const shopFloors: number[] = [];
      const shopped = new Set<number>();
      let purchases = 0;
      const played = await play(page, wire, {
        budgetMs: FIVE_FLOOR_BUDGET_MS,
        fight: true,
        onFloor: recordFloor,
        onView,
        shop: async (floor) => {
          if (shopped.has(floor)) return;
          shopped.add(floor);
          shopFloors.push(floor);
          const entry = { tick: wire.view?.tick, hp: wire.player()?.hp, coins: wire.coins() };
          // Each window buys through the shop's own buttons. The click auto-waits for the offer
          // to be published: the wire can carry the new offers before the HUD has rendered them,
          // and an early look would skip a window the route needs.
          const buy = async (
            offer: "bandage" | "sharpen" | "spiked_vest" | "focusing_lens",
            price: number,
          ): Promise<void> => {
            // A run-long offer is withdrawn once bought, and the shop window is spent standing
            // still beside living enemies. An offer the wire no longer lists is skipped at once
            // instead of pressing a button that no longer exists until the click times out.
            await wire.pull(page);
            if (!wire.offers().includes(offer) || wire.coins() < price) return;
            const button = page.locator(`button[data-offer="${offer}"]`).first();
            const balance = wire.coins();
            try {
              await button.click({ timeout: 1_500 });
            } catch {
              return;
            }
            // A purchase counts only when the engine took the published price, so a dropped
            // press or a rejected command can never be mistaken for a real purchase.
            for (let poll = 0; poll < 25; poll += 1) {
              await sleep(20);
              await wire.pull(page);
              if (wire.coins() === balance - price) {
                purchases += 1;
                return;
              }
              if (!wire.offers().includes(offer)) return;
            }
          };
          // Health buys survival on the next floor; damage buys a shorter fight, and a shorter
          // fight is less incoming damage on the four floors before the last. Healing comes
          // first because the four windows are the route's only resupply, then the offers the
          // shop publishes: the lens multiplies every weapon hit, the vest adds one, and the
          // sharpen stacks across windows. Together they take the blade from 5 to 10, which is
          // two hits for the warden's 16 and two for the ascendant's 14.
          await buy("bandage", 4);
          await buy("focusing_lens", 6);
          await buy("spiked_vest", 6);
          await buy("sharpen", 5);
          // The focused offer owns Enter, so hand it back before the route takes the exit.
          await page.evaluate(() => {
            if (document.activeElement instanceof HTMLElement) document.activeElement.blur();
          });
          await wire.pull(page);
          console.log(`[shop] floor ${floor} tick ${entry.tick}->${wire.view?.tick} ` +
            `hp ${entry.hp}->${wire.player()?.hp} coins ${entry.coins}->${wire.coins()}`);
        },
      });

      expect(played.floorId, `reached floor ${played.floorId} at ${played.health} HP, tick ${played.tick}`)
        .toBe(5);
      expect(played.health, "the walker must survive").toBeGreaterThan(0);
      expect(played.phase, `the run ended as ${played.phase} on floor ${played.floorId}`).toBe("victory");
      expect(played.bossAlive, "the floor-five boss must be dead").toBe(false);

      // The final encounter, end to end: the warden is succeeded by one distinct ascendant while
      // the run keeps running, and victory is only published once that ascendant is gone.
      const finale = bosses.filter((entry) => entry.floor === 5);
      expect(
        finale.map((entry) => entry.definition),
        "floor five publishes the warden and then one ascendant",
      ).toEqual(["warden", FINAL_ENCOUNTER_DEFINITION]);
      const [warden, ascendant] = finale;
      expect(ascendant.id, "the ascendant is a new entity, not the warden re-flagged")
        .toBeGreaterThan(warden.id);
      expect(ascendant.tick, "the ascendant is published only after the warden")
        .toBeGreaterThan(warden.tick);
      expect(warden.phase, "the warden dies with the run still going").toBe("running");
      expect(ascendant.phase, "the ascendant arrives with the run still going").toBe("running");
      expect(ascendant.exit, "the warden's death does not open the exit").toBe(false);
      expect(ascendant.hp, "the ascendant publishes its own catalogue health").toBe(14);
      expect(ascendantViews, "the ascendant lives beyond the publication it arrived in")
        .toBeGreaterThan(1);
      expect(ascendantLastHp, "the walk had to damage the ascendant to end the run")
        .toBeLessThan(ascendant.hp);
      expect(gated, "no published view shows victory while the ascendant lives").toBe(true);
      expect(cue, "the HUD names the final encounter from the published definition")
        .toBe(`Final encounter — Warden Ascendant · ${ascendant.hp} HP`);

      expect(shopFloors, "every floor before the last opens its shop once").toEqual([1, 2, 3, 4]);
      expect(purchases, "the route must use the real shop").toBeGreaterThan(0);
      expect(wire.view?.runId, "the victory keeps the run opened at selection").toBe(runId);
      expect(wire.offers(), "a finished run has no shop").toEqual([]);

      // The roster is read from the engine's own definition field, not inferred from colour or
      // position: the configured first two floors keep the sentinel-only roster, and floors 3-5
      // carry the direct-strike archer plus the travelling-shot slinger the native suite proves.
      for (const floor of [1, 2]) {
        const regulars = rosters.get(floor);
        expect(regulars, `floor ${floor} must publish its initial regulars`).toBeDefined();
        expect([...new Set(regulars)], `floor ${floor} keeps the sentinel roster`).toEqual(["sentinel"]);
      }
      for (const floor of [3, 4, 5]) {
        const regulars = rosters.get(floor);
        expect(regulars, `floor ${floor} must publish its initial regulars`).toBeDefined();
        expect(regulars, `floor ${floor} must publish the ranged archer`).toContain("archer");
        expect(regulars, `floor ${floor} must publish the travelling-shot slinger`).toContain("slinger");
        expect(
          (regulars ?? []).every((definition) =>
            definition === "sentinel" || definition === "archer" || definition === "slinger"),
          `floor ${floor} regulars must be sentinels, archers or slingers`,
        ).toBe(true);
      }

      await expect(hud(page, "phase")).toHaveText("Victory");
      await expect(hud(page, "floor")).toHaveText("5");
      await expect(hud(page, "screen-title")).toHaveText("Victory");
      // The end-screen copy is neutral about the configured floor count.
      await expect(hud(page, "screen-detail")).toHaveText(/dungeon is cleared/i);
      await expect(hud(page, "exit")).toHaveText("—");

      // A true restart on the profile this victory wrote, not a second in-memory run. One
      // five-floor victory commits exactly one vigor level, so the next run's first boss hit
      // must remove one more health than the empty profile's control did.
      await stopHost();
      await startHost(["--floors", "5", "--seed", String(FIVE_FLOOR_SEED), "--profile", profile]);
      await openExpedition(page);
      await chooseWanderer(page);
      const secondRun = new Wire();
      const after = await firstBossHit(page, secondRun);
      expect(before, "the empty profile must deal the catalogue's own damage").toBeGreaterThan(0);
      expect(after, `the first hit after the restart removed ${after}, before it removed ${before}`)
        .toBe(before + 1);
      expect(errors).toEqual([]);
    } finally {
      await stopHost();
      rmSync(directory, { recursive: true, force: true, maxRetries: 5, retryDelay: 100 });
    }
  });

  test("buys the body armor and keeps it through a reconnect and floor two until a new run", async ({ page }) => {
    test.setTimeout(300_000);
    await startHost();
    const errors: string[] = [];
    page.on("pageerror", (error) => errors.push(String(error)));
    await recordWire(page);

    await openExpedition(page);
    await chooseWanderer(page);

    const wire = new Wire();
    await wire.pull(page);
    const runId = wire.view?.runId ?? null;
    expect(runId, "character selection must open a run").not.toBeNull();
    // A new run starts unarmored, and the HUD says so from the published view alone.
    expect(wire.view?.armor, "the starting build must wear no body armor").toBeNull();
    await expect(hud(page, "armor")).toHaveText("None");
    await expect(hud(page, "armor")).not.toHaveAttribute("data-item-id", /.+/);

    // The unarmored blade hit on the floor-one boss is this run's own control for the vest's point.
    const controlHit = await firstBossHit(page, wire);
    expect(controlHit, "the control hit must remove health").toBeGreaterThan(0);
    expect(wire.view?.armor, "the control hit must be unarmored").toBeNull();

    const boss = wire.boss();
    if (!boss) throw new Error("the floor-one boss left before the shop could open");
    await swing(page, wire, boss.id, { dx: 1, dy: 0 });

    // The boss death opens the exit and the shop in the same publication.
    await expect(hud(page, "exit")).toHaveText(/Open/);
    await expect.poll(async () => { await wire.pull(page); return wire.offers(); })
      .toContain("spiked_vest");
    const offer = wire.view?.shopOffers?.find((entry) => entry.id === "spiked_vest");
    if (!offer) throw new Error("the armor offer left the shop before it could be bought");
    // The price is the wire's, not the page's; the shipped catalogue sells the vest for six.
    expect(offer.price, "the shipped body armor costs six coins").toBe(6);

    // Five boss coins are one short of six, so the route earns the difference on the same floor
    // instead of pretending the purse is richer than it is.
    await earnCoins(page, wire, offer.price);
    const coinsAtShop = wire.coins();
    expect(coinsAtShop, "the floor-one purse must cover the armor's published price")
      .toBeGreaterThanOrEqual(offer.price);
    expect(wire.coins(), "every defense the wire counted must be the balance").toBe(wire.earned);
    await expect(hud(page, "coins")).toHaveText(String(coinsAtShop));

    const vest = page.locator('button[data-offer="spiked_vest"]');
    await expect(vest).toBeVisible();
    await expect(vest).toBeEnabled();
    await expect(vest).toContainText(`${offer.price} coins`);
    await expect(vest).toHaveAttribute(
      "aria-label", new RegExp(`Spiked vest for ${offer.price} coins: .*\\+1 damage`),
    );
    // The engine, not the page, decides when the item is worn: nothing yet.
    expect(wire.view?.armor, "the offer alone must not equip the item").toBeNull();
    await expect(hud(page, "armor")).toHaveText("None");

    await vest.click();
    const afterVest = coinsAtShop - offer.price;
    await expect.poll(async () => { await wire.pull(page); return wire.view?.coins; })
      .toBe(afterVest);
    await expect.poll(async () => { await wire.pull(page); return wire.offers(); })
      .not.toContain("spiked_vest");
    await expect(vest).toHaveCount(0);
    await expect(hud(page, "coins")).toHaveText(String(afterVest));

    // The snapshot carries the engine's own item identity. The route compares the HUD against
    // that identity and never assumes the shipped catalogue's item number.
    await expect.poll(async () => { await wire.pull(page); return wire.view?.armor?.definition ?? null; })
      .toBe("spiked_vest");
    const equipped = wire.view?.armor;
    if (!equipped) throw new Error("the accepted purchase did not equip a body item");
    expect(equipped.itemId, "the engine allocates a positive run-local item id")
      .toBeGreaterThan(0);
    await expect(hud(page, "armor")).toHaveText("Spiked vest");
    await expect(hud(page, "armor")).toHaveAttribute("data-item-id", String(equipped.itemId));

    // Reconnect inside the shop window: the same run, floor, balance and item come back from the
    // server snapshot, and the bought offer stays withdrawn.
    const runBefore = wire.view?.runId;
    const floorBefore = wire.view?.floorId;
    const sessionBefore = wire.view?.session;
    await dropGameSocket(page);
    await expect.poll(async () => {
      await wire.pull(page);
      return wire.view !== null && wire.view.session !== sessionBefore;
    }, { timeout: 20_000 }).toBe(true);
    await expect(hud(page, "status")).toHaveText("Connected");
    expect(wire.view?.runId, "the reconnect keeps the run").toBe(runBefore);
    expect(wire.view?.floorId, "the reconnect keeps the floor").toBe(floorBefore);
    expect(wire.coins(), "the reconnect keeps the spent balance").toBe(afterVest);
    expect(wire.view?.armor, "the reconnect restores the same equipped item")
      .toEqual({ itemId: equipped.itemId, definition: "spiked_vest", rarity: "common" });
    expect(wire.offers(), "the reconnect does not resurrect the bought armor").not.toContain("spiked_vest");
    await expect(hud(page, "armor")).toHaveText("Spiked vest");
    await expect(hud(page, "armor")).toHaveAttribute("data-item-id", String(equipped.itemId));
    await expect(hud(page, "exit")).toHaveText(/Open/);

    // Leave floor one: the item is carried by the player, not by the shop window.
    const deadline = Date.now() + 20_000;
    while (Date.now() < deadline && wire.view?.floorId === floorBefore) {
      await page.keyboard.press("Enter");
      await sleep(150);
      await wire.pull(page);
    }
    expect(wire.view?.floorId, "the exit leads to floor two").toBe(2);
    expect(wire.view?.armor, "the equipped item survives the floor change")
      .toEqual({ itemId: equipped.itemId, definition: "spiked_vest", rarity: "common" });
    expect(wire.offers(), "the shop is empty outside its window").toEqual([]);
    await expect(hud(page, "armor")).toHaveText("Spiked vest");
    await expect(hud(page, "armor")).toHaveAttribute("data-item-id", String(equipped.itemId));

    // The vest adds its one point to the next blade hit on the floor-two boss, with no second
    // offer and no shop purchase in between. The walk has to kill that boss anyway.
    const played = await play(page, wire);
    expect(played.phase, `the armor run ended as ${played.phase}`).toBe("victory");
    expect(played.firstBossHit, `the vest changed the hit from ${controlHit} to ${played.firstBossHit}`)
      .toBe(controlHit + 1);
    expect(played.bossAlive, "the floor-two boss must be dead").toBe(false);
    expect(wire.view?.armor, "the terminal snapshot still reports the equipped item")
      .toEqual({ itemId: equipped.itemId, definition: "spiked_vest", rarity: "common" });

    // The terminal phase is published before the player asks for another run.
    expect(wire.view?.phase, "the run must be terminal before the new run").toBe("victory");
    await expect(hud(page, "phase")).toHaveText("Victory");
    await expect(hud(page, "screen-title")).toHaveText("Victory");
    await expect(hud(page, "armor")).toHaveText("Spiked vest");

    await page.getByRole("button", { name: "Play again" }).click();
    await expect(hud(page, "phase")).toHaveText("Selection");
    await expect.poll(async () => { await wire.pull(page); return wire.view?.phase; }).toBe("selection");
    await chooseWanderer(page);
    await wire.pull(page);
    const nextRun = wire.view?.runId ?? null;
    expect(nextRun, "the new run gets its own identity").not.toBe(runBefore);
    expect(wire.view?.armor, "a new run starts unarmored").toBeNull();
    expect(wire.coins(), "a new run starts with an empty purse").toBe(0);
    await expect(hud(page, "run")).toHaveText(String(nextRun));
    await expect(hud(page, "armor")).toHaveText("None");
    await expect(hud(page, "armor")).not.toHaveAttribute("data-item-id", /.+/);
    expect(errors).toEqual([]);
  });
  test("uses sunder for its fixed damage, blocks on cooldown and resets per floor and run", async ({ page }) => {
    test.setTimeout(240_000);
    await startHost();
    const errors: string[] = [];
    page.on("pageerror", (error) => errors.push(String(error)));
    await recordWire(page);

    await openExpedition(page);
    // Selection has no run, so no ability is published and the block stays inert.
    await expect(hud(page, "ability")).toHaveText("None");
    await expect(hud(page, "ability-state")).toHaveText("None");
    await expect(page.locator('[data-role="ability-button"]')).toBeDisabled();

    await chooseWanderer(page);
    const wire = new Wire();
    await wire.pull(page);

    // The catalogue's own numbers, published by the engine: one ability, two damage, radius two
    // and a 180-tick cooldown. The page copies them and computes none.
    expect(wire.view?.ability, "wanderer's catalogue ability is published").toEqual({
      definition: "sunder", damage: 2, radius: 2, cooldownTicks: 180,
    });
    expect(wire.view?.ticksUntilAbility, "a new run starts with the ability ready").toBe(0);
    const cooldown = wire.view?.ability?.cooldownTicks ?? 0;
    const fixedDamage = wire.view?.ability?.damage ?? 0;
    await expect(hud(page, "ability")).toHaveText("Sunder — 2 dmg, radius 2");
    await expect(hud(page, "ability-state")).toHaveText("Ready");
    await expect(page.locator('[data-role="ability-button"]')).toBeEnabled();

    // The blade hit is this run's control on the same boss: wanderer's blade and keen_edge both
    // apply to it, so it must remove more than the ability's flat two.
    const control = await firstBossHit(page, wire);
    expect(control, "the control blade hit must remove health").toBeGreaterThan(fixedDamage);
    const boss = wire.boss();
    if (!boss) throw new Error("the floor-one boss left before sunder could be used");

    // One `e` press: the engine resolves sunder against the adjacent boss and anything else in
    // radius two, then starts the cooldown in the same tick it deals the damage.
    const dealt = await abilityHit(page, wire, boss.id);
    expect(dealt, `sunder removed ${dealt}, the blade control removed ${control}`).toBe(fixedDamage);
    await expect.poll(async () => { await wire.pull(page); return wire.view?.ticksUntilAbility ?? 0; })
      .toBeGreaterThan(0);
    const cooling = wire.view?.ticksUntilAbility ?? 0;
    expect(cooling, "the cooldown starts with the catalogue's own length")
      .toBeLessThanOrEqual(cooldown);
    await expect(hud(page, "ability-state")).toHaveText(/^Recovering \(\d+\)$/);
    await expect(page.locator('[data-role="ability-button"]')).toBeDisabled();

    // A reconnect inside the cooldown restores the ability and keeps the countdown running
    // instead of re-arming it.
    const sessionBefore = wire.view?.session;
    const ticksBefore = wire.view?.ticksUntilAbility ?? 0;
    await dropGameSocket(page);
    await expect.poll(async () => {
      await wire.pull(page);
      return wire.view !== null && wire.view.session !== sessionBefore;
    }, { timeout: 20_000 }).toBe(true);
    const ticksAfter = wire.view?.ticksUntilAbility ?? 0;
    expect(wire.view?.ability, "the reconnect keeps the published ability").toEqual({
      definition: "sunder", damage: 2, radius: 2, cooldownTicks: cooldown,
    });
    expect(ticksAfter, `the reconnect kept ${ticksAfter} of ${ticksBefore} ticks`)
      .toBeLessThanOrEqual(ticksBefore);
    expect(ticksAfter, "a reconnect must not re-arm the ability").not.toBe(cooldown);
    await expect.poll(async () => {
      await wire.pull(page);
      const remaining = wire.view?.ticksUntilAbility ?? 0;
      const shown = (await hud(page, "ability-state").textContent())?.trim() ?? "";
      return shown === (remaining > 0 ? `Recovering (${remaining})` : "Ready");
    }, { timeout: 10_000 }).toBe(true);

    // While the published countdown stays positive the HUD disables the request, so repeated
    // presses cannot damage anything and cannot restart the timer.
    const beforeBlocked = wire.boss()?.hp ?? null;
    for (let press = 0; press < 3; press += 1) {
      await page.keyboard.press("e");
      await sleep(40);
    }
    await sleep(200);
    await wire.pull(page);
    expect(beforeBlocked, "the boss is still published during the cooldown").not.toBeNull();
    expect(wire.boss()?.hp, "a blocked press must not damage the boss").toBe(beforeBlocked);
    expect(wire.view?.ticksUntilAbility ?? 0, "a blocked press must not restart the cooldown")
      .toBeLessThanOrEqual(cooling);

    // Finish the boss with the blade: the walk has to kill it anyway, and its death opens the
    // exit while the cooldown is still running, so the floor change can prove the reset from a
    // positive countdown instead of standing in the open until it runs out.
    await swing(page, wire, boss.id, { dx: 1, dy: 0 });
    await expect(hud(page, "exit")).toHaveText(/Open/);
    await wire.pull(page);
    const spentOnFloorOne = wire.view?.ticksUntilAbility ?? 0;
    expect(spentOnFloorOne, "the floor-one use must still be cooling down at the exit")
      .toBeGreaterThan(0);
    await expect(hud(page, "ability-state")).toHaveText(/^Recovering \(\d+\)$/);
    await expect(page.locator('[data-role="ability-button"]')).toBeDisabled();

    // The floor change clears the cooldown: the ability is the character's, and a new floor
    // starts it ready even though the previous floor spent it.
    const floorDeadline = Date.now() + 20_000;
    while (Date.now() < floorDeadline && wire.view?.floorId === 1) {
      await page.keyboard.press("Enter");
      await sleep(150);
      await wire.pull(page);
    }
    expect(
      wire.view?.floorId,
      `the exit leads to floor two (phase ${wire.view?.phase}, hp ${wire.view?.playerHealth}, ` +
        `tick ${wire.view?.tick})`,
    ).toBe(2);
    expect(wire.view?.ability, "the ability belongs to the character, not the floor").toEqual({
      definition: "sunder", damage: 2, radius: 2, cooldownTicks: cooldown,
    });
    expect(wire.view?.ticksUntilAbility, "a floor change readies the ability again").toBe(0);
    await expect(hud(page, "ability-state")).toHaveText("Ready");
    await expect(page.locator('[data-role="ability-button"]')).toBeEnabled();

    // The reset is usable, not only a published zero: the next request starts a fresh cooldown.
    await page.keyboard.press("e");
    await expect.poll(async () => { await wire.pull(page); return wire.view?.ticksUntilAbility ?? 0; },
      { timeout: 10_000 }).toBeGreaterThan(0);

    // The walk still has to finish the expedition; the ability changes no balance, seed or
    // budget, so the preserved route plays the same two floors. The route's own contract checks
    // (the blade control and the reconnect) spend health the reference walk does not, so either
    // terminal phase is accepted: the ability is not a victory condition, and only its state is
    // asserted at the end.
    const played = await play(page, wire);
    expect(played.floorId, "the ability run reaches floor two").toBe(2);
    expect(played.phase, `the ability run ended as ${played.phase}`).toMatch(/^(victory|defeat)$/);
    // A defeat removes the player entity, and the engine publishes the ability from that entity,
    // so a defeated run legitimately has none; a victory keeps it. Both screens offer Play again.
    if (played.phase === "victory") {
      expect(wire.view?.ability, "a victory keeps the ability published").not.toBeNull();
    }
    await expect(page.locator("#screen")).toBeVisible();

    // A new run starts the same character's ability ready, with no cooldown carried over.
    await page.getByRole("button", { name: "Play again" }).click();
    await expect(hud(page, "phase")).toHaveText("Selection");
    await expect(hud(page, "ability")).toHaveText("None");
    await expect(hud(page, "ability-state")).toHaveText("None");
    await expect(page.locator('[data-role="ability-button"]')).toBeDisabled();
    await chooseWanderer(page);
    await wire.pull(page);
    expect(wire.view?.ticksUntilAbility, "a new run starts with the ability ready").toBe(0);
    await expect(hud(page, "ability-state")).toHaveText("Ready");
    expect(errors).toEqual([]);
  });

  test("buys ashen_edge, rolls one modifier and keeps it through a reconnect, floor two and a new run", async ({ page }) => {
    test.setTimeout(300_000);
    await startHost();
    const errors: string[] = [];
    page.on("pageerror", (error) => errors.push(String(error)));
    await recordWire(page);

    await openExpedition(page);
    await chooseWanderer(page);

    const wire = new Wire();
    await wire.pull(page);
    const runId = wire.view?.runId ?? null;
    expect(runId, "character selection must open a run").not.toBeNull();

    // A new run publishes the two catalogue weapons, in slots 0 and 1, unrolled.
    expect(wire.view?.weapons.map((weapon) => weapon.definition)).toEqual(["blade", "wand"]);
    expect(wire.view?.weapons.map((weapon) => weapon.itemId)).toEqual([1, 2]);
    expect(wire.view?.weapons.every((weapon) => (weapon.modifiers ?? []).length === 0)).toBe(true);
    expect(wire.view?.activeWeaponSlot).toBe(0);
    await expect(hud(page, "weapon")).toHaveText("Blade");
    await expect(hud(page, "weapon-item")).toHaveText("Item 1");
    await expect(hud(page, "weapon-roll")).toHaveText("No modifier");

    // The blade hit on the floor-one boss is the control: blade 3 plus keen_edge 2.
    const control = await firstBossHit(page, wire);
    expect(control, "the control blade hit removes blade 3 plus keen_edge 2").toBe(5);

    const boss = wire.boss();
    if (!boss) throw new Error("the floor-one boss left before the shop could open");
    await swing(page, wire, boss.id, { dx: 1, dy: 0 });

    // The boss death opens the exit and the shop in the same publication. The passive offer now
    // sits between the two weapon offers, so the unbought tail is exactly these three and the
    // magic staff stays last; this route asserts the real tail rather than loosening it.
    await expect(hud(page, "exit")).toHaveText(/Open/);
    await expect.poll(async () => { await wire.pull(page); return wire.offers(); })
      .toContain("ashen_edge");
    const offer = wire.view?.shopOffers?.find((entry) => entry.id === "ashen_edge");
    if (!offer) throw new Error("the weapon offer left the shop before it could be bought");
    expect(offer.price, "the shipped weapon costs six coins").toBe(6);
    const offerIds = wire.offers();
    expect(offerIds.slice(-3), "the passive then both weapon offers close the list")
      .toEqual(["ashen_edge", "focusing_lens", "ember_staff"]);

    // The shop states the engine's effect and previews no roll: neither modifier is named.
    const button = page.locator('button[data-offer="ashen_edge"]');
    await expect(button).toBeVisible();
    await expect(button).toBeEnabled();
    await expect(button).toContainText("Ashen edge");
    await expect(button).toContainText(`${offer.price} coins`);
    await expect(button).toContainText("randomly one of two");
    await expect(button).not.toContainText(/Whetted edge|Blade focus/);
    // Nothing has been rolled yet: the HUD still reads the starting blade.
    await expect(hud(page, "weapon")).toHaveText("Blade");
    await expect(hud(page, "weapon-item")).toHaveText("Item 1");
    await expect(hud(page, "weapon-roll")).toHaveText("No modifier");

    // Five boss coins are one short of six, so the route earns the difference on this floor
    // instead of pretending the purse is richer than it is.
    await earnCoins(page, wire, offer.price);
    const coinsAtShop = wire.coins();
    expect(coinsAtShop, "the floor-one purse must cover the weapon's published price")
      .toBeGreaterThanOrEqual(offer.price);
    expect(wire.coins(), "every defeat the wire counted must be the balance").toBe(wire.earned);
    await expect(hud(page, "coins")).toHaveText(String(coinsAtShop));

    await button.click();
    const afterPurchase = coinsAtShop - offer.price;
    await expect.poll(async () => { await wire.pull(page); return wire.view?.coins; })
      .toBe(afterPurchase);
    await expect.poll(async () => { await wire.pull(page); return wire.offers(); })
      .not.toContain("ashen_edge");
    await expect(button).toHaveCount(0);
    await expect(hud(page, "coins")).toHaveText(String(afterPurchase));

    // The authoritative view after the purchase: the active slot holds the new definition with
    // one pool modifier, the inactive slot keeps its weapon, and the engine's item id travels.
    await expect.poll(async () => {
      await wire.pull(page);
      return wire.view?.weapons.find((weapon) => weapon.slot === 0)?.definition ?? null;
    }).toBe("ashen_edge");
    const weapons = wire.view?.weapons ?? [];
    const active = weapons.find((weapon) => weapon.slot === 0);
    const inactive = weapons.find((weapon) => weapon.slot === 1);
    if (!active) throw new Error("the accepted purchase did not publish the active weapon");
    expect(wire.view?.activeWeaponSlot, "the purchase keeps the chosen active slot").toBe(0);
    expect(active.damage, "the wire keeps the catalogue base damage").toBe(4);
    expect(active.modifiers?.length, "exactly one pool modifier is installed").toBe(1);
    const roll = active.modifiers?.[0] ?? "";
    expect(["whetted_edge", "blade_focus"], `the roll "${roll}" must be a pool member`)
      .toContain(roll);
    expect(active.itemId, "the engine allocates a run-local item id").toBeGreaterThan(2);
    expect(inactive, "the inactive slot keeps its weapon").toMatchObject({
      definition: "wand", itemId: 2, modifiers: [],
    });
    expect(weapons, "the replacement leaves two weapon slots").toHaveLength(2);

    // The HUD shows the engine's identity and the exact roll, only after the purchase.
    const rollLabel = roll === "blade_focus"
      ? "Blade focus (×3/2 damage)" : "Whetted edge (+1 damage)";
    await expect(hud(page, "weapon")).toHaveText("Ashen edge");
    await expect(hud(page, "weapon-item")).toHaveText(`Item ${active.itemId}`);
    await expect(hud(page, "weapon-roll")).toHaveText(rollLabel);
    await expect(hud(page, "weapons")).toContainText("Ashen edge");
    await expect(hud(page, "weapons")).toContainText(rollLabel);

    // The existing weapon controls still reach the untouched slot and back.
    await page.keyboard.press("2");
    await expect(hud(page, "weapon")).toHaveText("Wand");
    await expect(hud(page, "weapon-item")).toHaveText("Item 2");
    await expect(hud(page, "weapon-roll")).toHaveText("No modifier");
    await page.keyboard.press("1");
    await expect(hud(page, "weapon")).toHaveText("Ashen edge");
    await expect(hud(page, "weapon-item")).toHaveText(`Item ${active.itemId}`);
    await expect(hud(page, "weapon-roll")).toHaveText(rollLabel);

    // Reconnect inside the shop window: the same run, floor, balance, item and roll come back
    // from the server snapshot, and the bought offer stays withdrawn.
    const runBefore = wire.view?.runId;
    const floorBefore = wire.view?.floorId;
    const sessionBefore = wire.view?.session;
    await dropGameSocket(page);
    await expect.poll(async () => {
      await wire.pull(page);
      return wire.view !== null && wire.view.session !== sessionBefore;
    }, { timeout: 20_000 }).toBe(true);
    await expect(hud(page, "status")).toHaveText("Connected");
    expect(wire.view?.runId, "the reconnect keeps the run").toBe(runBefore);
    expect(wire.view?.floorId, "the reconnect keeps the floor").toBe(floorBefore);
    expect(wire.coins(), "the reconnect keeps the spent balance").toBe(afterPurchase);
    expect(wire.view?.weapons.find((weapon) => weapon.slot === 0),
      "the reconnect restores the same item and roll").toEqual(active);
    expect(wire.offers(), "the reconnect does not resurrect the bought weapon")
      .not.toContain("ashen_edge");
    await expect(hud(page, "weapon-item")).toHaveText(`Item ${active.itemId}`);
    await expect(hud(page, "weapon-roll")).toHaveText(rollLabel);
    await expect(hud(page, "coins")).toHaveText(String(afterPurchase));

    // Leave floor one: the item, its identity and its roll are carried by the player.
    const deadline = Date.now() + 20_000;
    while (Date.now() < deadline && wire.view?.floorId === floorBefore) {
      await page.keyboard.press("Enter");
      await sleep(150);
      await wire.pull(page);
    }
    expect(wire.view?.floorId, "the exit leads to floor two").toBe(2);
    expect(wire.view?.weapons.find((weapon) => weapon.slot === 0),
      "the floor change keeps the item and the roll").toEqual(active);
    expect(wire.view?.weapons.find((weapon) => weapon.slot === 1)).toMatchObject({
      definition: "wand", itemId: 2, modifiers: [],
    });
    expect(wire.offers(), "the shop is empty outside its window").toEqual([]);

    // ashen_edge's base 4 plus keen_edge 2 plus its one roll: whetted_edge adds 1 (7), while
    // blade_focus multiplies before dividing ((4 + 2) * 3/2 = 9). The walk has to kill this boss
    // anyway, so the measurement adds no detour and no second purchase.
    const expected = roll === "blade_focus" ? 9 : 7;
    const played = await play(page, wire);
    expect(played.floorId, "the weapon run reaches floor two").toBe(2);
    expect(played.phase, `the weapon run ended as ${played.phase}`).toMatch(/^(victory|defeat)$/);
    expect(played.firstBossHit,
      `the ${roll} hit removed ${played.firstBossHit}, expected ${expected}`).toBe(expected);
    expect(played.firstBossHit, "the rolled weapon must beat the control blade").not.toBe(control);

    // Both terminal phases offer Play again; the control hit and the coin farming spend health
    // the reference walk does not, so the reset is what this route needs from here.
    await expect(page.locator("#screen")).toBeVisible();
    await page.getByRole("button", { name: "Play again" }).click();
    await expect(hud(page, "phase")).toHaveText("Selection");
    await chooseWanderer(page);
    await wire.pull(page);
    const nextRun = wire.view?.runId ?? null;
    expect(nextRun, "the new run gets its own identity").not.toBe(runBefore);
    expect(wire.view?.weapons.map((weapon) => weapon.definition),
      "a new run restores the starting loadout").toEqual(["blade", "wand"]);
    expect(wire.view?.weapons.map((weapon) => weapon.itemId),
      "a new run restarts the item allocator").toEqual([1, 2]);
    expect(wire.view?.weapons.every((weapon) => (weapon.modifiers ?? []).length === 0),
      "a new run starts both weapons unrolled").toBe(true);
    expect(wire.view?.activeWeaponSlot).toBe(0);
    await expect(hud(page, "weapon")).toHaveText("Blade");
    await expect(hud(page, "weapon-item")).toHaveText("Item 1");
    await expect(hud(page, "weapon-roll")).toHaveText("No modifier");
    expect(errors).toEqual([]);
  });

  test("buys ember_staff into the active slot and bolts floor two for five", async ({ page }) => {
    test.setTimeout(300_000);
    await startHost();
    const errors: string[] = [];
    page.on("pageerror", (error) => errors.push(String(error)));
    await recordWire(page);

    await openExpedition(page);
    await chooseWanderer(page);

    const wire = new Wire();
    await wire.pull(page);
    const runId = wire.view?.runId ?? null;
    expect(runId, "character selection must open a run").not.toBeNull();
    // A new run publishes the two catalogue weapons, in slots 0 and 1, and neither is magic.
    expect(wire.view?.weapons.map((weapon) => weapon.definition)).toEqual(["blade", "wand"]);
    expect(wire.view?.weapons.map((weapon) => weapon.itemId)).toEqual([1, 2]);
    expect(wire.view?.weapons.every((weapon) => weapon.magic === undefined),
      "an ordinary weapon publishes no magic flag").toBe(true);
    expect(wire.view?.activeWeaponSlot).toBe(0);

    // The staff replaces the weapon in the ACTIVE slot, so the wand's slot is selected first.
    await page.keyboard.press("2");
    await expect.poll(async () => { await wire.pull(page); return wire.view?.activeWeaponSlot; })
      .toBe(1);
    await expect(hud(page, "weapon")).toHaveText("Wand");
    await expect(hud(page, "weapon-item")).toHaveText("Item 2");
    await expect(hud(page, "weapon-roll")).toHaveText("No modifier");

    // The wand bolt on a full-health sentinel is the control: wand 2 plus keen_edge 2 removes
    // exactly 4 of its 5 health. The walk keeps the blade, so the wand's slower cadence is spent on
    // a 1-damage enemy instead of handing the warden a free strike that the next floor cannot pay.
    const regular = (current: Wire) => {
      const me = current.player();
      if (!me) return null;
      return [...current.enemies()].filter((actor) => !actor.boss)
        .sort((a, b) => Math.abs(a.x - me.x) + Math.abs(a.y - me.y)
          - Math.abs(b.x - me.x) - Math.abs(b.y - me.y))[0] ?? null;
    };
    const control = await firstBossHit(page, wire, 0, 1, regular);
    expect(control, "the control wand bolt removes wand 2 plus keen_edge 2").toBe(4);
    console.log(`[staff] control ${control} at ${wire.player()?.hp} HP, coins ${wire.coins()}`);

    // The reference walk's blade then reaches the floor-one boss and lands its first hit; the rest
    // of that fight is the shared swing. The wand's slot is selected again inside the shop.
    await equip(page, wire, 0);
    await firstBossHit(page, wire);
    const boss = wire.boss();
    if (!boss) throw new Error("the floor-one boss left before the shop could open");
    await swing(page, wire, boss.id, { dx: 1, dy: 0 });
    await expect(hud(page, "exit")).toHaveText(/Open/);

    // The boss death opens the exit and the shop in the same publication; the magic weapon is last.
    await expect.poll(async () => { await wire.pull(page); return wire.offers(); })
      .toContain("ember_staff");
    const offer = wire.view?.shopOffers?.find((entry) => entry.id === "ember_staff");
    if (!offer) throw new Error("the magic offer left the shop before it could be bought");
    expect(offer.price, "the shipped magic weapon costs six coins").toBe(6);
    const offerIds = wire.offers();
    expect(offerIds[offerIds.length - 1], "the magic weapon is listed last").toBe("ember_staff");

    // The shop states the engine's chain and previews no number of its own.
    const button = page.locator('button[data-offer="ember_staff"]');
    await expect(button).toBeVisible();
    await expect(button).toBeEnabled();
    await expect(button).toContainText("Ember staff");
    await expect(button).toContainText(`${offer.price} coins`);
    await expect(button).toContainText("arcs to a second nearby enemy");
    await expect(button).not.toContainText(/\d+ dmg|\d+ damage/);
    // Nothing is sold yet: make the wand's slot active so the purchase replaces it, and leave the
    // blade's item 1 in the other slot.
    await page.keyboard.press("2");
    await expect.poll(async () => { await wire.pull(page); return wire.view?.activeWeaponSlot; })
      .toBe(1);
    const beforeStaff = wire.view?.weapons.find((weapon) => weapon.slot === 1);
    expect(beforeStaff).toMatchObject({ definition: "wand", itemId: 2, modifiers: [] });
    expect(beforeStaff?.magic, "the wand must not carry the magic flag").toBeUndefined();

    // Five boss coins are one short of six, so the route earns the difference on this floor.
    await earnCoins(page, wire, offer.price);
    const coinsAtShop = wire.coins();
    expect(coinsAtShop, "the floor-one purse must cover the staff's published price")
      .toBeGreaterThanOrEqual(offer.price);
    expect(wire.coins(), "every defeat the wire counted must be the balance").toBe(wire.earned);
    await expect(hud(page, "coins")).toHaveText(String(coinsAtShop));
    console.log(`[staff] shop at ${wire.player()?.hp} HP, coins ${coinsAtShop}, ` +
      `earned ${wire.earned}`);

    await button.click();
    const afterPurchase = coinsAtShop - offer.price;
    await expect.poll(async () => { await wire.pull(page); return wire.view?.coins; })
      .toBe(afterPurchase);
    await expect.poll(async () => { await wire.pull(page); return wire.offers(); })
      .not.toContain("ember_staff");
    await expect(button).toHaveCount(0);
    await expect(hud(page, "coins")).toHaveText(String(afterPurchase));

    // The authoritative view after the purchase: the active slot holds the magic definition with
    // the closed `ranged` kind, the engine's item identity and no rolled modifier, while the blade
    // keeps item 1 and the inactive slot's own entry travels with it.
    await expect.poll(async () => {
      await wire.pull(page);
      return wire.view?.weapons.find((weapon) => weapon.slot === 1)?.definition ?? null;
    }).toBe("ember_staff");
    const weapons = wire.view?.weapons ?? [];
    const staff = weapons.find((weapon) => weapon.slot === 1);
    const blade = weapons.find((weapon) => weapon.slot === 0);
    if (!staff || !blade) throw new Error("the accepted purchase must publish both slots");
    expect(staff).toMatchObject({
      slot: 1, definition: "ember_staff", kind: "ranged", magic: true, damage: 3, range: 4,
      cooldownTicks: 24, modifiers: [],
    });
    expect(staff.itemId, "the engine allocates a run-local item id").toBeGreaterThan(2);
    expect(wire.view?.activeWeaponSlot, "the purchase keeps the chosen active slot").toBe(1);
    expect(blade).toMatchObject({
      slot: 0, definition: "blade", itemId: 1, kind: "melee", modifiers: [],
    });
    expect(blade.magic, "the untouched blade stays without the flag").toBeUndefined();
    expect(weapons, "the replacement leaves two weapon slots").toHaveLength(2);

    // The HUD names magic only from the published flag, and the identity is the engine's.
    await expect(hud(page, "weapon")).toHaveText("Ember staff");
    await expect(hud(page, "weapon-item")).toHaveText(`Item ${staff.itemId}`);
    await expect(hud(page, "weapon-roll")).toHaveText("No modifier");
    await expect(hud(page, "weapons").locator('li[data-slot="1"]'))
      .toHaveText(`2 · Ember staff — magic, 3 dmg, range 4 · No modifier`);
    await expect(hud(page, "weapons").locator('li[data-slot="0"]'))
      .toHaveText("1 · Blade — melee, 3 dmg, reach 1 · No modifier");

    // Reconnect inside the shop window: the same run, floor, balance, item and flag come back
    // from the server snapshot, and the bought offer stays withdrawn.
    const runBefore = wire.view?.runId;
    const floorBefore = wire.view?.floorId;
    const sessionBefore = wire.view?.session;
    await dropGameSocket(page);
    await expect.poll(async () => {
      await wire.pull(page);
      return wire.view !== null && wire.view.session !== sessionBefore;
    }, { timeout: 20_000 }).toBe(true);
    await expect(hud(page, "status")).toHaveText("Connected");
    expect(wire.view?.runId, "the reconnect keeps the run").toBe(runBefore);
    expect(wire.view?.floorId, "the reconnect keeps the floor").toBe(floorBefore);
    expect(wire.coins(), "the reconnect keeps the spent balance").toBe(afterPurchase);
    expect(wire.view?.weapons.find((weapon) => weapon.slot === 1),
      "the reconnect restores the same magic item").toEqual(staff);
    expect(wire.offers(), "the reconnect does not resurrect the bought staff")
      .not.toContain("ember_staff");
    await expect(page.locator('button[data-offer="ember_staff"]')).toHaveCount(0);
    await expect(hud(page, "weapon-item")).toHaveText(`Item ${staff.itemId}`);
    await expect(hud(page, "weapons")).toContainText("Ember staff — magic, 3 dmg, range 4");
    await expect(hud(page, "coins")).toHaveText(String(afterPurchase));
    await expect(hud(page, "exit")).toHaveText(/Open/);

    // Leave floor one: the staff is carried by the player, not by the shop window. The run-scoped
    // ledger's refusal to sell a weapon twice after a floor change is the native proof; here the
    // closed window lists no offer at all.
    const deadline = Date.now() + 20_000;
    while (Date.now() < deadline && wire.view?.floorId === floorBefore) {
      await page.keyboard.press("Enter");
      await sleep(150);
      await wire.pull(page);
    }
    expect(wire.view?.floorId, "the exit leads to floor two").toBe(2);
    expect(wire.view?.weapons.find((weapon) => weapon.slot === 1),
      "the floor change keeps the magic item").toEqual(staff);
    expect(wire.view?.weapons.find((weapon) => weapon.slot === 0)).toMatchObject({
      definition: "blade", itemId: 1, modifiers: [],
    });
    expect(wire.offers(), "the shop is empty outside its window").toEqual([]);
    expect(wire.view?.ticksUntilAbility, "the floor change readies the ability").toBe(0);

    // The first staff bolt on the floor-two boss is the measurement: staff 3 plus keen_edge 2 = 5,
    // one more than the wand control, with no ability use anywhere in the route.
    const played = await play(page, wire, { measureSlot: 1 });
    expect(played.floorId, "the magic run reaches floor two").toBe(2);
    expect(played.phase, `the magic run ended as ${played.phase}`).toMatch(/^(victory|defeat)$/);
    expect(played.firstBossHit,
      `the staff bolt removed ${played.firstBossHit}, the wand control removed ${control}`).toBe(5);
    expect(played.firstBossHit, "the staff must beat the wand control").toBe(control + 1);
    if (played.phase === "victory") {
      expect(wire.view?.ticksUntilAbility, "the route never used the ability").toBe(0);
    }

    // Both terminal phases offer Play again; the control hit and the coin farming spend health
    // the reference walk does not.
    await expect(page.locator("#screen")).toBeVisible();
    await page.getByRole("button", { name: "Play again" }).click();
    await expect(hud(page, "phase")).toHaveText("Selection");
    await chooseWanderer(page);
    await wire.pull(page);
    const nextRun = wire.view?.runId ?? null;
    expect(nextRun, "the new run gets its own identity").not.toBe(runBefore);
    expect(wire.view?.weapons.map((weapon) => weapon.definition),
      "a new run restores the starting loadout").toEqual(["blade", "wand"]);
    expect(wire.view?.weapons.map((weapon) => weapon.itemId),
      "a new run restarts the item allocator").toEqual([1, 2]);
    expect(wire.view?.weapons.every((weapon) => weapon.magic === undefined),
      "a new run starts without the magic flag").toBe(true);
    expect(wire.coins(), "a new run starts with an empty purse").toBe(0);
    await expect(hud(page, "weapon")).toHaveText("Blade");
    await expect(hud(page, "weapon-item")).toHaveText("Item 1");
    await expect(hud(page, "weapon-roll")).toHaveText("No modifier");
    await expect(hud(page, "weapons")).not.toContainText("Ember staff");
    expect(errors).toEqual([]);
  });

  test("buys focusing_lens, carries it to floor two and clears it with a new run", async ({ page }) => {
    test.setTimeout(300_000);
    await startHost();
    const errors: string[] = [];
    page.on("pageerror", (error) => errors.push(String(error)));
    await recordWire(page);

    await openExpedition(page);
    await chooseWanderer(page);

    const wire = new Wire();
    await wire.pull(page);
    const runId = wire.view?.runId ?? null;
    expect(runId, "character selection must open a run").not.toBeNull();

    // A new run publishes an empty acquired list, and the two starting item identities are
    // untouched: the innate `keen_edge` is never republished as an acquired passive.
    expect(wire.view?.acquiredPassives, "a new run owns no acquired passive").toEqual([]);
    expect(wire.view?.weapons.map((weapon) => weapon.itemId)).toEqual([1, 2]);
    await expect(hud(page, "passives")).toHaveText("No passive items acquired");

    // The blade hit on the floor-one boss is the control: blade 3 plus keen_edge 2.
    const control = await firstBossHit(page, wire);
    expect(control, "the control blade hit removes blade 3 plus keen_edge 2").toBe(5);

    const boss = wire.boss();
    if (!boss) throw new Error("the floor-one boss left before the shop could open");
    await swing(page, wire, boss.id, { dx: 1, dy: 0 });

    // The boss death opens the exit and the shop in the same publication; the passive is listed
    // before the magic staff, which stays last.
    await expect(hud(page, "exit")).toHaveText(/Open/);
    await expect.poll(async () => { await wire.pull(page); return wire.offers(); })
      .toContain("focusing_lens");
    const offer = wire.view?.shopOffers?.find((entry) => entry.id === "focusing_lens");
    if (!offer) throw new Error("the passive offer left the shop before it could be bought");
    expect(offer.price, "the shipped passive costs six coins").toBe(6);
    const offerIds = wire.offers();
    expect(offerIds.indexOf("focusing_lens"), "the passive is listed before the staff")
      .toBeLessThan(offerIds.indexOf("ember_staff"));

    // The shop names the item, the engine's 3/2 effect and the price the wire publishes.
    const button = page.locator('button[data-offer="focusing_lens"]');
    await expect(button).toBeVisible();
    await expect(button).toBeEnabled();
    await expect(button).toContainText("Focusing lens");
    await expect(button).toContainText(`${offer.price} coins`);
    await expect(button).toContainText("×3/2 damage to every weapon hit");
    // Nothing is owned yet: the HUD keeps the empty acquired list.
    await expect(hud(page, "passives")).toHaveText("No passive items acquired");
    const itemsBefore = wire.view?.weapons.map((weapon) => weapon.itemId);

    // Five boss coins are one short of six, so the route earns the difference on this floor.
    await earnCoins(page, wire, offer.price);
    const coinsAtShop = wire.coins();
    expect(coinsAtShop, "the floor-one purse must cover the passive's published price")
      .toBeGreaterThanOrEqual(offer.price);
    expect(wire.coins(), "every defeat the wire counted must be the balance").toBe(wire.earned);
    await expect(hud(page, "coins")).toHaveText(String(coinsAtShop));

    await button.click();
    const afterPurchase = coinsAtShop - offer.price;
    await expect.poll(async () => { await wire.pull(page); return wire.view?.coins; })
      .toBe(afterPurchase);
    await expect.poll(async () => { await wire.pull(page); return wire.offers(); })
      .not.toContain("focusing_lens");
    await expect(button).toHaveCount(0);
    await expect(hud(page, "coins")).toHaveText(String(afterPurchase));

    // The authoritative view after the purchase: exactly one acquired passive carrying the
    // engine's run-local item identity, and no weapon slot changed by the passive itself.
    await expect.poll(async () => {
      await wire.pull(page);
      return wire.view?.acquiredPassives?.length ?? 0;
    }).toBe(1);
    const acquired = wire.view?.acquiredPassives ?? [];
    const lens = acquired[0];
    if (!lens) throw new Error("the accepted purchase did not publish the passive");
    expect(acquired, "the passive is appended once").toHaveLength(1);
    expect(lens.definition).toBe("focusing_lens");
    expect(lens.itemId, "the engine allocates a run-local item id").toBeGreaterThan(2);
    expect(wire.view?.weapons.map((weapon) => weapon.itemId),
      "the passive never touches a weapon slot").toEqual(itemsBefore);
    await expect(hud(page, "passives")).toHaveText(`Focusing lens · Item ${lens.itemId}`);

    // Reconnect inside the shop window: the same run, floor, balance and acquired item return
    // from the server snapshot, and the bought offer stays withdrawn.
    const floorBefore = wire.view?.floorId;
    const sessionBefore = wire.view?.session;
    await dropGameSocket(page);
    await expect.poll(async () => {
      await wire.pull(page);
      return wire.view !== null && wire.view.session !== sessionBefore;
    }, { timeout: 20_000 }).toBe(true);
    await expect(hud(page, "status")).toHaveText("Connected");
    expect(wire.view?.runId, "the reconnect keeps the run").toBe(runId);
    expect(wire.view?.floorId, "the reconnect keeps the floor").toBe(floorBefore);
    expect(wire.coins(), "the reconnect keeps the spent balance").toBe(afterPurchase);
    expect(wire.view?.acquiredPassives, "the reconnect restores the same item").toEqual([lens]);
    expect(wire.offers(), "the reconnect does not resurrect the bought passive")
      .not.toContain("focusing_lens");
    await expect(hud(page, "passives")).toHaveText(`Focusing lens · Item ${lens.itemId}`);

    // Leave floor one: the passive is carried by the run, not by the shop window.
    const deadline = Date.now() + 20_000;
    while (Date.now() < deadline && wire.view?.floorId === floorBefore) {
      await page.keyboard.press("Enter");
      await sleep(150);
      await wire.pull(page);
    }
    expect(wire.view?.floorId, "the exit leads to floor two").toBe(2);
    expect(wire.view?.acquiredPassives, "the floor change keeps the acquired item")
      .toEqual([lens]);
    expect(wire.offers(), "the shop is empty outside its window").toEqual([]);
    await expect(hud(page, "passives")).toHaveText(`Focusing lens · Item ${lens.itemId}`);

    // One floor-two boss blade hit with the lens and no other bonus bought:
    // floor((blade 3 + keen_edge 2) * 3/2) = 7.
    const played = await play(page, wire);
    expect(played.floorId, "the passive run reaches floor two").toBe(2);
    expect(played.phase, `the passive run ended as ${played.phase}`).toMatch(/^(victory|defeat)$/);
    expect(played.firstBossHit,
      `the lens hit removed ${played.firstBossHit}, expected 7`).toBe(7);
    expect(played.firstBossHit, "the lens must beat the control blade").toBeGreaterThan(control);

    // Both terminal phases offer Play again; the control hit and coin farming spend health the
    // reference walk does not, so the reset is what this route needs from here.
    await expect(page.locator("#screen")).toBeVisible();
    await page.getByRole("button", { name: "Play again" }).click();
    await expect(hud(page, "phase")).toHaveText("Selection");
    await chooseWanderer(page);
    await wire.pull(page);
    const nextRun = wire.view?.runId ?? null;
    expect(nextRun, "the new run gets its own identity").not.toBe(runId);
    expect(wire.view?.acquiredPassives, "a new run starts with an empty inventory").toEqual([]);
    expect(wire.coins(), "a new run starts with an empty purse").toBe(0);
    await expect(hud(page, "passives")).toHaveText("No passive items acquired");
    expect(errors).toEqual([]);
  });

  // The build-choice slice on the same real host: the wanderer's seeded floor carries the rare
  // `duelist_coat` drop, restricted to the wanderer by the catalogue. The route reads the drop only
  // from the wire, walks to its tile, asks for the pickup with the keyboard, and checks the
  // authoritative item identity, its tier, the cleared drop and the HUD's tier and requirement.
  test("collects the seeded rare drop and shows its restriction and tier", async ({ page }) => {
    test.setTimeout(240_000);
    await startHost();
    const errors: string[] = [];
    page.on("pageerror", (error) => errors.push(String(error)));
    await recordWire(page);

    await openExpedition(page);
    await chooseWanderer(page);
    const wire = new Wire();
    await expect.poll(async () => { await wire.pull(page); return wire.view?.loot ?? null; })
      .not.toBeNull();
    await wire.pull(page);
    const drop = wire.view?.loot;
    if (!drop) throw new Error("the floor published no drop");
    expect(drop.definition, "the seeded drop is the catalogue's rare body item").toBe("duelist_coat");
    expect(drop.rarity, "the item's catalogue tier is rare").toBe("rare");
    expect(drop.characters, "the catalogue restriction travels with the drop").toEqual(["wanderer"]);

    // Before the pickup: the rarity is visible, the requirement is stated by the engine's data,
    // and neither a body item nor its item identity exists.
    await expect(hud(page, "loot")).toContainText("Duelist coat");
    await expect(hud(page, "loot-rarity")).toHaveText("rare");
    await expect(hud(page, "loot-hint")).toContainText("Requires Wanderer");
    expect(wire.view?.armor ?? null).toBeNull();
    await expect(hud(page, "armor")).toHaveText("None");
    await expect(page.locator('[data-block="loot"]')).toBeVisible();

    const walkToDrop = async (target: { x: number; y: number }): Promise<void> => {
      const deadline = Date.now() + 60_000;
      let facing: Vec = { dx: 1, dy: 0 };
      let held: string | null = null;
      let decisionTick = -1;
      const release = async () => {
        if (held !== null) { await page.keyboard.up(held); held = null; }
      };
      while (Date.now() < deadline) {
        await wire.pull(page);
        const view = wire.view;
        const me = wire.player();
        if (!view || !me) { await sleep(30); continue; }
        if (view.phase !== "running") throw new Error(`the run ended as ${view.phase} before the drop`);
        if (me.x === target.x && me.y === target.y) { await release(); return; }
        if (view.tick === decisionTick) { await sleep(5); continue; }
        decisionTick = view.tick;
        const route = firstStep(wire, (x, y) => x === target.x && y === target.y, true);
        if (!route) { await release(); await sleep(30); continue; }
        const ahead = { x: me.x + route.dx, y: me.y + route.dy };
        const blocker = wire.enemies().find((actor) => actor.x === ahead.x && actor.y === ahead.y);
        if (blocker) {
          await release();
          facing = await swing(page, wire, blocker.id, facing);
          continue;
        }
        if (view.ability && (view.ticksUntilAbility ?? 0) === 0
          && wire.enemies().some((actor) => Math.abs(actor.x - me.x) + Math.abs(actor.y - me.y)
            <= (view.ability?.radius ?? 0))) {
          await page.keyboard.press("e");
        }
        const key = keyFor(route);
        if (held !== key) { await release(); await page.keyboard.down(key); held = key; }
        facing = route;
        await sleep(15);
      }
      await release();
      throw new Error("the walk never reached the drop");
    };
    await walkToDrop(drop);

    // The engine, not the page, decides reach: standing on the drop enables the request, and
    // the keyboard sends the same `pickUpLoot` intent the button does.
    await expect(page.locator('[data-role="pickup"]')).toBeEnabled();
    await page.keyboard.press("g");
    await expect.poll(async () => { await wire.pull(page); return wire.view?.armor?.definition ?? null; })
      .toBe("duelist_coat");
    await expect.poll(async () => { await wire.pull(page); return wire.view?.loot ?? null; })
      .toBeNull();

    const equipped = wire.view?.armor;
    if (!equipped) throw new Error("the accepted pickup did not equip a body item");
    expect(equipped.itemId, "the pickup allocates the next run-local item id").toBeGreaterThan(2);
    expect(equipped.rarity, "the equipped body item keeps its catalogue tier").toBe("rare");
    // The collected rare item replaces nothing here (the wanderer starts unarmored) and the HUD
    // shows the engine's name, identity and tier; the drop block leaves the panel.
    await expect(hud(page, "armor")).toHaveText("Duelist coat");
    await expect(hud(page, "armor")).toHaveAttribute("data-item-id", String(equipped.itemId));
    await expect(hud(page, "armor-rarity")).toHaveText("· rare");
    await expect(page.locator('[data-block="loot"]')).toBeHidden();
    await expect(page.locator('[data-role="pickup"]')).toHaveCount(1);
    expect(errors).toEqual([]);
  });
});
