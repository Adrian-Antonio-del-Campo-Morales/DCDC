// End-to-end checks against the real native host over its WebSocket. Nothing is scripted
// here: every position and tick comes from the messages the engine publishes, and the
// movement cadence (one tile every six ticks) is made explicit by waiting on published
// ticks instead of wall-clock delays.
//
// Preconditions:
//   * The native host is running and listening (DCDC_HOST_URL, default ws://127.0.0.1:8765/).
//   * The host is in the selection phase: this route starts by choosing a character, so a
//     leftover run from an earlier session must be cleared by restarting the host.
//
// Run with `npm run test:native`. When no host is listening the suite reports a skip with
// the URL it tried, rather than failing on a hidden timeout.

import { expect, test, type Page } from "@playwright/test";
import { connect } from "node:net";
import { hud, wandererButton } from "./page";

const HOST_URL = process.env.DCDC_HOST_URL ?? "ws://127.0.0.1:8765/";
const SOCKET_HOOK = "__dcdcSockets";

/** Fixture floor from contracts/first-slice.json: "#" is solid. */
const FLOOR_ROWS = ["#####", "#...#", "#.#.#", "#...#", "#####"];
const SENTINEL = { x: 3, y: 1 };
/** One movement attempt happens every sixth global tick. */
const TICKS_PER_STEP = 6;

type Tile = { x: number; y: number };

const DIRECTIONS = [
  { key: "ArrowRight", dx: 1, dy: 0 },
  { key: "ArrowLeft", dx: -1, dy: 0 },
  { key: "ArrowDown", dx: 0, dy: 1 },
  { key: "ArrowUp", dx: 0, dy: -1 },
];

function hostEndpoint(): { host: string; port: number } {
  const url = new URL(HOST_URL);
  const port = url.port ? Number(url.port) : url.protocol === "wss:" ? 443 : 80;
  return { host: url.hostname, port };
}

function hostListening(): Promise<boolean> {
  const { host, port } = hostEndpoint();
  return new Promise((resolve) => {
    const socket = connect({ host, port });
    let settled = false;
    const settle = (result: boolean) => {
      if (settled) return;
      settled = true;
      socket.destroy();
      resolve(result);
    };
    socket.setTimeout(1_500, () => settle(false));
    socket.once("connect", () => settle(true));
    socket.once("error", () => settle(false));
  });
}

async function readNumber(page: Page, role: string): Promise<number> {
  const text = (await hud(page, role).innerText()).trim();
  const value = Number(text);
  if (!Number.isFinite(value)) throw new Error(`HUD "${role}" shows "${text}", expected a number.`);
  return value;
}

async function readTile(page: Page): Promise<Tile> {
  const text = (await hud(page, "tile").innerText()).trim();
  const match = /^(-?\d+),\s*(-?\d+)$/.exec(text);
  if (!match) throw new Error(`HUD "tile" shows "${text}", expected "x, y".`);
  return { x: Number(match[1]), y: Number(match[2]) };
}

/** Wait for a published tick to advance by `ticks` since `from`. */
async function waitForTickAdvance(page: Page, from: number, ticks: number, timeout = 20_000): Promise<number> {
  const deadline = Date.now() + timeout;
  let current = from;
  while (Date.now() < deadline) {
    current = await readNumber(page, "tick").catch(() => from);
    if (current >= from + ticks) return current;
    await page.waitForTimeout(50);
  }
  throw new Error(`HUD tick reached ${current}, expected at least ${from + ticks} within ${timeout} ms.`);
}

/** Hold a key until the engine publishes the expected tile, then release it. */
async function walkTo(page: Page, key: string, expected: Tile, timeout = 20_000): Promise<void> {
  await page.keyboard.down(key);
  try {
    await expect.poll(() => readTile(page), { timeout }).toEqual(expected);
  } finally {
    await page.keyboard.up(key);
  }
}

/** Watch the tile for `ticks` published ticks, failing as soon as the player moves. */
async function expectStationaryFor(page: Page, expected: Tile, ticks: number): Promise<number> {
  const from = await readNumber(page, "tick");
  const deadline = Date.now() + 30_000;
  let current = from;
  while (Date.now() < deadline) {
    expect(await readTile(page), "the player moved without new input").toEqual(expected);
    current = await readNumber(page, "tick");
    if (current >= from + ticks) return current;
    await page.waitForTimeout(50);
  }
  throw new Error(`HUD tick reached ${current}, expected at least ${from + ticks} within 30 s.`);
}

/** First neighbour that is floor and not occupied, so a new pulse must produce a move. */
function choosePulse(origin: Tile): string {
  for (const direction of DIRECTIONS) {
    const target = { x: origin.x + direction.dx, y: origin.y + direction.dy };
    const row = FLOOR_ROWS[target.y];
    if (row === undefined) continue;
    if (row.charAt(target.x) !== ".") continue;
    if (target.x === SENTINEL.x && target.y === SENTINEL.y) continue;
    return direction.key;
  }
  throw new Error(`No free neighbour for the player at (${origin.x}, ${origin.y}).`);
}

/** Hold a key until the published tile leaves `origin`, then release immediately.
 *  Holding longer than the first step can carry the player past a corridor tile the
 *  fixture cannot stop, so callers assert one step instead of an exact destination. */
async function moveUntilChanged(page: Page, key: string, origin: Tile, timeout = 20_000): Promise<Tile> {
  await page.keyboard.down(key);
  try {
    const deadline = Date.now() + timeout;
    while (Date.now() < deadline) {
      const tile = await readTile(page);
      if (tile.x !== origin.x || tile.y !== origin.y) return tile;
      await page.waitForTimeout(50);
    }
    throw new Error(`The player stayed at (${origin.x}, ${origin.y}) after pressing ${key}.`);
  } finally {
    await page.keyboard.up(key);
  }
}

/** Close the live socket from inside the page, as an interrupted transport would. */
async function dropSocket(page: Page): Promise<void> {
  const dropped = await page.evaluate((hook) => {
    const sockets = (window as unknown as Record<string, unknown>)[hook] as WebSocket[] | undefined;
    const socket = sockets?.[sockets.length - 1];
    if (!socket) return false;
    socket.close();
    return true;
  }, SOCKET_HOOK);
  expect(dropped, "no live WebSocket was tracked in the page").toBe(true);
}

let available = false;

test.beforeAll(async () => {
  available = await hostListening();
  if (!available) {
    console.warn(
      `[native] No host is listening on ${HOST_URL}: skipping the native route. ` +
      "Start the host for the first slice, then rerun `npm run test:native`.",
    );
  }
});

test.beforeEach(() => {
  test.skip(!available, `The native host is not listening on ${HOST_URL}. Start it (see engine/HOST.md) and rerun npm run test:native.`);
});

test("native route: selection, movement, collision, and recovery without residual movement", async ({ page }) => {
  // Track the page's sockets from the first script on, so the test can cut the transport
  // without adding a test hook to the client itself.
  await page.addInitScript((hook: string) => {
    const Native = window.WebSocket;
    const tracked: WebSocket[] = [];
    class TrackedWebSocket extends Native {
      constructor(url: string | URL, protocols?: string | string[]) {
        super(url, protocols);
        tracked.push(this);
      }
    }
    (window as unknown as Record<string, unknown>)[hook] = tracked;
    (window as unknown as { WebSocket: unknown }).WebSocket = TrackedWebSocket;
  }, SOCKET_HOOK);

  await page.goto(`/?ws=${encodeURIComponent(HOST_URL)}`);
  await expect(hud(page, "status")).toHaveText("Connected", { timeout: 20_000 });
  await expect(
    hud(page, "phase"),
    "The native host already holds a run. Restart it so this route starts in the selection phase.",
  ).toHaveText("Selection");

  await test.step("selects wanderer from the published selection view", async () => {
    await wandererButton(page).click();
    await expect(hud(page, "phase")).toHaveText("Running", { timeout: 20_000 });
    await expect(hud(page, "run")).toHaveText("1");
    await expect(hud(page, "floor")).toHaveText("1");
    await expect.poll(() => readTile(page)).toEqual({ x: 1, y: 1 });
  });

  await test.step("moves one tile only after the engine publishes it", async () => {
    const tickBefore = await readNumber(page, "tick");
    await walkTo(page, "ArrowRight", { x: 2, y: 1 });
    const tickAfter = await readNumber(page, "tick");
    expect(tickAfter, "the published tick must advance before the tile changes").toBeGreaterThan(tickBefore);
  });

  await test.step("blocks the step into the sentinel for two movement opportunities", async () => {
    const tickBefore = await readNumber(page, "tick");
    await page.keyboard.down("ArrowRight");
    try {
      await waitForTickAdvance(page, tickBefore, TICKS_PER_STEP * 2);
    } finally {
      await page.keyboard.up("ArrowRight");
    }
    await expect.poll(() => readTile(page)).toEqual({ x: 2, y: 1 });
  });

  await test.step("walks to the open corridor", async () => {
    // (1, 3) has two free tiles to the right, so leftover input would be visible.
    await walkTo(page, "ArrowLeft", { x: 1, y: 1 });
    await walkTo(page, "ArrowDown", { x: 1, y: 3 });
  });

  const sessionBefore = await readNumber(page, "session");
  let preCut: Tile;
  let recovery: Tile;

  await test.step("drops the socket with a direction held and a free tile ahead", async () => {
    await page.keyboard.down("ArrowRight");
    await expect.poll(() => readTile(page)).toEqual({ x: 1, y: 3 });
    preCut = await readTile(page);
    await dropSocket(page);
  });

  await test.step("reconnects into the same run", async () => {
    await expect.poll(() => readNumber(page, "session"), { timeout: 30_000 }).toBeGreaterThan(sessionBefore);
    await expect(hud(page, "status")).toHaveText("Connected", { timeout: 20_000 });
    await expect(hud(page, "run")).toHaveText("1");
    await expect(hud(page, "phase")).toHaveText("Running");
    // The cut tick can vary, so the recovery position comes from the snapshot itself.
    recovery = await readTile(page);
    // Cleared input allows at most the one step that could have started before the host
    // saw the close; a direction that survived the drop would have run the two-tile
    // corridor to its end during the reconnect delay.
    expect(recovery.y, "the player left the corridor after the drop").toBe(preCut.y);
    expect(recovery.x, "the player kept moving after the drop without new input")
      .toBeLessThanOrEqual(preCut.x + 1);
  });

  await test.step("stays put for two movement opportunities without fresh input", async () => {
    await expectStationaryFor(page, recovery, TICKS_PER_STEP * 2);
  });

  await test.step("moves again on a fresh key press", async () => {
    await page.keyboard.up("ArrowRight");
    const moved = await moveUntilChanged(page, choosePulse(recovery), recovery);
    expect(
      Math.abs(moved.x - recovery.x) + Math.abs(moved.y - recovery.y),
      "the player must answer with a single step",
    ).toBe(1);
  });

  await test.step("keeps the session and run identifiers consistent", async () => {
    await expect(hud(page, "run")).toHaveText("1");
    expect(await readNumber(page, "session")).toBeGreaterThan(sessionBefore);
  });
});
