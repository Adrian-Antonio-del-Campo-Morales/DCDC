import type {
  AcquiredPassive, GameIntent, GameSnapshot, GameView, ShopOffer, Weapon,
} from "./game";
import {
  abilityOf, activeWeaponOf, bossOf, equippedArmorOf, finalEncounterOf, labelFor, lootOf, playerOf,
  weaponModifiersOf,
} from "./game";

type Layout = {
  status: HTMLElement;
  phase: HTMLElement;
  session: HTMLElement;
  run: HTMLElement;
  floor: HTMLElement;
  tick: HTMLElement;
  player: HTMLElement;
  tile: HTMLElement;
  health: HTMLElement;
  healthBar: HTMLElement;
  healthTrack: HTMLElement;
  weapon: HTMLElement;
  weaponMeta: HTMLElement;
  weaponItem: HTMLElement;
  weaponRoll: HTMLElement;
  armor: HTMLElement;
  armorRarity: HTMLElement;
  lootBlock: HTMLElement;
  loot: HTMLElement;
  lootRarity: HTMLElement;
  lootHint: HTMLElement;
  pickup: HTMLButtonElement;
  passivesBlock: HTMLElement;
  passives: HTMLElement;
  ability: HTMLElement;
  abilityState: HTMLElement;
  abilityButton: HTMLButtonElement;
  weapons: HTMLElement;
  shop: HTMLElement;
  coins: HTMLElement;
  shopOffers: HTMLElement;
  shopHint: HTMLElement;
  attack: HTMLElement;
  exit: HTMLElement;
  boss: HTMLElement;
  threats: HTMLElement;
};

type Screen = {
  overlay: HTMLElement;
  title: HTMLElement;
  detail: HTMLElement;
  characters: HTMLElement;
  restart: HTMLElement;
};

const layouts = new WeakMap<HTMLElement, Layout>();
const screens = new WeakMap<HTMLElement, Screen>();
const healthPeaks = new WeakMap<HTMLElement, { runId: number | null; max: number }>();

function describeStatus(status: string): string {
  switch (status) {
    case "connecting": return "Connecting to the engine…";
    case "connected": return "Connected";
    case "reconnecting": return "Connection lost. Recovering the expedition…";
    case "disconnected": return "Disconnected";
    case "error:unsupportedVersion": return "Unsupported protocol version.";
    case "error:invalidMessage": return "The engine rejected a message.";
    default: return status;
  }
}

function connectionTone(status: string): string {
  if (status === "connected") return "online";
  if (status.startsWith("error:")) return "error";
  if (status === "disconnected") return "offline";
  return "pending";
}

function describeWeapon(weapon: Weapon): string {
  const reach = weapon.kind === "melee" ? "reach" : "range";
  // The wire kind stays `melee`/`ranged` so older clients keep decoding it; the engine marks a
  // magic weapon with its additive flag, and only that flag makes the HUD say "magic".
  const kind = weapon.magic === true ? "magic" : weapon.kind;
  return `${labelFor(weapon.definition)} — ${kind}, ${weapon.damage} dmg, ${reach} ${weapon.range}`;
}

// What a modifier does is engine rules; the client only names the catalogue modifier and states
// its authored value, so the HUD never recomputes damage.
const MODIFIER_EFFECTS: Readonly<Record<string, string>> = {
  whetted_edge: "+1 damage",
  blade_focus: "×3/2 damage",
};

function describeModifier(definition: string): string {
  const effect = MODIFIER_EFFECTS[definition];
  return effect === undefined ? labelFor(definition) : `${labelFor(definition)} (${effect})`;
}

/** The roll the engine published for one item. An absent modifier list means the baseline
 * predates the field, so the HUD shows nothing instead of claiming the item has no roll.
 */
function describeRoll(weapon: Weapon): string {
  const modifiers = weaponModifiersOf(weapon);
  if (modifiers === undefined) return "";
  return modifiers.length === 0 ? "No modifier" : modifiers.map(describeModifier).join(", ");
}

function addField(doc: Document, list: HTMLDListElement, role: string, label: string): HTMLElement {
  const row = doc.createElement("div");
  row.className = "field";
  row.dataset.field = role;
  const term = doc.createElement("dt");
  term.textContent = label;
  const value = doc.createElement("dd");
  value.dataset.role = role;
  value.textContent = "—";
  row.append(term, value);
  list.append(row);
  return value;
}

function section(doc: Document, title: string): { element: HTMLElement; body: HTMLElement } {
  const element = doc.createElement("section");
  element.className = "block";
  const heading = doc.createElement("h2");
  heading.textContent = title;
  const body = doc.createElement("div");
  body.className = "block__body";
  element.append(heading, body);
  return { element, body };
}

// What an offer does is engine rules, not wire data: the client only knows the offers the game
// currently ships, and keeps the price out of this table so the published price always wins.
const SHOP_EFFECTS: Readonly<Record<string, string>> = {
  bandage: "Heal 3 HP, up to your starting maximum",
  sharpen: "+1 damage to every weapon hit for the rest of the run",
  hit_echo: "Deals 1 extra damage to the target of every weapon hit for the rest of the run",
  // The description states the engine's effect, never a price or a bonus the page invents.
  spiked_vest: "Equip one body item: +1 damage to every weapon hit for the rest of the run",
  // One purchasable passive: the catalogue item is a pure 3/2 multiplier on every weapon hit,
  // and the shop names only the definition the engine appends to the run.
  focusing_lens: "Adds one passive: ×3/2 damage to every weapon hit for the rest of the run",
  // The purchase rolls exactly one of two modifiers; the shop says so up front and never
  // previews which one, because that roll happens inside the accepted purchase in the engine.
  ashen_edge:
    "Replaces the active weapon with Ashen edge; its modifier is randomly one of two (rolled on purchase)",
  // The staff's catalogue numbers and its chain are engine state; the shop describes the item
  // the engine will install and never prices or previews a result of its own.
  ember_staff:
    "Replaces the active weapon with Ember staff: a magic bolt that also arcs to a second nearby enemy",
};

function describeOffer(offer: ShopOffer): string {
  return SHOP_EFFECTS[offer.id] ?? "Effect resolved by the engine";
}

function createOfferButton(doc: Document, offer: ShopOffer): HTMLLIElement {
  const item = doc.createElement("li");
  const button = doc.createElement("button");
  button.type = "button";
  button.className = "shop__offer";
  button.dataset.offer = offer.id;
  button.dataset.price = String(offer.price);
  const name = doc.createElement("span");
  name.className = "shop__name";
  name.textContent = labelFor(offer.id);
  const price = doc.createElement("span");
  price.className = "shop__price";
  price.textContent = `${offer.price} coins`;
  const effect = doc.createElement("span");
  effect.className = "shop__effect";
  effect.textContent = describeOffer(offer);
  button.setAttribute("aria-label", `${labelFor(offer.id)} for ${offer.price} coins: ${describeOffer(offer)}`);
  button.append(name, price, effect);
  item.append(button);
  return item;
}

function createLayout(root: HTMLElement, emit: (intent: GameIntent) => void): Layout {
  const doc = root.ownerDocument;
  // The root is the dedicated HUD container; it never holds the canvas.
  root.replaceChildren();
  root.classList.add("hud");

  const panel = doc.createElement("div");
  panel.className = "panel";

  const header = doc.createElement("header");
  header.className = "masthead";
  const title = doc.createElement("h1");
  title.textContent = "DCDC";
  const status = doc.createElement("p");
  status.className = "status";
  status.dataset.role = "status";
  status.setAttribute("role", "status");
  status.setAttribute("aria-live", "polite");
  header.append(title, status);

  const expedition = section(doc, "Expedition");
  const details = doc.createElement("dl");
  const phase = addField(doc, details, "phase", "Phase");
  const session = addField(doc, details, "session", "Session");
  const run = addField(doc, details, "run", "Run");
  const floor = addField(doc, details, "floor", "Floor");
  const tick = addField(doc, details, "tick", "Tick");
  const player = addField(doc, details, "player", "Player");
  const tile = addField(doc, details, "tile", "Tile");
  expedition.body.append(details);

  const vitals = section(doc, "Health");
  const healthRow = doc.createElement("div");
  healthRow.className = "health";
  const health = doc.createElement("span");
  health.className = "health__value";
  health.dataset.role = "health";
  health.textContent = "—";
  const healthTrack = doc.createElement("div");
  healthTrack.className = "health__track";
  healthTrack.setAttribute("role", "progressbar");
  healthTrack.setAttribute("aria-label", "Player health");
  const healthBar = doc.createElement("div");
  healthBar.className = "health__fill";
  healthBar.dataset.role = "health-bar";
  healthTrack.append(healthBar);
  healthRow.append(health, healthTrack);
  vitals.body.append(healthRow);

  const armory = section(doc, "Weapons");
  const weaponLine = doc.createElement("p");
  weaponLine.className = "active-weapon";
  const weapon = doc.createElement("span");
  weapon.dataset.role = "weapon";
  weapon.textContent = "—";
  weaponLine.append("Active: ", weapon);
  // Item identity and the roll are authoritative engine state, shown beside the active weapon
  // only when the published entry carries them.
  const weaponMeta = doc.createElement("p");
  weaponMeta.className = "active-weapon__meta";
  const weaponItem = doc.createElement("span");
  weaponItem.dataset.role = "weapon-item";
  const weaponRoll = doc.createElement("span");
  weaponRoll.className = "active-weapon__roll";
  weaponRoll.dataset.role = "weapon-roll";
  weaponMeta.append(weaponItem, weaponRoll);
  weaponMeta.hidden = true;
  const armorLine = doc.createElement("p");
  armorLine.className = "active-armor";
  const armor = doc.createElement("span");
  armor.dataset.role = "armor";
  armor.textContent = "None";
  const armorRarity = doc.createElement("span");
  armorRarity.className = "active-armor__rarity";
  armorRarity.dataset.role = "armor-rarity";
  armorLine.append("Body armor: ", armor, armorRarity);
  const weapons = doc.createElement("ol");
  weapons.className = "weapons";
  weapons.dataset.role = "weapons";
  armory.body.append(weaponLine, weaponMeta, armorLine, weapons);

  // The floor's one drop. It is hidden while there is none; when one exists, the engine
  // publishes its catalogue tier and character restriction, and the button only asks for a
  // pickup the engine still decides (reach, restriction and duplicates).
  const lootBlock = section(doc, "Loot");
  lootBlock.element.dataset.block = "loot";
  const lootLine = doc.createElement("p");
  lootLine.className = "loot";
  const loot = doc.createElement("span");
  loot.dataset.role = "loot";
  const lootRarity = doc.createElement("span");
  lootRarity.className = "loot__rarity";
  lootRarity.dataset.role = "loot-rarity";
  lootLine.append(loot, " ", lootRarity);
  const lootHint = doc.createElement("p");
  lootHint.className = "loot__hint";
  lootHint.dataset.role = "loot-hint";
  const pickup = doc.createElement("button");
  pickup.type = "button";
  pickup.className = "loot__pickup";
  pickup.dataset.role = "pickup";
  pickup.textContent = "Pick up (G)";
  pickup.disabled = true;
  pickup.addEventListener("click", () => emit({ kind: "pickUpLoot" }));
  lootBlock.body.append(lootLine, lootHint, pickup);

  // The engine publishes only the passives the run acquired, never the character's innate
  // ones, so this list is the run's whole acquired inventory. It is keyed by item identity and
  // definition, so an unchanged list is never rebuilt.
  const passivesBlock = section(doc, "Passives");
  passivesBlock.element.dataset.block = "passives";
  const passives = doc.createElement("ul");
  passives.className = "passives";
  passives.dataset.role = "passives";
  passives.setAttribute("aria-label", "Acquired passives");
  passivesBlock.body.append(passives);

  // The ability block is server-driven like the rest: the definition and its numbers come from
  // the published view, the cooldown is the published countdown, and the button only asks for a
  // use the view already allows. It is built once, so its handler survives every update.
  const abilityBlock = section(doc, "Ability");
  abilityBlock.element.dataset.block = "ability";
  const abilityLine = doc.createElement("p");
  abilityLine.className = "ability";
  const ability = doc.createElement("span");
  ability.dataset.role = "ability";
  ability.textContent = "None";
  abilityLine.append(ability);
  const abilityButton = doc.createElement("button");
  abilityButton.type = "button";
  abilityButton.className = "ability__button";
  abilityButton.dataset.role = "ability-button";
  abilityButton.textContent = "Use ability (E)";
  abilityButton.disabled = true;
  abilityButton.addEventListener("click", () => emit({ kind: "useAbility" }));
  const abilityState = doc.createElement("span");
  abilityState.className = "ability__state";
  abilityState.dataset.role = "ability-state";
  abilityState.textContent = "None";
  abilityBlock.body.append(abilityLine, abilityButton, abilityState);

  const supply = section(doc, "Shop");
  supply.element.dataset.block = "shop";
  const coinsLine = doc.createElement("p");
  coinsLine.className = "coins";
  const coinsLabel = doc.createElement("span");
  coinsLabel.className = "coins__label";
  coinsLabel.textContent = "Coins";
  const coins = doc.createElement("span");
  coins.className = "coins__value";
  coins.dataset.role = "coins";
  coins.textContent = "—";
  coinsLine.append(coinsLabel, coins);
  const shopOffers = doc.createElement("ul");
  shopOffers.className = "shop";
  shopOffers.dataset.role = "shop";
  shopOffers.setAttribute("aria-label", "Shop offers");
  const shopHint = doc.createElement("p");
  shopHint.className = "shop__hint";
  shopHint.dataset.role = "shop-hint";
  supply.body.append(coinsLine, shopOffers, shopHint);
  // One delegated handler for the life of the panel: a rebuilt offer swaps the button, never
  // the listener, so the shop keeps working across reconnects.
  shopOffers.addEventListener("click", (event) => {
    const target = event.target;
    if (!(target instanceof Element)) return;
    const button = target.closest<HTMLButtonElement>("button[data-offer]");
    const offer = button?.dataset.offer;
    if (!button || !offer || button.disabled) return;
    emit({ kind: "buyOffer", offer });
  });

  const objective = section(doc, "Objective");
  const objectiveList = doc.createElement("dl");
  const attack = addField(doc, objectiveList, "attack", "Attack");
  const exit = addField(doc, objectiveList, "exit", "Exit");
  const boss = addField(doc, objectiveList, "boss", "Boss");
  const threats = addField(doc, objectiveList, "threats", "Threats");
  objective.body.append(objectiveList);

  const controls = section(doc, "Controls");
  const controlList = doc.createElement("ul");
  controlList.className = "controls";
  for (const [keys, action] of [
    ["WASD / arrows", "Move"],
    ["Space or J", "Attack in the facing direction"],
    ["1 / 2 or Q", "Switch weapon"],
    ["E", "Use the active ability when it is ready"],
    ["Enter or F", "Use the exit when it opens"],
  ] as const) {
    const item = doc.createElement("li");
    const kbd = doc.createElement("kbd");
    kbd.textContent = keys;
    item.append(kbd, ` ${action}`);
    controlList.append(item);
  }
  controls.body.append(controlList);
  controls.element.classList.add("block--controls");

  // Vitals, loadout, objective and controls come first: they stay on screen in small
  // windows, while the diagnostic details sink to the bottom.
  expedition.element.classList.add("block--details");
  panel.append(header, vitals.element, armory.element, lootBlock.element,
               passivesBlock.element, abilityBlock.element, supply.element, objective.element,
               controls.element, expedition.element);
  root.append(panel);

  const layout: Layout = {
    status, phase, session, run, floor, tick, player, tile,
    health, healthBar, healthTrack, weapon, weaponMeta, weaponItem, weaponRoll, armor, armorRarity,
    lootBlock: lootBlock.element, loot, lootRarity, lootHint, pickup,
    passivesBlock: passivesBlock.element, passives, ability, abilityState, abilityButton, weapons,
    shop: supply.element, coins, shopOffers, shopHint,
    attack, exit, boss, threats,
  };
  layouts.set(root, layout);
  return layout;
}

function createScreen(overlay: HTMLElement, emit: (intent: GameIntent) => void): Screen {
  const doc = overlay.ownerDocument;
  overlay.replaceChildren();
  overlay.classList.add("screen");
  overlay.addEventListener("click", (event) => {
    const target = event.target;
    if (!(target instanceof Element)) return;
    if (target.closest("[data-action=\"restart\"]")) {
      emit({ kind: "returnToSelection" });
      return;
    }
    const button = target.closest<HTMLElement>("[data-character]");
    const definition = button?.dataset.character;
    if (!button || !definition || button.hasAttribute("disabled")) return;
    emit({ kind: "selectCharacter", definition });
  });

  const card = doc.createElement("div");
  card.className = "screen__card";
  const title = doc.createElement("h2");
  title.className = "screen__title";
  title.dataset.role = "screen-title";
  const detail = doc.createElement("p");
  detail.className = "screen__detail";
  detail.dataset.role = "screen-detail";
  const characters = doc.createElement("div");
  characters.className = "characters";
  characters.dataset.role = "characters";
  const restart = doc.createElement("button");
  restart.type = "button";
  restart.className = "character";
  restart.dataset.action = "restart";
  restart.dataset.role = "restart";
  restart.textContent = "Play again";
  restart.hidden = true;
  card.append(title, detail, characters, restart);
  overlay.append(card);

  const screen: Screen = { overlay, title, detail, characters, restart };
  screens.set(overlay, screen);
  return screen;
}

function renderCharacters(container: HTMLElement, characters: readonly string[], selectable: boolean): void {
  const key = `${selectable ? "on" : "off"}:${characters.join("\u0000")}`;
  if (container.dataset.list === key) return;
  container.dataset.list = key;
  container.replaceChildren();
  for (const definition of characters) {
    const button = container.ownerDocument.createElement("button");
    button.type = "button";
    button.className = "character";
    button.dataset.character = definition;
    button.textContent = labelFor(definition);
    button.disabled = !selectable;
    container.append(button);
  }
  if (characters.length === 0) {
    const empty = container.ownerDocument.createElement("p");
    empty.className = "empty";
    empty.textContent = "Waiting for the character catalogue…";
    container.append(empty);
  }
}

function renderPassives(list: HTMLElement, passives: readonly AcquiredPassive[]): void {
  const key = passives.map((passive) => `${passive.itemId}:${passive.definition}`).join("|");
  if (list.dataset.list === key) return;
  list.dataset.list = key;
  list.replaceChildren();
  for (const passive of passives) {
    const item = list.ownerDocument.createElement("li");
    item.dataset.itemId = String(passive.itemId);
    item.textContent = `${labelFor(passive.definition)} · Item ${passive.itemId}`;
    list.append(item);
  }
  if (passives.length === 0) {
    const item = list.ownerDocument.createElement("li");
    item.className = "empty";
    item.textContent = "No passive items acquired";
    list.append(item);
  }
}

function renderWeapons(list: HTMLElement, view: GameView): void {
  // The key covers the authoritative weapon entry, so a replaced item (a new definition, item
  // identity or roll) rebuilds the list instead of leaving the previous row on screen.
  const key = view.weapons
    .map((weapon) => `${weapon.slot}:${weapon.itemId ?? "?"}:${weapon.definition}:` +
      `${weapon.modifiers === undefined ? "?" : weapon.modifiers.join(",")}:` +
      `${weapon.slot === view.activeWeaponSlot ? "on" : "off"}`)
    .join("|");
  if (list.dataset.list === key) return;
  list.dataset.list = key;
  list.replaceChildren();
  for (const weapon of view.weapons) {
    const item = list.ownerDocument.createElement("li");
    item.dataset.slot = String(weapon.slot);
    if (weapon.slot === view.activeWeaponSlot) item.dataset.active = "true";
    const roll = describeRoll(weapon);
    item.textContent = `${weapon.slot + 1} · ${describeWeapon(weapon)}${roll === "" ? "" : ` · ${roll}`}`;
    list.append(item);
  }
  if (view.weapons.length === 0) {
    const item = list.ownerDocument.createElement("li");
    item.className = "empty";
    item.textContent = "No weapon equipped";
    list.append(item);
  }
}

/** Show the shop only when the host publishes an economy: a v1 view has neither field.
 * Rebuilding is limited to a change of the offered ids or prices, so a delta that only moves
 * the balance updates the buttons in place and a focused Buy button keeps its focus.
 */
function renderShop(layout: Layout, view: GameSnapshot | null): void {
  const published = view !== null && (view.coins !== undefined || view.shopOffers !== undefined);
  layout.shop.hidden = !published;
  if (!view || !published) return;

  const coins = view.coins ?? 0;
  const offers = view.shopOffers ?? [];
  layout.coins.textContent = String(coins);

  const key = offers.map((offer) => `${offer.id}:${offer.price}`).join("|");
  if (layout.shopOffers.dataset.offers !== key) {
    layout.shopOffers.dataset.offers = key;
    const doc = layout.shopOffers.ownerDocument;
    layout.shopOffers.replaceChildren(...offers.map((offer) => createOfferButton(doc, offer)));
  }

  // Availability is the engine's; affordability only decides whether the buy can be pressed.
  for (const button of layout.shopOffers.querySelectorAll<HTMLButtonElement>("button[data-offer]")) {
    const affordable = coins >= Number(button.dataset.price ?? "0");
    button.disabled = !affordable;
    button.dataset.affordable = affordable ? "true" : "false";
  }

  layout.shopHint.textContent = offers.length === 0
    ? "No shop offers right now."
    : offers.every((offer) => offer.price > coins) ? "Not enough coins for any offer yet." : "";
}

/** The overlay copy for one phase, or null while the dungeon is being played. */
type Story = { title: string; detail: string; restart: boolean };

function describeScreen(view: GameSnapshot | null, status: string): Story | null {
  if (!view) return { title: "DCDC", detail: describeStatus(status), restart: false };
  switch (view.phase) {
    case "selection":
      return { title: "DCDC", detail: "Choose a character to enter the dungeon.", restart: false };
    case "victory":
      // True for the default two-floor run and for a configured --floors run alike.
      return { title: "Victory", detail: "The dungeon is cleared. You leave the dungeon.", restart: true };
    case "defeat":
      if (view.campaign?.stopped) {
        return { title: "Expedition ended", detail: "Review your fights in the Combat Lab.", restart: true };
      }
      return {
        title: "Defeat",
        detail: `You fell on floor ${view.floorId ?? 1}. The dungeon keeps its secrets.`,
        restart: true,
      };
    default:
      return null;
  }
}

/** Refresh connection status, character choices, and run indicators.
 * Menu actions go through emit; repeated updates must not accumulate handlers.
 */
export function renderUI(root: HTMLElement, screen: HTMLElement, view: GameSnapshot | null, status: string,
                         emit: (intent: GameIntent) => void): void {
  const layout = layouts.get(root) ?? createLayout(root, emit);
  const overlay = screens.get(screen) ?? createScreen(screen, emit);

  root.dataset.connection = connectionTone(status);
  layout.status.textContent = describeStatus(status);

  const characters = view?.characters ?? [];
  renderCharacters(overlay.characters, characters, view?.phase === "selection");

  const story = describeScreen(view, status);
  overlay.overlay.hidden = story === null;
  overlay.title.textContent = story?.title ?? "";
  overlay.detail.textContent = story?.detail ?? "";
  overlay.characters.hidden = story?.restart ?? false;
  overlay.restart.hidden = !(story?.restart ?? false);

  const player = view ? playerOf(view) : null;
  const health = Math.max(0, view?.playerHealth ?? 0);
  const peak = healthPeaks.get(root) ?? { runId: null, max: 1 };
  if (peak.runId !== (view?.runId ?? null) || health > peak.max) {
    peak.runId = view?.runId ?? null;
    peak.max = Math.max(1, health);
  }
  healthPeaks.set(root, peak);

  layout.phase.textContent = view ? labelFor(view.phase) : "—";
  layout.session.textContent = String(view?.session ?? "—");
  layout.run.textContent = String(view?.runId ?? "—");
  layout.floor.textContent = String(view?.floorId ?? "—");
  layout.tick.textContent = String(view?.tick ?? "—");
  layout.player.textContent = player && view ? `${labelFor(player.definition)} · ${view.playerHealth} HP` : "—";
  layout.tile.textContent = player ? `${player.x}, ${player.y}` : "—";

  layout.health.textContent = player ? String(health) : "—";
  layout.healthBar.style.width = `${Math.min(100, Math.round((health / peak.max) * 100))}%`;
  layout.healthTrack.setAttribute("aria-valuenow", String(health));
  layout.healthTrack.setAttribute("aria-valuemin", "0");
  layout.healthTrack.setAttribute("aria-valuemax", String(peak.max));

  const activeWeapon = view ? activeWeaponOf(view) : null;
  layout.weapon.textContent = activeWeapon ? labelFor(activeWeapon.definition) : "—";
  // The published item identity and rolled modifier, or nothing when this baseline omits them.
  layout.weaponItem.textContent = activeWeapon?.itemId === undefined ? "" : `Item ${activeWeapon.itemId}`;
  layout.weaponRoll.textContent = activeWeapon ? describeRoll(activeWeapon) : "";
  layout.weaponMeta.hidden = layout.weaponItem.textContent === "" && layout.weaponRoll.textContent === "";
  // The equipped body item is authoritative engine state: the HUD shows the published
  // definition and item identity, and never invents an equip the baseline does not carry.
  const armor = view ? equippedArmorOf(view) : null;
  layout.armor.textContent = armor ? labelFor(armor.definition) : "None";
  if (armor) layout.armor.dataset.itemId = String(armor.itemId);
  else delete layout.armor.dataset.itemId;
  // The tier is published engine content; an older baseline without it shows no tier at all.
  layout.armorRarity.textContent = armor?.rarity === undefined ? "" : ` · ${armor.rarity}`;
  layout.armorRarity.dataset.rarity = armor?.rarity ?? "";
  if (view) renderWeapons(layout.weapons, view);
  else {
    layout.weapons.replaceChildren();
    layout.weapons.dataset.list = "";
  }

  const drop = view ? lootOf(view) : null;
  layout.lootBlock.hidden = drop === null;
  if (drop) {
    const onTile = player !== null && player.x === drop.x && player.y === drop.y;
    layout.loot.textContent = `${labelFor(drop.definition)} · tile ${drop.x},${drop.y}`;
    layout.lootRarity.textContent = drop.rarity;
    layout.lootRarity.dataset.rarity = drop.rarity;
    // The requirement is the engine's catalogue restriction published with the drop, not a
    // client rule; the button still sends the request so the engine decides it.
    const requirement = drop.characters.length === 0
      ? "Any character can wear it"
      : `Requires ${drop.characters.map(labelFor).join(" or ")}`;
    layout.lootHint.textContent = onTile
      ? `${requirement}. Pick it up to equip or replace your body item.`
      : `${requirement}. Stand on the drop to take it.`;
    layout.pickup.textContent = onTile ? "Pick up (G)" : "Stand on the drop";
    layout.pickup.disabled = !(onTile && view?.phase === "running" && status === "connected");
  } else {
    layout.pickup.disabled = true;
    layout.lootHint.textContent = "";
  }

  // A v1 host publishes no loadout and no economy, so the passive block stays hidden there
  // instead of claiming the run owns none. An older v2 snapshot omits only this key and reads
  // as the run's real empty list.
  const passivesPublished = view !== null && view.phase !== "selection" &&
    (view.weapons.length > 0 || view.coins !== undefined || view.shopOffers !== undefined);
  layout.passivesBlock.hidden = !passivesPublished;
  if (view && passivesPublished) renderPassives(layout.passives, view.acquiredPassives ?? []);

  // The ability's availability is the server's: no definition, a non-running phase, a published
  // cooldown or a lost socket all disable the button instead of hiding it, so the HUD and the
  // keyboard gate never disagree.
  const ability = view ? abilityOf(view) : null;
  const cooldown = Math.max(0, view?.ticksUntilAbility ?? 0);
  layout.ability.textContent = ability
    ? `${labelFor(ability.definition)} — ${ability.damage} dmg, radius ${ability.radius}`
    : "None";
  layout.abilityButton.disabled = !(ability !== null && view?.phase === "running" && cooldown === 0 &&
    status === "connected");
  layout.abilityState.textContent = !ability
    ? "None"
    : status !== "connected" ? "Disconnected"
      : view?.phase !== "running" ? "Unavailable"
        : cooldown > 0 ? `Recovering (${cooldown})`
          : "Ready";

  renderShop(layout, view);

  layout.attack.textContent = !view || view.weapons.length === 0
    ? "No weapon"
    : view.ticksUntilAttack > 0 ? `Recovering (${view.ticksUntilAttack})` : "Ready";
  layout.exit.textContent = view?.exitAvailable
    ? "Open — press Enter"
    : view?.phase === "running" ? "Sealed" : "—";

  const boss = view ? bossOf(view) : null;
  // The five-floor expedition's extra encounter is the published boss with its own definition,
  // so it gets a distinct cue without any new wire field.
  const finale = view ? finalEncounterOf(view) : null;
  layout.boss.textContent = boss === null
    ? view?.phase === "running" ? "None here" : "—"
    : `${finale === null ? "" : "Final encounter — "}${labelFor(boss.definition)} · ${boss.hp} HP`;
  layout.boss.dataset.finalEncounter = finale === null ? "false" : "true";
  layout.threats.textContent = view
    ? String(view.entities.filter((actor) => actor.id !== view.playerId).length)
    : "—";
}
