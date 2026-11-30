// Browser integration tests for the first playable slice: character selection, published
// movement, stale-delta rejection, focus loss, and recovery of the same run after a
// disconnect. The scripted peer in test-peer.ts speaks the v1 wire contract from
// contracts/first-slice.json, so the route runs without the native host.

import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { GameClientState, applyGameDelta, decodeGameMessage } from "../src/game";
import type { GameActor, Projectile } from "../src/game";
import { projectTile } from "../src/renderer";
import type { ClientMessage, Delta, Snapshot } from "../src/protocol";
import {
  deltaOf, expect, hud, openGame, selectWanderer, snapshotOf, test, wandererButton,
} from "./page";

type Fixture = {
  selection: Snapshot;
  select: ClientMessage;
  running: Snapshot;
  move: ClientMessage;
  beforeMove: Delta;
  moved: Delta;
  stale: Delta;
  resync: ClientMessage;
  recovered: Snapshot;
};

const fixture = (() => {
  const path = fileURLToPath(new URL("../../contracts/first-slice.json", import.meta.url));
  return JSON.parse(readFileSync(path, "utf8")) as Fixture;
})();

const WANDERER_START: GameActor = { id: 1, kind: "player", boss: false, definition: "wanderer", x: 1, y: 1, hp: 10 };

/** Counts the canvas pixels that carry the rendered floor and actor colours. */
function countWorldPixels(): { floor: number; player: number; enemy: number } {
  const canvas = document.querySelector<HTMLCanvasElement>("#world");
  if (!canvas) return { floor: 0, player: 0, enemy: 0 };
  const context = canvas.getContext("2d");
  if (!context) return { floor: 0, player: 0, enemy: 0 };
  const { data } = context.getImageData(0, 0, canvas.width, canvas.height);
  let floor = 0;
  let player = 0;
  let enemy = 0;
  for (let index = 0; index < data.length; index += 4) {
    const r = data[index];
    const g = data[index + 1];
    const b = data[index + 2];
    const a = data[index + 3];
    if (a === 0) continue;
    if (r > 60 && g > 150 && b > 190) player += 1;
    if (r > 190 && g < 160 && b < 150) enemy += 1;
    if (Math.abs(r - 42) < 14 && Math.abs(g - 54) < 14 && Math.abs(b - 72) < 16) floor += 1;
  }
  return { floor, player, enemy };
}

test.describe("wire contract and client state", () => {
  test("validates messages and applies deltas only against a matching base", () => {
    expect(snapshotOf(fixture.selection)).toMatchObject({ type: "snapshot", phase: "selection", session: 1, runId: null });

    const running = snapshotOf(fixture.running);
    const afterFirst = applyGameDelta(running, deltaOf(fixture.beforeMove));
    expect(afterFirst?.revision).toBe(3);
    expect(afterFirst?.entities.find((actor) => actor.id === 1)?.x).toBe(1);

    const afterMove = afterFirst ? applyGameDelta(afterFirst, deltaOf(fixture.moved)) : null;
    expect(afterMove?.entities.find((actor) => actor.id === 1)?.x).toBe(2);
    expect(afterMove?.tick).toBe(6);

    // The fixture's stale delta targets base 2 while the client already holds revision 4.
    expect(afterMove && applyGameDelta(afterMove, deltaOf(fixture.stale))).toBeNull();
    // Applying a delta never rewrites the baseline it was built from.
    expect(running.entities.find((actor) => actor.id === 1)?.x).toBe(1);

    const malformed = [
      "",
      "not json",
      "[]",
      JSON.stringify({ type: "snapshot" }),
      JSON.stringify({ ...fixture.moved, baseRevision: -1 }),
      JSON.stringify({ ...fixture.moved, upsert: [{ ...WANDERER_START, kind: "ghost" }] }),
      JSON.stringify({ ...fixture.running, floor: { rows: ["###", "##"] } }),
      JSON.stringify({ type: "error", code: "teapot" }),
      JSON.stringify({ type: "mystery" }),
    ];
    for (const payload of malformed) {
      expect(() => decodeGameMessage(payload), payload).toThrow(/Invalid server message/);
    }
  });

  test("requests one snapshot on a mismatch and waits until it arrives", () => {
    const running = snapshotOf(fixture.running);
    const beforeMove = deltaOf(fixture.beforeMove);
    const stale = deltaOf(fixture.stale);
    const recovered = snapshotOf(fixture.recovered);

    const state = new GameClientState();
    expect(state.views()).toHaveLength(0);
    state.replace(running);
    expect(state.views()).toHaveLength(1);

    expect(state.update(beforeMove)).toBe("applied");
    expect(state.views()).toHaveLength(2);
    expect(state.views()[0]?.revision).toBe(2);
    expect(state.views()[1]?.revision).toBe(3);

    expect(state.update(stale)).toBe("requestResync");
    expect(state.update(stale)).toBe("waiting");
    expect(state.views()[1]?.revision).toBe(3);

    // A snapshot ends the wait and resets interpolation history.
    state.replace(recovered);
    expect(state.views()).toHaveLength(1);
    expect(state.views()[0]?.entities.find((actor) => actor.id === 1)?.x).toBe(2);
  });

  test("projects tiles into an isometric diamond grid", () => {
    expect(projectTile(0, 0, 64, 32)).toEqual({ x: 0, y: 0 });
    expect(projectTile(1, 0, 64, 32)).toEqual({ x: 32, y: 16 });
    expect(projectTile(0, 1, 64, 32)).toEqual({ x: -32, y: 16 });
    expect(projectTile(2, 3, 64, 32)).toEqual({ x: -32, y: 80 });
  });
});

/** Counts the bright projectile core the renderer paints from the published shot. */
function countProjectilePixels(): number {
  const canvas = document.querySelector<HTMLCanvasElement>("#world");
  if (!canvas) return 0;
  const context = canvas.getContext("2d");
  if (!context) return 0;
  const { data } = context.getImageData(0, 0, canvas.width, canvas.height);
  let pixels = 0;
  for (let index = 0; index < data.length; index += 4) {
    const r = data[index];
    const g = data[index + 1];
    const b = data[index + 2];
    const a = data[index + 3];
    if (a > 0 && r > 230 && g < 130 && b > 190) pixels += 1;
  }
  return pixels;
}

test("decodes a projectile from the wire and draws its published tile", async ({ page, peer }) => {
  const projectile: Projectile = {
    id: 9,
    owner: 2,
    x: 2,
    y: 1,
    dx: 1,
    dy: 0,
    telegraphTicks: 5,
    lifetimeTicks: 6,
  };
  const payload = {
    type: "snapshot", session: 1, runId: 1, floorId: 1, tick: 4, revision: 2, ack: 0,
    phase: "running",
    floor: { rows: ["#####", "#...#", "#...#", "#####"] },
    playerId: 1,
    characters: ["wanderer"],
    entities: [
      { id: 1, kind: "player", boss: false, definition: "wanderer", x: 1, y: 1, hp: 10 },
      { id: 2, kind: "enemy", boss: false, definition: "slinger", x: 3, y: 2, hp: 4 },
    ],
    weapons: [],
    activeWeaponSlot: -1,
    playerHealth: 10,
    ticksUntilAttack: 0,
    exitAvailable: false,
    projectiles: [projectile],
  };
  const decoded = snapshotOf(payload);
  expect(decoded.projectiles).toEqual([projectile]);

  await openGame(page, peer);
  await selectWanderer(page);
  peer.sendSnapshotWithProjectiles([projectile]);
  await expect.poll(() => page.evaluate(countProjectilePixels)).toBeGreaterThan(20);
});

test("shows the character choice and draws the isometric floor", async ({ page, peer }) => {
  await openGame(page, peer);

  await expect(hud(page, "phase")).toHaveText("Selection");
  await expect(hud(page, "tile")).toHaveText("—");
  const button = wandererButton(page);
  await expect(button).toBeVisible();
  await expect(button).toHaveText("Wanderer");

  await selectWanderer(page);

  const select = peer.commands().find((command) => command.intent.kind === "selectCharacter");
  expect(select).toMatchObject({
    session: 1,
    runId: null,
    seq: 1,
    intent: { kind: "selectCharacter", definition: "wanderer" },
  });

  await expect(hud(page, "run")).toHaveText("1");
  await expect(hud(page, "floor")).toHaveText("1");
  await expect(hud(page, "player")).toHaveText("Wanderer · 10 HP");
  await expect(hud(page, "tile")).toHaveText("1, 1");

  await expect.poll(async () => {
    const counts = await page.evaluate(countWorldPixels);
    return counts.player > 50 && counts.enemy > 50 && counts.floor > 500;
  }).toBe(true);
});

test("sends movement intent and follows the position the engine publishes", async ({ page, peer }) => {
  await openGame(page, peer);
  await selectWanderer(page);
  await expect(hud(page, "tile")).toHaveText("1, 1");

  await page.keyboard.down("ArrowRight");
  await expect(hud(page, "tile")).toHaveText("2, 1");

  const move = peer.commands().find((command) => command.intent.kind === "setMovement");
  expect(move).toMatchObject({ session: 1, runId: 1, seq: 2, intent: { kind: "setMovement", dx: 1, dy: 0 } });

  await page.keyboard.up("ArrowRight");
  await expect.poll(() => peer.movementIntents().at(-1)).toEqual({ kind: "setMovement", dx: 0, dy: 0 });

  // (3, 1) holds the sentinel, so the engine keeps the player at (2, 1).
  await page.keyboard.press("d");
  await expect.poll(() => peer.movementIntents().filter((intent) => intent.dx === 1).length).toBe(2);
  await expect(hud(page, "tick")).toHaveText(String(peer.currentTick));
  await expect(hud(page, "tile")).toHaveText("2, 1");
});

test("keeps the last view on a stale delta and recovers from one snapshot", async ({ page, peer }) => {
  await openGame(page, peer);
  await selectWanderer(page);
  await page.keyboard.press("ArrowRight");
  await expect(hud(page, "tile")).toHaveText("2, 1");

  const tickBefore = await hud(page, "tick").textContent();
  const jump: GameActor = { id: 1, kind: "player", boss: false, definition: "wanderer", x: 4, y: 3, hp: 10 };
  peer.sendStaleDelta(jump);
  peer.sendStaleDelta(jump);

  // Exactly one resync, and the stale positions never reach the view.
  await expect.poll(() => peer.resyncCount()).toBe(1);
  await expect(hud(page, "tile")).toHaveText("2, 1");
  await expect(hud(page, "tick")).toHaveText(tickBefore ?? "");

  // The peer answers the resync with a snapshot; newer deltas apply again afterwards.
  peer.sendDelta([{ ...WANDERER_START, x: 2, y: 2 }]);
  await expect(hud(page, "tile")).toHaveText("2, 2");
});

test("clears held movement on key release and on window blur", async ({ page, peer }) => {
  await openGame(page, peer);
  await selectWanderer(page);

  await page.keyboard.down("ArrowRight");
  await expect.poll(() => peer.movementIntents().at(-1)).toEqual({ kind: "setMovement", dx: 1, dy: 0 });

  await page.keyboard.up("ArrowRight");
  await expect.poll(() => peer.movementIntents().at(-1)).toEqual({ kind: "setMovement", dx: 0, dy: 0 });

  peer.clearReceived();
  await page.keyboard.down("ArrowUp");
  await expect.poll(() => peer.movementIntents().length).toBe(1);
  await page.evaluate(() => {
    window.dispatchEvent(new Event("blur"));
  });
  await expect.poll(() => peer.movementIntents().at(-1)).toEqual({ kind: "setMovement", dx: 0, dy: 0 });
  expect(peer.movementIntents()).toHaveLength(2);
});

test("recovers the same run after a disconnect and discards old inputs", async ({ page, peer }) => {
  await openGame(page, peer);
  await selectWanderer(page);
  await page.keyboard.press("ArrowRight");
  await expect(hud(page, "tile")).toHaveText("2, 1");

  // A key held across the drop must not be replayed into the new session.
  await page.keyboard.down("ArrowRight");
  await expect.poll(() => peer.movementIntents().filter((intent) => intent.dx === 1).length).toBe(2);
  const previousSession = peer.currentSession;

  peer.terminate();
  await expect.poll(() => peer.currentSession, { timeout: 15_000 }).toBe(previousSession + 1);
  await expect(hud(page, "status")).toHaveText("Connected", { timeout: 15_000 });
  await expect(hud(page, "run")).toHaveText("1");
  await expect(hud(page, "tile")).toHaveText("2, 1");
  expect(peer.commands().filter((command) => command.session === peer.currentSession)).toHaveLength(0);

  await page.keyboard.up("ArrowRight");
  await expect.poll(
    () => peer.commands().filter((command) => command.session === peer.currentSession).length,
  ).toBe(1);
  const release = peer.commands().find((command) => command.session === peer.currentSession);
  expect(release).toMatchObject({ seq: 1, runId: 1, intent: { kind: "setMovement", dx: 0, dy: 0 } });

  await page.keyboard.press("ArrowLeft");
  await expect(hud(page, "tile")).toHaveText("1, 1");
});
