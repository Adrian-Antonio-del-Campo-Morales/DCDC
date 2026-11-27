// Shared harness for the browser specs: the HUD locators, the fixture that runs one
// scripted peer per test, the two steps every route starts with, and the decoders the
// state tests unwrap. Nothing here asserts on behaviour; the specs keep their own
// expectations.

import { expect, test as base, type Page } from "@playwright/test";
import { decodeGameMessage, type GameDelta, type GameSnapshot } from "../src/game";
import { TestPeer } from "./test-peer";

/** One scripted peer per test that asks for it, so the pure state tests start no server. */
export const test = base.extend<{ peer: TestPeer }>({
  peer: async ({}, use) => {
    const peer = await TestPeer.start();
    await use(peer);
    await peer.close();
  },
});

export { expect };

/** Locator for one published HUD field. */
export const hud = (page: Page, role: string) => page.locator(`[data-role="${role}"]`);

/** The selection screen's character button. */
export const wandererButton = (page: Page) => page.locator('#screen button[data-character="wanderer"]');

/** Open the client against the scripted peer and wait for the handshake to finish. */
export async function openGame(page: Page, peer: TestPeer): Promise<void> {
  await page.goto(`/?ws=ws://127.0.0.1:${peer.port}/`);
  await expect(hud(page, "status")).toHaveText("Connected");
}

/** Choose the only character the fixture publishes. */
export async function selectWanderer(page: Page): Promise<void> {
  await wandererButton(page).click();
  await expect(hud(page, "phase")).toHaveText("Running");
}

/** Decode one payload the way the socket does, then unwrap it for the assertions. */
export function snapshotOf(payload: unknown, label = "message"): GameSnapshot {
  const decoded = decodeGameMessage(JSON.stringify(payload));
  if (decoded.kind !== "snapshot") throw new Error(`${label} is not a snapshot`);
  return decoded.message as GameSnapshot;
}

export function deltaOf(payload: unknown, label = "message"): GameDelta {
  const decoded = decodeGameMessage(JSON.stringify(payload));
  if (decoded.kind !== "delta") throw new Error(`${label} is not a delta`);
  return decoded.message as GameDelta;
}
