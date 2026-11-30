// Expedition checks: weapon switching, combat damage, the floor exit, the boss fight, the
// victory and defeat screens, and reconnection in the middle of combat. They run against the
// scripted peer in test-peer.ts, which owns the rules the client must not.

import { readFileSync } from "node:fs";

import type { Page } from "@playwright/test";
import {
  FINAL_ENCOUNTER_DEFINITION, GameClientState, applyGameDelta, bossOf, decodeGameMessage,
  type GameClientMessage, type GameDelta, type GameSnapshot,
} from "../src/game";
import {
  deltaOf, expect, hud, openGame, selectWanderer, snapshotOf, test,
} from "./page";

/** Count canvas pixels for one actor colour, so removal is visible in the drawing too. */
async function countColour(page: Page, colour: "enemy" | "boss"): Promise<number> {
  return page.evaluate((name) => {
    const canvas = document.querySelector<HTMLCanvasElement>("#world");
    const context = canvas?.getContext("2d");
    if (!canvas || !context) return 0;
    const { data } = context.getImageData(0, 0, canvas.width, canvas.height);
    let count = 0;
    for (let index = 0; index < data.length; index += 4) {
      if (data[index + 3] === 0) continue;
      const r = data[index];
      const g = data[index + 1];
      const b = data[index + 2];
      if (name === "enemy" && r > 190 && g < 160 && b < 150) count += 1;
      if (name === "boss" && r > 220 && g > 170 && b < 120) count += 1;
    }
    return count;
  }, colour);
}

test("switches weapons and cuts down the sentinel", async ({ page, peer }) => {
  await openGame(page, peer);
  await selectWanderer(page);

  await test.step("shows the loadout the server published", async () => {
    await expect(hud(page, "weapon")).toHaveText("Iron sword");
    await expect(hud(page, "weapons")).toContainText("Iron sword");
    await expect(hud(page, "weapons")).toContainText("Short bow");
    await expect(hud(page, "attack")).toHaveText("Ready");
  });

  await test.step("switches with the number keys and with Q", async () => {
    await page.keyboard.press("2");
    await expect(hud(page, "weapon")).toHaveText("Short bow");
    expect(peer.view().activeWeaponSlot).toBe(1);

    await page.keyboard.press("q");
    await expect(hud(page, "weapon")).toHaveText("Iron sword");
    expect(peer.view().activeWeaponSlot).toBe(0);
  });

  await test.step("damages and then removes the enemy", async () => {
    await page.keyboard.press("ArrowRight");
    await expect(hud(page, "tile")).toHaveText("2, 1");
    const enemy = () => peer.view().entities.find((actor) => actor.kind === "enemy");
    expect(enemy()?.hp).toBe(5);

    await page.keyboard.press("Space");
    await expect.poll(() => enemy()?.hp).toBe(1);
    await expect(hud(page, "threats")).toHaveText("1");
    await expect.poll(() => countColour(page, "enemy")).toBeGreaterThan(20);

    await page.keyboard.press("Space");
    await expect.poll(() => peer.view().entities.some((actor) => actor.kind === "enemy")).toBe(false);
    await expect(hud(page, "threats")).toHaveText("0");
    await expect.poll(() => countColour(page, "enemy")).toBe(0);
  });
});

test("keeps the exit sealed until the floor is cleared, then wins the expedition", async ({ page, peer }) => {
  await openGame(page, peer);
  await selectWanderer(page);

  await test.step("ignores the exit command while the floor is sealed", async () => {
    await expect(hud(page, "exit")).toHaveText("Sealed");
    peer.clearReceived();
    await page.keyboard.press("Enter");
    await page.waitForTimeout(100);
    expect(peer.commands().filter((command) => command.intent.kind === "advanceFloor")).toHaveLength(0);
  });

  await test.step("opens the exit when the floor is cleared", async () => {
    await page.keyboard.press("ArrowRight");
    await page.keyboard.press("Space");
    await page.keyboard.press("Space");
    await expect.poll(() => peer.view().entities.some((actor) => actor.kind === "enemy")).toBe(false);
    await expect(hud(page, "exit")).toHaveText("Open — press Enter");
  });

  await test.step("replaces floor one without residual actors", async () => {
    await page.keyboard.press("Enter");
    await expect(hud(page, "floor")).toHaveText("2");
    await expect(hud(page, "tile")).toHaveText("1, 1");
    // Only floor two's boss and sentinel remain; the floor-one sentinel is gone.
    await expect(hud(page, "threats")).toHaveText("2");
    await expect(hud(page, "boss")).toHaveText("Warden · 12 HP");
    expect(peer.view().entities.map((actor) => actor.id).sort()).toEqual([1, 3, 4]);
    await expect.poll(() => countColour(page, "boss")).toBeGreaterThan(20);
  });

  await test.step("fights the boss and takes the exit", async () => {
    for (let step = 0; step < 3; step += 1) await page.keyboard.press("ArrowRight");
    await expect(hud(page, "tile")).toHaveText("4, 1");
    await page.keyboard.press("ArrowRight");
    await expect(hud(page, "tile")).toHaveText("4, 1");

    const bossHp = () => peer.view().entities.find((actor) => actor.boss)?.hp;
    await page.keyboard.press("Space");
    await expect.poll(bossHp).toBe(8);
    await page.keyboard.press("Space");
    await expect.poll(bossHp).toBe(4);
    await page.keyboard.press("Space");
    await expect.poll(() => peer.view().entities.some((actor) => actor.boss)).toBe(false);
    await expect(hud(page, "phase")).toHaveText("Victory");
    await expect(page.locator("#screen")).toBeVisible();
    await expect(hud(page, "screen-title")).toHaveText("Victory");
    await page.getByRole("button", { name: "Play again" }).click();
    await expect(hud(page, "phase")).toHaveText("Selection");
    await selectWanderer(page);
    await expect(hud(page, "run")).toHaveText("2");
  });
});

test("shows the defeat screen when the engine publishes it", async ({ page, peer }) => {
  await openGame(page, peer);
  await selectWanderer(page);
  await expect(hud(page, "health")).toHaveText("10");

  peer.hurtPlayer(4);
  await expect(hud(page, "health")).toHaveText("6");

  peer.hurtPlayer(6);
  await expect(hud(page, "phase")).toHaveText("Defeat");
  await expect(hud(page, "health")).toHaveText("0");
  await expect(page.locator("#screen")).toBeVisible();
  await expect(hud(page, "screen-title")).toHaveText("Defeat");
});

test("shows the published shop and buys a focused offer without attacking", async ({ page, peer }) => {
  await openGame(page, peer);
  await selectWanderer(page);

  // Without economy fields (a v1 host) the block stays hidden instead of showing zero coins.
  const shop = page.locator('[data-block="shop"]');
  await expect(shop).toBeHidden();

  // The bossDefeated shape: the balance and both offers arrive in a delta view.
  peer.clearReceived();
  peer.sim.publishDelta([], [], {
    coins: 5,
    shopOffers: [{ id: "bandage", price: 4 }, { id: "sharpen", price: 5 }],
  });
  await expect(shop).toBeVisible();
  await expect(hud(page, "coins")).toHaveText("5");
  const sharpen = page.getByRole("button", { name: /sharpen/i });
  const bandage = page.getByRole("button", { name: /bandage/i });
  await expect(sharpen).toBeVisible();
  await expect(sharpen).toBeEnabled();
  await expect(bandage).toBeVisible();

  // Affordability disables an offer, never hides it, and a disabled offer sends nothing.
  peer.sim.publishDelta([], [], { coins: 3 });
  await expect(hud(page, "coins")).toHaveText("3");
  await expect(sharpen).toBeVisible();
  await expect(sharpen).toBeDisabled();
  await page.locator('button[data-offer="sharpen"]')
    .evaluate((button) => (button as HTMLButtonElement).click());
  await page.waitForTimeout(100);
  expect(peer.commands().filter((command) => command.intent.kind === "buyOffer")).toHaveLength(0);

  // With the exit open, Space on a focused offer must buy it rather than attack, and Enter must
  // not advance the floor behind the focused button.
  peer.sim.publishDelta([], [], { coins: 5, exitAvailable: true });
  await expect(sharpen).toBeEnabled();
  await expect(hud(page, "exit")).toHaveText("Open — press Enter");
  peer.clearReceived();
  await sharpen.focus();
  await page.keyboard.press("Space");
  await expect.poll(
    () => peer.commands().filter((command) => command.intent.kind === "buyOffer").length,
  ).toBe(1);
  expect(peer.commands().map((command) => command.intent.kind)).toEqual(["buyOffer"]);
  expect(peer.commands()[0]?.intent).toEqual({ kind: "buyOffer", offer: "sharpen" });

  // The sharpenBought shape: the balance drops and the bought offer leaves the list.
  peer.sim.publishDelta([], [], {
    coins: 0,
    shopOffers: [{ id: "bandage", price: 4 }],
  });
  await expect(hud(page, "coins")).toHaveText("0");
  await expect(sharpen).toHaveCount(0);
  await expect(bandage).toBeVisible();
  await expect(bandage).toBeDisabled();
});

test("buys the body armor from the shop and keeps it equipped across a reconnect", async ({ page, peer }) => {
  await openGame(page, peer);
  await selectWanderer(page);
  await expect(hud(page, "armor")).toHaveText("None");

  // The shop window opens with the exit: four offers, the vest costing the engine's price.
  peer.sim.coins = 7;
  peer.sim.shopOffers = [
    { id: "bandage", price: 4 },
    { id: "sharpen", price: 5 },
    { id: "hit_echo", price: 5 },
    { id: "spiked_vest", price: 6 },
  ];
  peer.sim.armor = null;
  peer.sim.exitAvailable = true;
  peer.sendSnapshot();

  const vest = page.locator('button[data-offer="spiked_vest"]');
  await expect(vest).toBeVisible();
  await expect(vest).toBeEnabled();
  // The label states the published effect and the published price, not a client-side bonus.
  await expect(vest).toContainText("+1 damage");
  await expect(vest).toHaveAttribute("aria-label", /Spiked vest for 6 coins: .*\+1 damage/);
  await expect(hud(page, "coins")).toHaveText("7");

  // A focused offer owns Space, so the existing generic keyboard flow buys instead of attacking.
  peer.clearReceived();
  await vest.focus();
  await page.keyboard.press("Space");
  await expect.poll(
    () => peer.commands().filter((command) => command.intent.kind === "buyOffer").length,
  ).toBe(1);
  expect(peer.commands().map((command) => command.intent.kind)).toEqual(["buyOffer"]);
  expect(peer.commands()[0]?.intent).toEqual({ kind: "buyOffer", offer: "spiked_vest" });

  // The engine's answer: the balance drops by the price, the offer is withdrawn, and the same
  // baseline publishes the item the engine auto-equipped.
  peer.sim.coins = 1;
  peer.sim.shopOffers = [
    { id: "bandage", price: 4 },
    { id: "sharpen", price: 5 },
    { id: "hit_echo", price: 5 },
  ];
  peer.sim.armor = { itemId: 3, definition: "spiked_vest" };
  peer.sendSnapshot();
  await expect(hud(page, "armor")).toHaveText("Spiked vest");
  await expect(vest).toHaveCount(0);
  await expect(hud(page, "coins")).toHaveText("1");

  // A delta that changes another field retains the item; the armor key is simply absent.
  peer.sim.coins = 0;
  peer.sim.publishDelta([], [], { coins: 0 });
  await expect(hud(page, "coins")).toHaveText("0");
  await expect(hud(page, "armor")).toHaveText("Spiked vest");

  // Reconnect: the authoritative snapshot restores the item with the same run and balance.
  const sessionBefore = peer.currentSession;
  await peer.terminate();
  await expect.poll(() => peer.currentSession, { timeout: 15_000 }).toBeGreaterThan(sessionBefore);
  await expect(hud(page, "status")).toHaveText("Connected", { timeout: 15_000 });
  await expect(hud(page, "armor")).toHaveText("Spiked vest");
  await expect(hud(page, "run")).toHaveText("1");
  await expect(hud(page, "coins")).toHaveText("0");
  await expect(vest).toHaveCount(0);
});

test("buys ashen_edge with the generic buy command and shows the rolled modifier", async ({ page, peer }) => {
  await openGame(page, peer);
  await selectWanderer(page);

  // The shop window the boss opens: the weapon is listed for 6 coins after the other offers.
  peer.sim.coins = 6;
  peer.sim.shopOffers = [
    { id: "bandage", price: 4 },
    { id: "sharpen", price: 5 },
    { id: "hit_echo", price: 5 },
    { id: "spiked_vest", price: 6 },
    { id: "ashen_edge", price: 6 },
  ];
  peer.sim.exitAvailable = true;
  peer.sendSnapshot();

  const offer = page.locator('button[data-offer="ashen_edge"]');
  await expect(offer).toBeVisible();
  await expect(offer).toContainText("Ashen edge");
  await expect(offer).toContainText("6 coins");
  // The shop states the purchase rolls one of two modifiers and previews neither of them.
  await expect(offer).toContainText("randomly one of two");
  await expect(offer).not.toContainText(/Blade focus|Whetted edge/);
  // Up front the HUD reads the starting blade: no roll has happened yet.
  await expect(hud(page, "weapon")).toHaveText("Iron sword");
  await expect(hud(page, "weapon-item")).toHaveText("Item 1");
  await expect(hud(page, "weapon-roll")).toHaveText("No modifier");

  peer.clearReceived();
  await offer.focus();
  await page.keyboard.press("Space");
  await expect.poll(
    () => peer.commands().filter((command) => command.intent.kind === "buyOffer").length,
  ).toBe(1);
  expect(peer.commands().map((command) => command.intent.kind)).toEqual(["buyOffer"]);
  expect(peer.commands()[0]?.intent).toEqual({ kind: "buyOffer", offer: "ashen_edge" });

  // The authoritative view after the purchase carries the real identity and roll: seed 1 with
  // item 3 is the contract's locked blade_focus vector.
  await expect(hud(page, "weapon")).toHaveText("Ashen edge");
  await expect(hud(page, "weapon-item")).toHaveText("Item 3");
  await expect(hud(page, "weapon-roll")).toHaveText("Blade focus (×3/2 damage)");
  await expect(hud(page, "weapons")).toContainText("Ashen edge");
  await expect(hud(page, "weapons")).toContainText("Blade focus (×3/2 damage)");
  await expect(hud(page, "coins")).toHaveText("0");
  await expect(offer).toHaveCount(0);
  expect(peer.view().weapons[0]).toMatchObject({
    slot: 0, itemId: 3, definition: "ashen_edge", damage: 4, modifiers: ["blade_focus"],
  });
});

test("replaces only the active weapon slot and keeps the other slot", async ({ page, peer }) => {
  await openGame(page, peer);
  await selectWanderer(page);
  await page.keyboard.press("2");
  await expect(hud(page, "weapon")).toHaveText("Short bow");

  peer.sim.coins = 7;
  peer.sim.shopOffers = [{ id: "ashen_edge", price: 6 }];
  peer.sim.exitAvailable = true;
  peer.sendSnapshot();
  await page.locator('button[data-offer="ashen_edge"]').click();
  await expect(hud(page, "weapon")).toHaveText("Ashen edge");

  const weapons = peer.view().weapons;
  expect(peer.view().activeWeaponSlot).toBe(1);
  expect(weapons.find((weapon) => weapon.slot === 0)).toMatchObject({
    definition: "iron-sword", itemId: 1, modifiers: [],
  });
  expect(weapons.find((weapon) => weapon.slot === 1)).toMatchObject({
    definition: "ashen_edge", itemId: 3, modifiers: ["blade_focus"],
  });
  await expect(hud(page, "weapon-item")).toHaveText("Item 3");
  await expect(hud(page, "weapon-roll")).toHaveText("Blade focus (×3/2 damage)");

  // The existing weapon controls still move between the untouched slot and the new item.
  await page.keyboard.press("1");
  await expect(hud(page, "weapon")).toHaveText("Iron sword");
  await expect(hud(page, "weapon-item")).toHaveText("Item 1");
  await expect(hud(page, "weapon-roll")).toHaveText("No modifier");
  await page.keyboard.press("q");
  await expect(hud(page, "weapon")).toHaveText("Ashen edge");
  await expect(hud(page, "weapon-roll")).toHaveText("Blade focus (×3/2 damage)");
});

test("keeps the rolled weapon and its identity across a reconnect", async ({ page, peer }) => {
  await openGame(page, peer);
  await selectWanderer(page);
  peer.sim.coins = 6;
  peer.sim.shopOffers = [{ id: "ashen_edge", price: 6 }];
  peer.sim.exitAvailable = true;
  peer.sendSnapshot();
  await page.locator('button[data-offer="ashen_edge"]').click();
  await expect(hud(page, "weapon-roll")).toHaveText("Blade focus (×3/2 damage)");

  await expect(hud(page, "coins")).toHaveText("0");
  const sessionBefore = peer.currentSession;
  await peer.terminate();
  await expect.poll(() => peer.currentSession, { timeout: 15_000 }).toBeGreaterThan(sessionBefore);
  await expect(hud(page, "status")).toHaveText("Connected", { timeout: 15_000 });

  // The snapshot restores the same run, item, roll and spent balance.
  await expect(hud(page, "run")).toHaveText("1");
  await expect(hud(page, "weapon")).toHaveText("Ashen edge");
  await expect(hud(page, "weapon-item")).toHaveText("Item 3");
  await expect(hud(page, "weapon-roll")).toHaveText("Blade focus (×3/2 damage)");
  await expect(hud(page, "coins")).toHaveText("0");
  await expect(page.locator('button[data-offer="ashen_edge"]')).toHaveCount(0);
});

test("reads an older v2 weapon entry without inventing an identity or a roll", async ({ page, peer }) => {
  await openGame(page, peer);
  await selectWanderer(page);
  await expect(hud(page, "weapon-item")).toHaveText("Item 1");

  // An older v2 host publishes the same weapons without itemId and modifiers.
  peer.sim.legacyWeapons = true;
  peer.sendSnapshot();
  await expect(hud(page, "weapon")).toHaveText("Iron sword");
  expect(await hud(page, "weapon-item").textContent()).toBe("");
  expect(await hud(page, "weapon-roll").textContent()).toBe("");

  // The next authoritative array supplies both again.
  peer.sim.legacyWeapons = false;
  peer.sendSnapshot();
  await expect(hud(page, "weapon-item")).toHaveText("Item 1");
  await expect(hud(page, "weapon-roll")).toHaveText("No modifier");
});

test("starts a new run with the starting loadout after the weapon was bought", async ({ page, peer }) => {
  await openGame(page, peer);
  await selectWanderer(page);
  peer.sim.coins = 6;
  peer.sim.shopOffers = [{ id: "ashen_edge", price: 6 }];
  peer.sim.exitAvailable = true;
  peer.sendSnapshot();
  await page.locator('button[data-offer="ashen_edge"]').click();
  await expect(hud(page, "weapon")).toHaveText("Ashen edge");

  peer.hurtPlayer(10);
  await expect(hud(page, "phase")).toHaveText("Defeat");
  await page.getByRole("button", { name: "Play again" }).click();
  await expect(hud(page, "phase")).toHaveText("Selection");
  await selectWanderer(page);

  // A new run restores the starting loadout and drops the previous identity and roll.
  await expect(hud(page, "run")).toHaveText("2");
  await expect(hud(page, "weapon")).toHaveText("Iron sword");
  await expect(hud(page, "weapon-item")).toHaveText("Item 1");
  await expect(hud(page, "weapon-roll")).toHaveText("No modifier");
  expect(peer.view().weapons.map((weapon) => weapon.definition)).toEqual(["iron-sword", "short-bow"]);
  expect(peer.view().weapons.every((weapon) => (weapon.modifiers ?? []).length === 0)).toBe(true);

  // The once-per-run offer is available again for the fresh run.
  peer.sim.coins = 6;
  peer.sim.shopOffers = [{ id: "ashen_edge", price: 6 }];
  peer.sim.exitAvailable = true;
  peer.sendSnapshot();
  await expect(page.locator('button[data-offer="ashen_edge"]')).toBeVisible();
});

test("buys ember_staff and shows the magic flag without changing the wire kind", async ({ page, peer }) => {
  await openGame(page, peer);
  await selectWanderer(page);
  // The staff replaces the weapon in the active slot, so start with the bow active.
  await page.keyboard.press("2");
  await expect(hud(page, "weapon")).toHaveText("Short bow");

  peer.sim.coins = 6;
  peer.sim.shopOffers = [
    { id: "sharpen", price: 5 },
    { id: "ember_staff", price: 6 },
  ];
  peer.sim.exitAvailable = true;
  peer.sendSnapshot();

  const offer = page.locator('button[data-offer="ember_staff"]');
  await expect(offer).toBeVisible();
  await expect(offer).toContainText("Ember staff");
  await expect(offer).toContainText("6 coins");
  await expect(offer).toContainText("arcs to a second nearby enemy");

  peer.clearReceived();
  await offer.click();
  await expect.poll(
    () => peer.commands().filter((command) => command.intent.kind === "buyOffer").length,
  ).toBe(1);
  expect(peer.commands().map((command) => command.intent.kind)).toEqual(["buyOffer"]);
  expect(peer.commands()[0]?.intent).toEqual({ kind: "buyOffer", offer: "ember_staff" });

  // The engine publishes the ordinary ranged kind plus the additive magic flag, so an
  // unchanged strict client keeps decoding the entry.
  await expect(hud(page, "weapon")).toHaveText("Ember staff");
  await expect(hud(page, "weapons")).toContainText("Ember staff — magic, 3 dmg, range 4");
  await expect(hud(page, "weapon-item")).toHaveText("Item 3");
  await expect(hud(page, "weapon-roll")).toHaveText("No modifier");
  await expect(hud(page, "coins")).toHaveText("0");
  await expect(offer).toHaveCount(0);
  expect(peer.view().weapons[1]).toMatchObject({
    slot: 1, itemId: 3, definition: "ember_staff", kind: "ranged", magic: true, damage: 3,
    range: 4, cooldownTicks: 24, modifiers: [],
  });

  // Active/inactive: the untouched blade keeps its own line, and the magic label follows the
  // weapon rather than the slot.
  await page.keyboard.press("1");
  await expect(hud(page, "weapon")).toHaveText("Iron sword");
  await expect(hud(page, "weapons")).toContainText("Iron sword — melee, 4 dmg, reach 1");
  await expect(hud(page, "weapons")).toContainText("Ember staff — magic");
  await page.keyboard.press("2");
  await expect(hud(page, "weapon")).toHaveText("Ember staff");

  // A reconnect restores the same run and the same magic entry from the snapshot.
  const sessionBefore = peer.currentSession;
  await peer.terminate();
  await expect.poll(() => peer.currentSession, { timeout: 15_000 }).toBeGreaterThan(sessionBefore);
  await expect(hud(page, "status")).toHaveText("Connected", { timeout: 15_000 });
  await expect(hud(page, "run")).toHaveText("1");
  await expect(hud(page, "weapon")).toHaveText("Ember staff");
  await expect(hud(page, "weapons")).toContainText("Ember staff — magic");

  // A new run restores the starting loadout and drops the flag with the item.
  peer.hurtPlayer(10);
  await expect(hud(page, "phase")).toHaveText("Defeat");
  await page.getByRole("button", { name: "Play again" }).click();
  await expect(hud(page, "phase")).toHaveText("Selection");
  await selectWanderer(page);
  await expect(hud(page, "run")).toHaveText("2");
  await expect(hud(page, "weapon")).toHaveText("Iron sword");
  expect(peer.view().weapons.map((weapon) => weapon.definition)).toEqual(["iron-sword", "short-bow"]);
  expect(peer.view().weapons.some((weapon) => weapon.magic === true)).toBe(false);
});

test("buys the focusing lens and keeps the acquired passive across a floor, a reconnect and a new run", async ({ page, peer }) => {
  await openGame(page, peer);
  await selectWanderer(page);
  await expect(hud(page, "passives")).toHaveText("No passive items acquired");

  // The shop window the boss opens lists the passive at the engine's published price.
  peer.sim.coins = 7;
  peer.sim.shopOffers = [
    { id: "bandage", price: 4 },
    { id: "focusing_lens", price: 6 },
    { id: "ember_staff", price: 6 },
  ];
  peer.sim.acquiredPassives = [];
  peer.sim.exitAvailable = true;
  peer.sendSnapshot();

  const lens = page.locator('button[data-offer="focusing_lens"]');
  await expect(lens).toBeVisible();
  await expect(lens).toBeEnabled();
  await expect(lens).toContainText("Focusing lens");
  await expect(lens).toContainText("6 coins");
  await expect(lens).toContainText("×3/2 damage to every weapon hit");
  await expect(hud(page, "coins")).toHaveText("7");

  // A focused offer owns Space, so the existing generic keyboard flow buys instead of attacking.
  peer.clearReceived();
  await lens.focus();
  await page.keyboard.press("Space");
  await expect.poll(
    () => peer.commands().filter((command) => command.intent.kind === "buyOffer").length,
  ).toBe(1);
  expect(peer.commands().map((command) => command.intent.kind)).toEqual(["buyOffer"]);
  expect(peer.commands()[0]?.intent).toEqual({ kind: "buyOffer", offer: "focusing_lens" });

  // The engine's answer: one item appended with the run-local identity, the price spent and
  // the once-per-run offer withdrawn.
  await expect(hud(page, "passives")).toHaveText("Focusing lens · Item 3");
  await expect(hud(page, "coins")).toHaveText("1");
  await expect(lens).toHaveCount(0);
  expect(peer.view().acquiredPassives).toEqual([{ itemId: 3, definition: "focusing_lens" }]);

  // A delta that changes another field omits the array: the acquired list is retained.
  peer.sim.publishDelta([], [], { coins: 1 });
  await expect(hud(page, "passives")).toHaveText("Focusing lens · Item 3");

  // The floor change carries the whole loadout, the acquired passive included.
  await page.keyboard.press("Enter");
  await expect(hud(page, "floor")).toHaveText("2");
  await expect(hud(page, "passives")).toHaveText("Focusing lens · Item 3");

  // Reconnect: the authoritative snapshot restores the same run and the same item identity.
  const sessionBefore = peer.currentSession;
  await peer.terminate();
  await expect.poll(() => peer.currentSession, { timeout: 15_000 }).toBeGreaterThan(sessionBefore);
  await expect(hud(page, "status")).toHaveText("Connected", { timeout: 15_000 });
  await expect(hud(page, "run")).toHaveText("1");
  await expect(hud(page, "floor")).toHaveText("2");
  await expect(hud(page, "passives")).toHaveText("Focusing lens · Item 3");

  // A published empty array is the complete list, so it clears the HUD.
  peer.sim.acquiredPassives = [];
  peer.sim.publishDelta([], [], { acquiredPassives: [] });
  await expect(hud(page, "passives")).toHaveText("No passive items acquired");

  // An older v2 snapshot omits the key entirely: the run owns nothing, and nothing is invented.
  peer.sim.acquiredPassives = undefined;
  peer.sendSnapshot();
  await expect(hud(page, "passives")).toHaveText("No passive items acquired");
  expect(peer.view().acquiredPassives ?? []).toEqual([]);

  // A new run starts with an empty acquired inventory.
  peer.sim.acquiredPassives = [{ itemId: 3, definition: "focusing_lens" }];
  peer.sendSnapshot();
  await expect(hud(page, "passives")).toHaveText("Focusing lens · Item 3");
  peer.hurtPlayer(10);
  await expect(hud(page, "phase")).toHaveText("Defeat");
  await page.getByRole("button", { name: "Play again" }).click();
  await expect(hud(page, "phase")).toHaveText("Selection");
  await selectWanderer(page);
  await expect(hud(page, "run")).toHaveText("2");
  await expect(hud(page, "passives")).toHaveText("No passive items acquired");
  expect(peer.view().acquiredPassives ?? []).toEqual([]);
});

test("uses the published ability, spends its cooldown and keeps both across a reconnect", async ({ page, peer }) => {
  await openGame(page, peer);
  await selectWanderer(page);

  const button = page.locator('[data-role="ability-button"]');
  await expect(hud(page, "ability")).toHaveText("Sunder — 2 dmg, radius 2");
  await expect(hud(page, "ability-state")).toHaveText("Ready");
  await expect(button).toBeEnabled();

  // The key is an intent: nothing happens until the engine publishes the result.
  peer.clearReceived();
  await page.keyboard.press("e");
  await expect.poll(
    () => peer.commands().filter((command) => command.intent.kind === "useAbility").length,
  ).toBe(1);
  expect(peer.commands().map((command) => command.intent.kind)).toEqual(["useAbility"]);
  expect(peer.commands()[0]?.intent).toEqual({ kind: "useAbility" });

  // The sentinel two tiles away takes the scripted 2 damage, and the published catalogue
  // cooldown arrives with the same delta.
  const sentinel = () => peer.view().entities.find((actor) => actor.definition === "sentinel");
  await expect.poll(() => sentinel()?.hp).toBe(3);
  await expect(hud(page, "ability-state")).toHaveText("Recovering (180)");
  await expect(button).toBeDisabled();

  // A request the published cooldown forbids never leaves the page, pressed twice or not.
  peer.clearReceived();
  await page.keyboard.press("e");
  await page.keyboard.press("e");
  await page.waitForTimeout(100);
  expect(peer.commands().filter((command) => command.intent.kind === "useAbility")).toHaveLength(0);

  // The countdown is the server's number: one published step drains it by three.
  await page.keyboard.press("ArrowRight");
  await expect(hud(page, "tile")).toHaveText("2, 1");
  await expect(hud(page, "ability-state")).toHaveText("Recovering (177)");

  // A reconnect restores the ability and the remaining cooldown from the authoritative snapshot.
  // While the socket is gone the button is disabled rather than offering a request that could
  // not be delivered.
  const sessionBefore = peer.currentSession;
  await peer.terminate();
  await expect(hud(page, "ability-state")).toHaveText("Disconnected");
  await expect(button).toBeDisabled();

  await expect.poll(() => peer.currentSession, { timeout: 15_000 }).toBeGreaterThan(sessionBefore);
  await expect(hud(page, "status")).toHaveText("Connected", { timeout: 15_000 });
  await expect(hud(page, "ability")).toHaveText("Sunder — 2 dmg, radius 2");
  await expect(hud(page, "ability-state")).toHaveText("Recovering (177)");
  await expect(hud(page, "run")).toHaveText("1");
  await expect(button).toBeDisabled();
});

test("keeps the ability through an omitted delta and clears only an explicit null", async ({ page, peer }) => {
  await openGame(page, peer);
  await selectWanderer(page);
  const button = page.locator('[data-role="ability-button"]');
  await expect(button).toBeEnabled();

  // A delta that changes another field omits `ability`, which retains the definition.
  peer.sim.publishDelta([], [], { ticksUntilAttack: 0 });
  await expect(hud(page, "ability")).toHaveText("Sunder — 2 dmg, radius 2");
  await expect(button).toBeEnabled();

  // Only an explicit null clears it, and no ability disables the button.
  peer.sim.ability = null;
  peer.sim.publishDelta([], [], { ability: null, ticksUntilAbility: 0 });
  await expect(hud(page, "ability")).toHaveText("None");
  await expect(hud(page, "ability-state")).toHaveText("None");
  await expect(button).toBeDisabled();

  // A legacy snapshot that omits both keys reads the same way, and sends nothing.
  peer.sim.ability = undefined;
  peer.sendSnapshot();
  await expect(hud(page, "ability")).toHaveText("None");
  await expect(button).toBeDisabled();
  peer.clearReceived();
  await page.keyboard.press("e");
  await page.waitForTimeout(100);
  expect(peer.commands().filter((command) => command.intent.kind === "useAbility")).toHaveLength(0);
});

test("disables the ability outside a running phase", async ({ page, peer }) => {
  await openGame(page, peer);
  const button = page.locator('[data-role="ability-button"]');

  // Selection has no run yet, so there is no authority that could accept a use.
  await expect(hud(page, "phase")).toHaveText("Selection");
  await expect(hud(page, "ability")).toHaveText("None");
  await expect(button).toBeDisabled();

  await selectWanderer(page);
  await expect(hud(page, "ability-state")).toHaveText("Ready");
  await expect(button).toBeEnabled();

  // A terminal phase keeps the published ability, but never accepts a use.
  peer.hurtPlayer(10);
  await expect(hud(page, "phase")).toHaveText("Defeat");
  await expect(hud(page, "ability-state")).toHaveText("Unavailable");
  await expect(button).toBeDisabled();
  peer.clearReceived();
  await page.keyboard.press("e");
  await page.waitForTimeout(100);
  expect(peer.commands().filter((command) => command.intent.kind === "useAbility")).toHaveLength(0);
});

test("keeps health and weapon across a reconnect and drops the held key", async ({ page, peer }) => {
  await openGame(page, peer);
  await selectWanderer(page);

  await page.keyboard.press("2");
  await expect(hud(page, "weapon")).toHaveText("Short bow");
  peer.hurtPlayer(3);
  await expect(hud(page, "health")).toHaveText("7");

  await page.keyboard.press("Space");
  await expect.poll(() => peer.view().entities.find((actor) => actor.kind === "enemy")?.hp).toBe(2);

  const sessionBefore = peer.currentSession;
  await page.keyboard.down("ArrowRight");
  await expect(hud(page, "tile")).toHaveText("2, 1");

  peer.terminate();
  await expect.poll(() => peer.currentSession, { timeout: 15_000 }).toBeGreaterThan(sessionBefore);
  await expect(hud(page, "status")).toHaveText("Connected", { timeout: 15_000 });

  // Confirmed state survives: health, weapon slot and position.
  await expect(hud(page, "health")).toHaveText("7");
  await expect(hud(page, "weapon")).toHaveText("Short bow");
  await expect(hud(page, "tile")).toHaveText("2, 1");
  // The held direction is discarded: nothing is replayed into the new session.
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

// The fifth-floor final encounter as the browser presents it: one distinct ascendant replaces the
// warden while the run keeps running, the HUD names the encounter from the published definition,
// and no victory screen appears until the engine publishes the victory phase. The restarted
// client then receives a selection carrying the unlocked vanguard and choosing it is an outgoing
// intent. This is the presentation layer only: the engine rules and the profile store own the
// encounter itself and are proven elsewhere.
test("cues the final encounter and starts the unlocked vanguard from a fresh session", async ({ page, peer }) => {
  await openGame(page, peer);
  await selectWanderer(page);

  await test.step("starts the scripted run on the fifth floor", async () => {
    peer.sim.floorId = 5;
    peer.sim.rows = ["#####", "#...#", "#...#", "#...#", "#####"];
    peer.sim.entities = [
      { id: 1, kind: "player", boss: false, definition: "wanderer", x: 1, y: 1, hp: 10 },
      { id: 4, kind: "enemy", boss: true, definition: "warden", x: 2, y: 1, hp: 16 },
    ];
    peer.sim.exitAvailable = false;
    peer.sendSnapshot();
    await expect(hud(page, "floor")).toHaveText("5");
    await expect(hud(page, "boss")).toHaveText("Warden · 16 HP");
    await expect(hud(page, "boss")).toHaveAttribute("data-final-encounter", "false");
  });

  await test.step("replaces the warden with the ascendant while the run keeps running", async () => {
    peer.sendDelta(
      [{ id: 5, kind: "enemy", boss: true, definition: FINAL_ENCOUNTER_DEFINITION, x: 2, y: 1, hp: 14 }],
      [4],
    );
    // The cue comes from the published definition and health, never from a client guess.
    await expect(hud(page, "boss")).toHaveText("Final encounter — Warden Ascendant · 14 HP");
    await expect(hud(page, "boss")).toHaveAttribute("data-final-encounter", "true");
    // The warden's death ends nothing: the run, the sealed exit and the absent screen are the
    // engine's own publication, so the client must not react as if the expedition were won.
    await expect(hud(page, "phase")).toHaveText("Running");
    await expect(hud(page, "exit")).toHaveText("Sealed");
    await expect(page.locator("#screen")).toBeHidden();
    expect(peer.view().phase).toBe("running");
  });

  await test.step("shows the victory screen only when the victory phase is published", async () => {
    peer.sim.phase = "victory";
    peer.sim.upsert([], [5]);
    peer.sendSnapshot();
    await expect(hud(page, "phase")).toHaveText("Victory");
    await expect(page.locator("#screen")).toBeVisible();
    await expect(hud(page, "screen-title")).toHaveText("Victory");
    expect(peer.view().phase).toBe("victory");
  });

  await test.step("offers the published vanguard selection after Play again and a fresh session", async () => {
    await page.getByRole("button", { name: "Play again" }).click();
    await expect(hud(page, "phase")).toHaveText("Selection");

    // The next session publishes the selection the profile now holds: both characters.
    peer.sim.characters.push("vanguard");
    const sessionBefore = peer.currentSession;
    await peer.terminate();
    await expect.poll(() => peer.currentSession, { timeout: 15_000 }).toBeGreaterThan(sessionBefore);
    await expect(hud(page, "status")).toHaveText("Connected", { timeout: 15_000 });
    await expect(hud(page, "phase")).toHaveText("Selection");

    const vanguard = page.locator('#screen button[data-character="vanguard"]');
    await expect(vanguard).toBeVisible();
    await expect(vanguard).toBeEnabled();
    await expect(vanguard).toHaveText("Vanguard");

    peer.clearReceived();
    await vanguard.click();
    await expect.poll(
      () => peer.commands().filter((command) => command.intent.kind === "selectCharacter").length,
    ).toBe(1);
    expect(peer.commands()[0]?.intent).toEqual({ kind: "selectCharacter", definition: "vanguard" });
  });
});

test.describe("expedition contract", () => {
  const base = {
    type: "snapshot",
    session: 1,
    runId: 1,
    floorId: 1,
    tick: 4,
    revision: 3,
    ack: 2,
    phase: "running",
    floor: { rows: ["#####", "#...#", "#.#.#", "#...#", "#####"] },
    playerId: 1,
    characters: ["wanderer"],
    entities: [
      { id: 1, kind: "player", boss: false, definition: "wanderer", x: 1, y: 1, hp: 10 },
      { id: 2, kind: "enemy", boss: true, definition: "sentinel", x: 3, y: 1, hp: 5 },
    ],
    weapons: [{ slot: 0, definition: "iron-sword", kind: "melee", damage: 4, range: 1, cooldownTicks: 0 }],
    activeWeaponSlot: 0,
    playerHealth: 10,
    ticksUntilAttack: 0,
    exitAvailable: false,
  };

  function snapshot(patch: Record<string, unknown> = {}): GameSnapshot {
    return snapshotOf({ ...base, ...patch }, "contract snapshot");
  }

  function delta(patch: Record<string, unknown> = {}): GameDelta {
    return deltaOf({
      type: "delta",
      session: 1,
      runId: 1,
      floorId: 1,
      tick: 4,
      revision: 4,
      ack: 2,
      baseRevision: 3,
      upsert: [],
      remove: [],
      ...patch,
    }, "contract delta");
  }

  test("replaces geometry and clears interpolation when the floor changes", () => {
    const state = new GameClientState();
    state.replace(snapshot());
    expect(state.views()).toHaveLength(1);

    expect(state.update(delta({ upsert: [{ ...base.entities[0], x: 2, y: 1 }] }))).toBe("applied");
    expect(state.views()).toHaveLength(2);
    expect(state.views()[0]?.revision).toBe(3);

    const secondFloor = snapshot({
      floorId: 2,
      revision: 9,
      tick: 30,
      floor: { rows: ["#######", "#.....#", "#.#...#", "#######"] },
      entities: [{ id: 7, kind: "player", boss: false, definition: "wanderer", x: 1, y: 1, hp: 7 }],
      playerId: 7,
      playerHealth: 7,
    });
    state.replace(secondFloor);
    expect(state.views()).toHaveLength(1);
    expect(state.views()[0]?.entities.map((actor) => actor.id)).toEqual([7]);

    // A delta from the previous floor cannot reach the new baseline.
    expect(applyGameDelta(secondFloor, delta())).toBeNull();
    expect(state.update(delta())).toBe("requestResync");
    expect(state.update(delta())).toBe("waiting");
  });

  test("decodes the shared v2 fixtures and applies their deltas", () => {
    const fixture = JSON.parse(
      readFileSync(new URL("../../contracts/expedition-v2.json", import.meta.url), "utf8"),
    ) as Record<string, unknown>;

    expect(snapshotOf(fixture.selection).phase).toBe("selection");
    expect(snapshotOf(fixture.selection).runId).toBeNull();

    const running = snapshotOf(fixture.running);
    expect(running.weapons.map((weapon) => weapon.slot)).toEqual([0, 1]);
    expect(running.exitAvailable).toBe(false);
    expect(bossOf(running)?.definition).toBe("warden");

    let view = running;
    for (const key of ["attacked", "switched", "bossDefeated"]) {
      const next = applyGameDelta(view, deltaOf(fixture[key], key));
      if (!next) throw new Error(`${key} must merge into the running view`);
      view = next;
    }
    expect(view.entities.map((actor) => actor.id)).toEqual([1, 2]);
    expect(view.activeWeaponSlot).toBe(1);
    expect(view.playerHealth).toBe(8);
    expect(view.exitAvailable).toBe(true);

    const floorTwo = snapshotOf(fixture.floorTwo);
    expect(floorTwo.floorId).toBe(2);
    expect(floorTwo.floor?.rows).toEqual((fixture.floorTwo as GameSnapshot).floor?.rows);
    // A delta from floor one never reaches the new floor's baseline.
    expect(applyGameDelta(floorTwo, deltaOf(fixture.staleFloorDelta))).toBeNull();

    expect(snapshotOf(fixture.victory).phase).toBe("victory");
    expect(snapshotOf(fixture.defeat).phase).toBe("defeat");

    const client = (["hello", "resync", "select", "move", "attack", "switchWeapon", "advanceFloor"] as const)
      .map((key) => fixture[key] as GameClientMessage);
    expect(client.map((message) => message.type)).toEqual([
      "hello", "resync", "command", "command", "command", "command", "command",
    ]);
    expect(client[0]).toEqual({ type: "hello", version: 2 });
    const select = client[2];
    expect(select.type === "command" ? select.intent : null).toEqual({
      kind: "selectCharacter", definition: "wanderer",
    });
  });

  test("keeps the shop economy from the shared snapshot and deltas", () => {
    const fixture = JSON.parse(
      readFileSync(new URL("../../contracts/expedition-v2.json", import.meta.url), "utf8"),
    ) as Record<string, unknown>;

    const selection = snapshotOf(fixture.selection);
    expect(selection.coins).toBe(0);
    expect(selection.shopOffers).toEqual([]);

    let view = snapshotOf(fixture.running);
    expect(view.coins).toBe(0);
    expect(view.shopOffers).toEqual([]);

    for (const key of ["attacked", "switched", "bossDefeated"]) {
      const next = applyGameDelta(view, deltaOf(fixture[key], key));
      if (!next) throw new Error(`${key} must merge into the running view`);
      view = next;
    }
    // bossDefeated: the boss pays five and opens the shop with both offers.
    expect(view.coins).toBe(5);
    expect(view.shopOffers).toEqual([
      { id: "bandage", price: 4 },
      { id: "sharpen", price: 5 },
    ]);

    // sharpenBought: the purchase spends five and withdraws that offer; every field the delta
    // omits keeps its previous value.
    const bought = applyGameDelta(view, deltaOf(fixture.sharpenBought, "sharpenBought"));
    if (!bought) throw new Error("sharpenBought must merge into the shop view");
    expect(bought.coins).toBe(0);
    expect(bought.shopOffers).toEqual([{ id: "bandage", price: 4 }]);
    expect(bought.playerHealth).toBe(8);
    expect(bought.exitAvailable).toBe(true);
    expect(bought.activeWeaponSlot).toBe(1);
    expect(bought.entities.map((actor) => actor.id)).toEqual([1, 2]);

    // The v2 command example decodes as the message the page sends.
    const buy = fixture.buyOffer as GameClientMessage;
    expect(buy.type).toBe("command");
    expect(buy.type === "command" ? buy.intent : null).toEqual({ kind: "buyOffer", offer: "sharpen" });
  });

  test("rejects payloads that break the expedition contract", () => {
    const malformed: Record<string, unknown>[] = [
      { ...base, phase: "paused" },
      { ...base, weapons: [{ slot: 0, definition: "iron-sword", kind: "thrown", damage: 4, range: 1, cooldownTicks: 0 }] },
      { ...base, weapons: [{ slot: 0, definition: "iron-sword", kind: "melee", damage: -1, range: 1, cooldownTicks: 0 }] },
      { ...base, exitAvailable: "yes" },
      { ...base, floor: { rows: ["####", "##"] } },
      { ...base, entities: [{ id: 1, kind: "ghost", boss: false, definition: "wanderer", x: 1, y: 1, hp: 10 }] },
      { ...base, playerHealth: -2 },
    ];
    for (const payload of malformed) {
      expect(() => decodeGameMessage(JSON.stringify(payload)), JSON.stringify(payload)).toThrow(/Invalid server message/);
    }
    expect(() => decodeGameMessage("not json")).toThrow(/Invalid server message/);
  });

  test("retains an omitted armor field and clears only an explicit null", () => {
    // A v1 snapshot and an older v2 baseline publish no armor key; both read as unarmored.
    expect(snapshot().armor).toBeNull();

    const equipped = snapshot({ armor: { itemId: 3, definition: "spiked_vest" } });
    expect(equipped.armor).toEqual({ itemId: 3, definition: "spiked_vest" });

    // An omitted armor key in a delta retains the equipped item.
    const retained = applyGameDelta(equipped, delta({ view: { coins: 1 } }));
    expect(retained?.armor).toEqual({ itemId: 3, definition: "spiked_vest" });

    // An explicit null clears the slot instead of being read as absent.
    const cleared = applyGameDelta(equipped, delta({ view: { armor: null } }));
    expect(cleared?.armor).toBeNull();

    // The purchase delta carries the item, and the decoder keeps the run-local identity.
    const bought = applyGameDelta(
      snapshot({ armor: null }),
      delta({ view: { armor: { itemId: 3, definition: "spiked_vest" } } }),
    );
    expect(bought?.armor).toEqual({ itemId: 3, definition: "spiked_vest" });

    // A malformed item is rejected before it reaches the client state.
    expect(() => snapshot({ armor: { itemId: 0, definition: "spiked_vest" } }))
      .toThrow(/Invalid server message/);
    expect(() => snapshot({ armor: { itemId: 3, definition: "" } }))
      .toThrow(/Invalid server message/);
  });

  test("keeps weapon identity and the roll through wholesale replacement", () => {
    const ashen = {
      slot: 0, itemId: 3, definition: "ashen_edge", kind: "melee", damage: 4, range: 1,
      cooldownTicks: 12, modifiers: ["blade_focus"],
    };
    const armed = snapshot({ weapons: [ashen] });
    expect(armed.weapons[0]).toEqual(ashen);

    // An omitted weapons key retains the baseline array, roll included.
    const moved = applyGameDelta(armed, delta({ view: { activeWeaponSlot: 0 } }));
    expect(moved?.weapons).toEqual([ashen]);

    // A published weapons array is complete and replaces the baseline wholesale, so the
    // untouched slot travels with it instead of being merged weapon by weapon.
    const replaced = applyGameDelta(armed, delta({
      view: {
        weapons: [
          ashen,
          {
            slot: 1, itemId: 2, definition: "short-bow", kind: "ranged", damage: 3, range: 4,
            cooldownTicks: 6, modifiers: [],
          },
        ],
      },
    }));
    expect(replaced?.weapons.map((weapon) => weapon.definition)).toEqual(["ashen_edge", "short-bow"]);
    expect(replaced?.weapons[1]?.modifiers).toEqual([]);

    // An older v2 entry omits both keys: unknown identity and unknown roll, not an empty one.
    const legacy = snapshot({
      weapons: [{ slot: 0, definition: "iron-sword", kind: "melee", damage: 4, range: 1, cooldownTicks: 0 }],
    });
    expect(legacy.weapons[0]?.itemId).toBeUndefined();
    expect(legacy.weapons[0]?.modifiers).toBeUndefined();

    // Malformed identities and modifier lists are rejected before the client state.
    expect(() => snapshot({ weapons: [{ ...ashen, itemId: 0 }] })).toThrow(/Invalid server message/);
    expect(() => snapshot({ weapons: [{ ...ashen, modifiers: [""] }] })).toThrow(/Invalid server message/);
    expect(() => snapshot({ weapons: [{ ...ashen, modifiers: "blade_focus" }] }))
      .toThrow(/Invalid server message/);
  });

  test("carries the optional magic flag beside the closed ranged kind", () => {
    const staff = {
      slot: 1, itemId: 3, definition: "ember_staff", kind: "ranged", magic: true,
      damage: 3, range: 4, cooldownTicks: 24, modifiers: [],
    };
    const armed = snapshot({ weapons: [staff], activeWeaponSlot: 1 });
    expect(armed.weapons[0]).toEqual(staff);

    // An entry that predates the flag omits it: an ordinary weapon, never a claimed non-magic.
    const legacy = snapshot({
      weapons: [{ slot: 0, itemId: 1, definition: "iron-sword", kind: "melee", damage: 4, range: 1, cooldownTicks: 0 }],
    });
    expect(legacy.weapons[0]?.magic).toBeUndefined();
    expect(legacy.weapons[0]?.kind).toBe("melee");

    // A published weapons array replaces the baseline wholesale, flag included.
    const replaced = applyGameDelta(armed, delta({
      view: {
        weapons: [
          { slot: 0, itemId: 1, definition: "iron-sword", kind: "melee", damage: 4, range: 1, cooldownTicks: 0 },
          { ...staff, magic: false },
        ],
      },
    }));
    expect(replaced?.weapons.map((weapon) => weapon.magic)).toEqual([undefined, false]);

    // The wire kind stays closed: a magic weapon is still `ranged`, never a third kind.
    expect(() => snapshot({ weapons: [{ ...staff, kind: "magic" }] })).toThrow(/Invalid server message/);
    // The flag itself is validated when it is present.
    expect(() => snapshot({ weapons: [{ ...staff, magic: "true" }] })).toThrow(/Invalid server message/);
  });

  test("keeps the ability through omitted deltas and clears only an explicit null", () => {
    // A v1 snapshot and an older v2 baseline publish neither key: no ability, ready cooldown.
    const legacy = snapshot();
    expect(legacy.ability).toBeNull();
    expect(legacy.ticksUntilAbility).toBe(0);

    const ability = { definition: "sunder", damage: 2, radius: 2, cooldownTicks: 180 };
    const armed = snapshot({ ability, ticksUntilAbility: 180 });
    expect(armed.ability).toEqual(ability);
    expect(armed.ticksUntilAbility).toBe(180);

    // An omitted ability key retains the definition and the cooldown.
    const retained = applyGameDelta(armed, delta({ view: { ticksUntilAttack: 0 } }));
    expect(retained?.ability).toEqual(ability);
    expect(retained?.ticksUntilAbility).toBe(180);

    // An explicit null clears the ability; the cooldown field is independent of it.
    const cleared = applyGameDelta(armed, delta({ view: { ability: null } }));
    expect(cleared?.ability).toBeNull();
    const recovered = applyGameDelta(armed, delta({ view: { ticksUntilAbility: 0 } }));
    expect(recovered?.ability).toEqual(ability);
    expect(recovered?.ticksUntilAbility).toBe(0);

    // The use intent carries no payload and no client-side target.
    const command: GameClientMessage = {
      type: "command", session: 1, runId: 1, seq: 3, intent: { kind: "useAbility" },
    };
    expect(JSON.parse(JSON.stringify(command)).intent).toEqual({ kind: "useAbility" });

    // Malformed definitions are rejected before they reach the client state.
    expect(() => snapshot({ ability: { definition: "", damage: 2, radius: 2, cooldownTicks: 180 } }))
      .toThrow(/Invalid server message/);
    expect(() => snapshot({ ability: { definition: "sunder", damage: -1, radius: 2, cooldownTicks: 180 } }))
      .toThrow(/Invalid server message/);
    expect(() => snapshot({ ability: { definition: "sunder", damage: 2, radius: 2, cooldownTicks: -5 } }))
      .toThrow(/Invalid server message/);
  });

  test("keeps acquired passives through omission and clears only a published array", () => {
    // A v1 snapshot and an older v2 baseline omit the key: the run owns nothing.
    expect(snapshot().acquiredPassives).toEqual([]);

    const lens = { itemId: 3, definition: "focusing_lens" };
    const armed = snapshot({ acquiredPassives: [lens] });
    expect(armed.acquiredPassives).toEqual([lens]);

    // An omitted key in a delta retains the whole acquired list, identity included.
    const retained = applyGameDelta(armed, delta({ view: { coins: 1 } }));
    expect(retained?.acquiredPassives).toEqual([lens]);

    // A published array is complete: the same one keeps it, an empty one clears it.
    const kept = applyGameDelta(armed, delta({ view: { acquiredPassives: [lens] } }));
    expect(kept?.acquiredPassives).toEqual([lens]);
    const cleared = applyGameDelta(armed, delta({ view: { acquiredPassives: [] } }));
    expect(cleared?.acquiredPassives).toEqual([]);

    // The purchase delta carries the engine's item identity, not a client-derived one.
    const bought = applyGameDelta(
      snapshot({ coins: 6 }),
      delta({ view: { coins: 0, acquiredPassives: [{ itemId: 7, definition: "focusing_lens" }] } }),
    );
    expect(bought?.acquiredPassives).toEqual([{ itemId: 7, definition: "focusing_lens" }]);

    // Malformed entries are rejected before they reach the client state.
    expect(() => snapshot({ acquiredPassives: [{ itemId: 0, definition: "focusing_lens" }] }))
      .toThrow(/Invalid server message/);
    expect(() => snapshot({ acquiredPassives: [{ itemId: 3, definition: "" }] }))
      .toThrow(/Invalid server message/);
    expect(() => snapshot({ acquiredPassives: "focusing_lens" }))
      .toThrow(/Invalid server message/);
  });
});
