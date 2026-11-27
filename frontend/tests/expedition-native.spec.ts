// Two-floor expedition against the real engine. The spec starts dcdc_host.exe on its own
// port, plays the published run through the browser client with keyboard input only, and
// fails unless the victory screen appears. Every position, hit and phase comes from the
// engine: the spec reads the page's own socket and presses keys, nothing else.
//
// The walk is the reference one from engine/HOST.md: hold the direction toward the floor
// boss, kill whatever blocks the step, take the exit when it opens. It never waits for a
// "safe" moment, because a slower walker is simply a bigger target.

import { spawn, type ChildProcess } from "node:child_process";
import { existsSync } from "node:fs";
import { connect } from "node:net";
import { delimiter } from "node:path";
import { fileURLToPath } from "node:url";
import type { Page } from "@playwright/test";
import {
  applyGameDelta, decodeGameMessage, type GameActor, type GameDelta, type GameSnapshot,
} from "../src/game";
import { expect, hud, test } from "./page";

const PORT = 8790;
/** Fixed seed for the recorded run; override only to look for a friendlier floor. */
const SEED = Number(process.env.DCDC_EXPEDITION_SEED ?? 2);
const HOST_URL = `ws://127.0.0.1:${PORT}/`;
const EXE = process.env.DCDC_HOST_EXE ?? fileURLToPath(new URL(
  "../../build/host-agent/dcdc_host" + (process.platform === "win32" ? ".exe" : ""), import.meta.url));
const ROOT = fileURLToPath(new URL("../..", import.meta.url));
const MSYS2_BIN = "C:/msys64/mingw64/bin";
const BUDGET_MS = 150_000;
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

  private ingest(text: string): void {
    const decoded = decodeGameMessage(text);
    if (decoded.kind === "snapshot") this.view = decoded.message as GameSnapshot;
    else if (decoded.kind === "delta" && this.view) {
      this.view = applyGameDelta(this.view, decoded.message as GameDelta) ?? this.view;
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
}

type Vec = { dx: number; dy: number };
const WAND_RANGE = 5;
const keyFor = (direction: Vec) => KEY[`${direction.dx},${direction.dy}` as keyof typeof KEY];

/** Shared row or column, inside the wand's reach, with nothing between. */
function inLine(wire: Wire, me: GameActor, target: GameActor): boolean {
  const dx = target.x - me.x;
  const dy = target.y - me.y;
  if (dx !== 0 && dy !== 0) return false;
  const distance = Math.abs(dx) + Math.abs(dy);
  if (distance < 2 || distance > WAND_RANGE) return false;
  const stepX = Math.sign(dx);
  const stepY = Math.sign(dy);
  for (let offset = 1; offset < distance; offset += 1) {
    const x = me.x + stepX * offset;
    const y = me.y + stepY * offset;
    const between = wire.view?.entities.some(
      (actor) => actor.id !== me.id && actor.id !== target.id && actor.x === x && actor.y === y,
    );
    if (solid(wire, x, y) || between) return false;
  }
  return true;
}

function aimAt(me: GameActor, target: GameActor): Vec {
  if (target.x === me.x) return { dx: 0, dy: Math.sign(target.y - me.y) };
  return { dx: Math.sign(target.x - me.x), dy: 0 };
}

async function equip(page: Page, wire: Wire, slot: number): Promise<void> {
  for (let attempt = 0; attempt < 3; attempt += 1) {
    if (wire.view?.activeWeaponSlot === slot) return;
    await page.keyboard.press(slot === 0 ? "1" : "2");
    await sleep(30);
    await wire.pull(page);
  }
}

function solid(wire: Wire, x: number, y: number): boolean {
  const rows = wire.view?.floor?.rows ?? [];
  if (y < 0 || y >= rows.length) return true;
  const row = rows[y];
  if (x < 0 || x >= row.length) return true;
  return row[x] === "#";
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

type Played = {
  phase: GameSnapshot["phase"] | undefined;
  floorId: number | null | undefined;
  health: number | undefined;
  bossAlive: boolean;
  tick: number | undefined;
};

/** Play until the run reaches a terminal phase, holding the route to the floor boss. */
async function play(page: Page, wire: Wire): Promise<Played> {
  const deadline = Date.now() + BUDGET_MS;
  let seen = "";
  let facing: Vec = { dx: 1, dy: 0 };
  let held: string | null = null;
  const release = async () => {
    if (held === null) return;
    await page.keyboard.up(held);
    held = null;
  };

  while (Date.now() < deadline) {
    await wire.pull(page);
    const view = wire.view;
    if (!view) {
      await sleep(30);
      continue;
    }
    const me = wire.player();
    const state = `floor ${view.floorId} hp ${view.playerHealth} enemies ${wire.enemies().length} exit ${view.exitAvailable}`;
    if (state !== seen) {
      console.log(`[walk] ${state} at ${me ? `${me.x},${me.y}` : "?"} tick ${view.tick}`);
      seen = state;
    }
    if (view.phase === "victory" || view.phase === "defeat") break;
    if (!me) {
      await sleep(30);
      continue;
    }

    if (view.exitAvailable) {
      await release();
      await page.keyboard.press("Enter");
      await sleep(250);
      continue;
    }

    const enemies = wire.enemies();
    if (enemies.length === 0) {
      await sleep(40);
      continue;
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
      await equip(page, wire, 0);
      facing = await swing(page, wire, adjacent.id, facing);
      continue;
    }
    const goalFor = (actor: GameActor) => (x: number, y: number) =>
      Math.abs(x - actor.x) + Math.abs(y - actor.y) === 1;
    // Actors do not block the search: a body on the next tile is hit, not walked around.
    const target = boss ?? nearest;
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
      await equip(page, wire, 0);
      facing = await swing(page, wire, blocker.id, facing);
      continue;
    }

    // Soften the boss from the wand's reach while closing in: a swing it never lands
    // saves as much health as a faster kill.
    if (boss && Math.abs(boss.x - me.x) + Math.abs(boss.y - me.y) <= WAND_RANGE && inLine(wire, me, boss)) {
      const aim = aimAt(me, boss);
      if (facing.dx !== aim.dx || facing.dy !== aim.dy) {
        await release();
        await page.keyboard.press(keyFor(aim));
        facing = aim;
      }
      await equip(page, wire, 1);
      await page.keyboard.press("Space");
      await sleep(15);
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
    await sleep(15);
  }

  await release();
  return {
    phase: wire.view?.phase,
    floorId: wire.view?.floorId,
    health: wire.view?.playerHealth,
    bossAlive: wire.enemies().some((actor) => actor.boss),
    tick: wire.view?.tick,
  };
}

let host: ChildProcess | null = null;
let hostLog = "";

async function startHost(): Promise<void> {
  hostLog = "";
  host = spawn(
    EXE,
    ["--content", "data", "--scenario", "expedition", "--seed", String(SEED), "--port", String(PORT)],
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

function stopHost(): void {
  host?.kill();
  host = null;
}

test.describe("two-floor expedition against the real engine", () => {
  // The walk presses keys on a wall clock, so its timing varies between runs. Each attempt
  // gets a fresh host with the same seed, which keeps the check repeatable.
  test.beforeEach(async () => {
    test.skip(!built, `No host binary at ${EXE}. Build it first; see engine/HOST.md.`);
    await startHost();
  });

  test.afterEach(() => {
    stopHost();
  });

  test("plays both floors to the victory screen", async ({ page }) => {
    test.setTimeout(180_000);
    const errors: string[] = [];
    page.on("pageerror", (error) => errors.push(String(error)));
    // Record only the game socket: the Vite dev client opens its own WebSocket for HMR.
    await page.addInitScript((gameHost: string) => {
      const Native = window.WebSocket;
      const wire: string[] = [];
      (window as unknown as { __wire: string[] }).__wire = wire;
      class Tracked extends Native {
        constructor(...args: ConstructorParameters<typeof Native>) {
          super(...args);
          if (!String(args[0]).startsWith(gameHost)) return;
          this.addEventListener("message", (event) => wire.push(String(event.data)));
        }
      }
      (window as unknown as { WebSocket: unknown }).WebSocket = Tracked;
    }, HOST_URL);

    await page.goto(`/?ws=${encodeURIComponent(HOST_URL)}`);
    await expect(hud(page, "status")).toHaveText("Connected", { timeout: 20_000 });
    await expect(hud(page, "phase")).toHaveText("Selection", { timeout: 20_000 });

    await page.locator('#screen button[data-character="wanderer"]').click();
    await expect(hud(page, "phase")).toHaveText("Running", { timeout: 20_000 });

    const wire = new Wire();
    const played = await play(page, wire);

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
});
