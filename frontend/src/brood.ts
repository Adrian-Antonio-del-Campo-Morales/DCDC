import type { Intent as GameIntent, GameActor, Projectile, Snapshot } from "./protocol-v2";
import { drawWorld } from "./renderer";
import { isLegacyBroodRecording, openLegacyBrood } from "./brood-legacy";
import { drawBroodAnalysis } from "./brood-analysis";

export type BroodEvent = {
  tick: number;
  id: number;
  cause: number;
  kind: string;
  detail: string;
  actor: number;
  target: number;
  value: number;
  hp: number;
};
export type BroodReport = { hp: number; phase: string; dealt: number; taken: number; healing: number; overheal: number; events: BroodEvent[] };
export type BroodSignals = {
  statuses: { actor: number; name: string; color: string; count: number }[];
  windups: { actor: number; x: number; y: number; dx: number; dy: number; reach: number; left: number }[];
  strikes?: { actor: number; x: number; y: number; dx: number; dy: number; left: number }[];
  forms: { actor: number; name: string; armor: number; immune: string[] }[];
};
type BroodFrame = BroodSignals & { tick: number; actors: GameActor[]; shots: Projectile[]; exit: boolean };
type BroodScene = { player: number; rows: string[]; replayPlayer: number; replayRows: string[]; original: BroodFrame[]; replay: BroodFrame[] };
export type BroodComparison = {
  original: BroodReport; alternative: BroodReport; omitted: string; same: boolean;
  branch: number; paired: boolean; scene: BroodScene | null;
};
type Choice = { id: string; name: string };
export type BroodStudy = {
  encounter: string;
  preset: string;
  matrix?: BroodStudy[];
  rows: { name: string; runs: number; wins: number; hp: number; hpPercent: number; dealt: number; taken: number; healed: number; ticks: number; minHp: number; maxHp: number; floor: number; rooms: number }[];
};
type BroodTools = {
  pinned: boolean;
  paused: boolean;
  stopped: boolean;
  selected: number;
  history: { floor: number; room: number; name: string }[];
  catalogue: (Choice & { slot: string; build: string; effects: string[] })[];
  skillCatalogue: Choice[];
  characterCatalogue: Choice[];

  canCompare: boolean;
  alternatives: Choice[];
  builds: Choice[];
  comparison: BroodComparison | null;
  studying: boolean;
  study: BroodStudy | null;
  recording: string;
  notice: string;
  canSave: boolean;
  opening: boolean;
};
export type BroodSelection = BroodTools & { arena: string; encounters: Choice[]; characters: Record<string, string> };
type Sheet = { armor: number; power: number; move: number; attack: number; critical: number; reach: number; maxHp: number };
export type BroodPlay = BroodTools & BroodSignals & {
  floor: string;
  room: number;
  rooms: number;
  encounter: string;
  safe: boolean;
  xp: number;
  level: number;
  points: number;
  maxHp: number;
  sheet: Sheet;
  preview: Sheet | null;
  portal: { x: number; y: number } | null;
  map: { x: number; y: number; known: boolean; clear: boolean; treasure: boolean; to: number[] }[];
  rewardNear: boolean;
  rewardX: number;
  rewardY: number;
  inventory: (Choice & { slot: string; worn: boolean })[];
  skills: (Choice & { level: number })[];
  rewards: Choice[];
  events: BroodEvent[];
};
export type BroodView = BroodSelection | BroodPlay;
type Action = Extract<GameIntent, { kind: "broodAction" }>["action"];

const panels = new WeakMap<HTMLElement, { panel: HTMLElement; key: string }>();

function element<K extends keyof HTMLElementTagNameMap>(doc: Document, tag: K, text = ""): HTMLElementTagNameMap[K] {
  const node = doc.createElement(tag);
  node.textContent = text;
  return node;
}

function section(doc: Document, title: string, open = false): HTMLDetailsElement {
  const details = doc.createElement("details");
  details.append(element(doc, "summary", title));
  details.open = open;
  return details;
}

function eventLabel(event: BroodEvent): string {
  const sec = (event.tick / 60).toFixed(2);
  if (event.kind === "hit" || event.kind === "critical" || event.kind === "damage") {
    return `${sec}s · ${event.detail} · ${event.value} damage → #${event.target}`;
  }
  if (event.kind === "status") return `${sec}s · ${event.detail} ×${event.value} → #${event.target}`;
  return `${sec}s · ${event.kind}: ${event.detail}`;
}

function journal(doc: Document, events: BroodEvent[], seek?: (tick: number) => void): HTMLOListElement {
  const list = doc.createElement("ol");
  list.className = "brood-journal";
  const byId = new Map(events.map((event) => [event.id, event]));
  for (const event of events.slice(-24).reverse()) {
    const row = element(doc, "li");
    if (!event.cause) row.textContent = eventLabel(event);
    else {
      const cause = section(doc, eventLabel(event));
      const chain = element(doc, "ol");
      let id = event.cause;
      while (id) {
        const parent = byId.get(id);
        if (!parent || parent.id >= event.id) {
          chain.append(element(doc, "li", `Earlier event #${id}`));
          break;
        }
        chain.append(element(doc, "li", eventLabel(parent)));
        id = parent.cause < parent.id ? parent.cause : 0;
      }
      cause.append(chain);
      row.append(cause);
    }
    if (seek) {
      const jump = element(doc, "button", `${(event.tick / 60).toFixed(2)}s`);
      jump.type = "button";
      jump.setAttribute("aria-label", `Watch event at ${(event.tick / 60).toFixed(2)} seconds`);
      jump.addEventListener("click", () => seek(event.tick));
      row.prepend(jump);
    }
    list.append(row);
  }
  return list;
}

function drawComparison(doc: Document, parent: HTMLElement, comparison: BroodComparison,
                        choices: Choice[], emit: (intent: GameIntent) => void): void {
  const { original, alternative } = comparison;
  parent.append(element(doc, "p", comparison.paired ? `Original · ${comparison.omitted}` : comparison.omitted
    ? `Original ${String.fromCharCode(183)} ${comparison.omitted.startsWith("build:") ? comparison.omitted.slice(6) :
      comparison.omitted.startsWith("weapon:") ? `Switch to weapon ${Number(comparison.omitted.slice(7)) + 1}` :
      "Without " + comparison.omitted.replaceAll("-", " ")}`
    : comparison.same ? "Replay matches the recorded combat" : "Replay differs from the recorded combat"));
  const text = (report: BroodReport) =>
    `${report.phase} · ${report.hp} HP · ${report.dealt} dealt · ${report.taken} taken`;
  parent.append(element(doc, "p", `Original: ${text(original)}`), element(doc, "p", `Replay: ${text(alternative)}`));

  const namespace = "http://www.w3.org/2000/svg";
  const graph = doc.createElementNS(namespace, "svg");
  graph.setAttribute("viewBox", "0 0 280 84");
  graph.setAttribute("role", "img");
  graph.setAttribute("aria-label", "Health over the original fight and the replay");
  const events = [...original.events, ...alternative.events];
  const end = Math.max(1, ...events.map((event) => event.tick),
    comparison.scene?.original.at(-1)?.tick ?? 0, comparison.scene?.replay.at(-1)?.tick ?? 0);
  const top = Math.max(1, ...events.map((event) => event.hp));
  for (const [report, color] of [[original, "#6aa9ff"], [alternative, "#ffb03b"]] as const) {
    const path = doc.createElementNS(namespace, "polyline");
    path.setAttribute("points", report.events.map(({ tick, hp }) =>
      `${5 + tick * 270 / end},${79 - hp * 74 / top}`).join(" "));
    path.setAttribute("fill", "none");
    path.setAttribute("stroke", color);
    path.setAttribute("stroke-width", "2");
    graph.append(path);
  }
  const cursor = doc.createElementNS(namespace, "line");
  cursor.setAttribute("y1", "3");
  cursor.setAttribute("y2", "80");
  cursor.setAttribute("stroke", "#d0d5df");
  cursor.setAttribute("stroke-dasharray", "3 3");
  graph.append(cursor);

  const seek = element(doc, "input");
  seek.type = "range";
  seek.min = "0";
  seek.max = String(end);
  seek.value = String(comparison.branch || end);
  seek.setAttribute("aria-label", "Compare time in the fight");
  const marker = element(doc, "p");
  const logs = section(doc, "Original and replay events");
  const watch = element(doc, "div");
  watch.className = "brood-watch";
  const scene = comparison.scene;
  const boards = scene ? ([
    ["Original", scene.original, scene.rows, scene.player],
    [comparison.paired ? "Alternative" : "Replay", scene.replay, scene.replayRows, scene.replayPlayer],
  ] as const).map(([label, frames, rows, player]) => {
    const figure = element(doc, "figure");
    const canvas = element(doc, "canvas");
    canvas.setAttribute("aria-label", `${label} fight board`);
    figure.append(element(doc, "figcaption", label), canvas);
    watch.append(figure);
    return { canvas, frames, rows, player };
  }) : [];
  const drawBoards = (tick: number) => {
    if (!scene) return;
    for (const { canvas, frames, rows, player } of boards) {
      let frame = frames[0];
      for (const candidate of frames) {
        if (candidate.tick > tick) break;
        frame = candidate;
      }
      const ctx = canvas.getContext("2d");
      if (!frame || !ctx) continue;
      const snapshot: Snapshot = {
        type: "snapshot", session: 0, runId: 1, floorId: 1, tick: frame.tick, revision: 1, ack: 0,
        phase: "running", floor: { rows }, playerId: player, characters: [],
        entities: frame.actors, weapons: [], activeWeaponSlot: -1,
        playerHealth: frame.actors.find(actor => actor.id === player)?.hp ?? 0,
        ticksUntilAttack: 0, exitAvailable: frame.exit, projectiles: frame.shots,
      };
      drawWorld(ctx, [snapshot], 1, frame);
    }
  };
  const branch = element(doc, "select");
  branch.setAttribute("aria-label", "Change at this tick");
  const available = [
    { id: "", name: "Choose a change" },
    { id: "weapon:0", name: "Switch to weapon 1" },
    { id: "weapon:1", name: "Switch to weapon 2" },
    ...choices.map(choice => ({ id: choice.id, name: choice.id.startsWith("build:") ? choice.name : `Without ${choice.name}` })),
  ];
  for (const choice of available) {
    const option = element(doc, "option", choice.name);
    option.value = choice.id;
    branch.append(option);
  }
  const apply = element(doc, "button", "Replay from this turning point");
  apply.type = "button";
  apply.disabled = true;
  branch.addEventListener("change", () => { apply.disabled = !branch.value; });
  apply.addEventListener("click", () => emit({
    kind: "broodAction", action: "branch", id: `${Math.min(Number(seek.value), Math.max(0, end - 1))}:${branch.value}`,
  }));
  const seekTo = (tick: number) => { seek.value = String(tick); update(); };
  const update = () => {
    const tick = Number(seek.value);
    const x = String(5 + tick * 270 / end);
    drawBoards(tick);
    cursor.setAttribute("x1", x);
    cursor.setAttribute("x2", x);
    const before = original.events.filter(event => event.tick <= tick);
    const after = alternative.events.filter(event => event.tick <= tick);
    const hp = (events: BroodEvent[]) => events.at(-1)?.hp ?? "—";
    marker.textContent = `${(tick / 60).toFixed(2)}s · Original ${hp(before)} HP · Replay ${hp(after)} HP`;
    const detail = logs.firstElementChild;
    if (detail) logs.replaceChildren(detail, element(doc, "h4", "Original"), journal(doc, before, seekTo),
      element(doc, "h4", "Replay"), journal(doc, after, seekTo));
  };
  seek.addEventListener("input", update);
  graph.addEventListener("pointerdown", event => {
    const rect = graph.getBoundingClientRect();
    seek.value = String(Math.round(Math.min(1, Math.max(0, (event.clientX - rect.left) / rect.width)) * end));
    update();
  });
  const play = element(doc, "button", "Play");
  play.type = "button";
  let playing = false;
  play.addEventListener("click", () => {
    playing = !playing;
    play.textContent = playing ? "Pause" : "Play";
    if (!playing) return;
    if (Number(seek.value) >= end) seekTo(0);
    const origin = Number(seek.value);
    const started = performance.now();
    const advance = () => {
      if (!playing || !parent.isConnected) return;
      const tick = Math.min(end, origin + Math.round((performance.now() - started) * .06));
      seekTo(tick);
      if (tick >= end) { playing = false; play.textContent = "Play"; }
      else setTimeout(advance, 100);
    };
    advance();
  });
  parent.append(watch, play, graph, seek, marker);
  if (!comparison.paired) parent.append(branch, apply);
  parent.append(logs, drawBroodAnalysis(doc, comparison));
  if (comparison.branch) parent.append(element(doc, "p", `Change applied at ${(comparison.branch / 60).toFixed(2)}s.`));
  update();
  requestAnimationFrame(() => { if (parent.isConnected) drawBoards(Number(seek.value)); });
}

function drawStudy(doc: Document, study: BroodStudy): HTMLElement {
  const region = element(doc, "section");
  if (study.matrix) {
    const table = element(doc, "table");
    const header = element(doc, "tr");
    for (const name of ["Encounter", ...(study.matrix[0]?.rows.map(row => row.name) ?? [])]) {
      const cell = element(doc, "th", name);
      cell.scope = "col";
      header.append(cell);
    }
    table.append(header);
    for (const encounter of study.matrix) {
      const line = element(doc, "tr");
      line.append(element(doc, "th", encounter.encounter));
      for (const row of encounter.rows) {
        const cell = element(doc, "td", `${row.wins}/${row.runs}`);
        cell.title = `${row.name}: ${row.hp} mean HP, ${row.dealt} dealt, ${row.taken} taken`;
        line.append(cell);
      }
      table.append(line);
    }
    region.append(element(doc, "h4", "Wins by encounter and build"), table);
    return region;
  }
  region.append(element(doc, "h4", study.preset ? `${study.encounter}: ${study.preset} by part` : study.encounter));
  const table = element(doc, "table");
  const heading = element(doc, "tr");
  const expedition = study.encounter === "Complete expedition";
  for (const label of ["Build", "Wins", "HP %", "HP range", "Dealt", "Taken", "Healed", "Time", ...(expedition ? ["Floor", "Rooms"] : [])]) {
    const cell = element(doc, "th", label);
    cell.scope = "col";
    heading.append(cell);
  }
  table.append(heading);
  for (const row of study.rows) {
    const line = element(doc, "tr");
    for (const value of [row.name, `${row.wins}/${row.runs}`, row.hpPercent, `${row.minHp}–${row.maxHp}`, row.dealt, row.taken, row.healed,
                        `${(row.ticks / 60).toFixed(1)}s`, ...(expedition ? [row.floor, row.rooms] : [])]) {
      line.append(element(doc, "td", String(value)));
    }
    table.append(line);
  }
  region.append(table, element(doc, "p", study.encounter.startsWith("Luck:") || study.encounter.startsWith("What-if:") ||
    study.encounter.startsWith("Turning points:") ? "All trials use the recorded inputs." :
    "Every build uses the same seeds and scripted player. Combat metrics are averages."));
  return region;
}

async function upload(doc: Document, file: File, emit: (intent: GameIntent) => void): Promise<void> {
  const text = await file.text();
  if (isLegacyBroodRecording(text)) {
    openLegacyBrood(doc, file.name, text);
    return;
  }
  emit({ kind: "broodAction", action: "openStart", id: "" });
  for (let at = 0, batches = 0; at < text.length; batches++) {
    let end = Math.min(text.length, at + 2048);
    // Keep a UTF-16 surrogate pair together when the JSON contains a non-BMP character.
    const last = text.charCodeAt(end - 1);
    if (end < text.length && last >= 0xd800 && last <= 0xdbff) end += 1;
    emit({ kind: "broodAction", action: "openPart", id: text.slice(at, end) });
    at = end;
    if (batches % 16 === 15) await new Promise<void>((ready) => setTimeout(ready, 50));
  }
  emit({ kind: "broodAction", action: "openFinish", id: "" });
}

function buildEditor(doc: Document, view: BroodView, action: "setup" | "variant",
                     emit: (intent: GameIntent) => void): void {
  const dialog = element(doc, "dialog");
  dialog.className = "brood-editor";
  dialog.append(element(doc, "h2", action === "setup" ? "Custom practice build" : "Custom replay variant"));
  const choices = (title: string, values: Choice[], empty = true) => {
    const label = element(doc, "label", title);
    const select = element(doc, "select");
    if (empty) {
      const blank = element(doc, "option", "Empty");
      blank.value = "";
      select.append(blank);
    }
    for (const value of values) {
      const option = element(doc, "option", value.name);
      option.value = value.id;
      select.append(option);
    }
    label.append(select);
    dialog.append(label);
    return select;
  };
  const character = choices("Character", view.characterCatalogue, false);
  const items = ["weapon", "weapon", "helmet", "armor", "boots", "amulet", "ring", "ring"]
    .map(slot => choices(slot, view.catalogue.filter(item => item.slot === slot).map(item => ({
      id: item.id, name: `${item.name} (${item.effects.join(", ")})`,
    }))));
  const skills = view.skillCatalogue.map(skill =>
    choices(skill.name, [1, 2, 3].map(level => ({ id: String(level), name: String(level) }))));
  const apply = element(doc, "button", "Apply loadout");
  apply.type = "button";
  apply.addEventListener("click", () => {
    const equipped = items.map(item => item.value).filter(Boolean);
    if (new Set(equipped).size !== equipped.length) {
      apply.textContent = "Choose each item once";
      return;
    }
    const selected = Object.fromEntries(skills.flatMap((select, i) =>
      select.value ? [[view.skillCatalogue[i].id, Number(select.value)]] : []));
    emit({ kind: "broodAction", action, id: JSON.stringify({ character: character.value, items: equipped, skills: selected }) });
    dialog.close();
  });
  const close = element(doc, "button", "Cancel");
  close.type = "button";
  close.addEventListener("click", () => dialog.close());
  dialog.append(apply, close);
  doc.body.append(dialog);
  dialog.addEventListener("close", () => dialog.remove(), { once: true });
  dialog.showModal();
}

function floorMap(doc: Document, view: BroodPlay): SVGSVGElement {
  const namespace = "http://www.w3.org/2000/svg";
  const map = doc.createElementNS(namespace, "svg");
  const width = Math.max(50, ...view.map.map(room => room.x * 2.7 + 20));
  const height = Math.max(50, ...view.map.map(room => room.y * 2.7 + 20));
  map.setAttribute("viewBox", `0 0 ${width} ${height}`);
  map.setAttribute("aria-label", "Discovered rooms and passages");
  const point = (room: { x: number; y: number }) => [room.x * 2.7 + 7, room.y * 2.7 + 7];
  for (const [i, room] of view.map.entries()) {
    if (!room.known) continue;
    const [x, y] = point(room);
    for (const to of room.to) {
      const next = view.map[to];
      if (!next || (!next.known && !room.clear) || (next.known && to < i)) continue;
      const [x2, y2] = point(next);
      const line = doc.createElementNS(namespace, "line");
      for (const [attribute, value] of Object.entries({ x1: x, y1: y, x2, y2 })) line.setAttribute(attribute, String(value));
      line.setAttribute("stroke", "#465a72");
      line.setAttribute("stroke-width", "3");
      map.append(line);
    }
  }
  for (const [i, room] of view.map.entries()) {
    if (!room.known && !room.to.some(to => view.map[to]?.clear)) continue;
    const [x, y] = point(room);
    const rect = doc.createElementNS(namespace, "rect");
    rect.setAttribute("x", String(x - 9)); rect.setAttribute("y", String(y - 9));
    rect.setAttribute("width", "18"); rect.setAttribute("height", "18");
    rect.setAttribute("rx", "3");
    rect.setAttribute("fill", i + 1 === view.room ? "#6aa9ff" : room.clear ? "#4ea593" : "#1d3145");
    const title = doc.createElementNS(namespace, "title");
    title.textContent = room.known ? (room.treasure ? "Treasure room" : "Discovered room") : "Unexplored";
    rect.append(title); map.append(rect);
  }
  return map;
}

export function renderBrood(root: HTMLElement, view: BroodView | null, emit: (intent: GameIntent) => void,
                            mount: HTMLElement): void {
  const old = panels.get(root);
  if (view === null) {
    old?.panel.remove();
    panels.delete(root);
    return;
  }
  const doc = root.ownerDocument;
  const panel = old?.panel ?? element(doc, "section");
  panel.className = "brood-panel";
  if (panel.parentElement !== mount) mount.append(panel);
  const overlay = mount !== root;
  const key = JSON.stringify([view, overlay]);
  if (old?.key === key) return;
  const expanded = new Set([...panel.querySelectorAll("details[open] > summary")].map((node) => node.textContent));
  const button = (text: string, action: Action, id: string, disabled = false) => {
    const control = element(doc, "button", text);
    control.type = "button";
    control.disabled = disabled;
    control.addEventListener("click", () => emit({ kind: "broodAction", action, id }));
    return control;
  };
  const focusKey = doc.activeElement instanceof HTMLElement ? doc.activeElement.dataset.broodFocus : undefined;
  panel.replaceChildren();
  panel.append(element(doc, "h2", "The Brood Warren"));
  if ("encounters" in view) {
    const label = element(doc, "label", "Play ");
    const mode = doc.createElement("select");
    for (const choice of [{ id: "", name: "Expedition" }, ...view.encounters]) {
      const option = element(doc, "option", choice.name);
      option.value = choice.id;
      mode.append(option);
    }
    mode.value = view.arena;
    mode.addEventListener("change", () => emit({ kind: "broodAction", action: "arena", id: mode.value }));
    label.append(mode);
    panel.append(label);
    const setup = element(doc, "button", "Configure practice build");
    setup.type = "button";
    setup.disabled = !view.arena;
    setup.addEventListener("click", () => buildEditor(doc, view, "setup", emit));
    panel.append(setup);
  } else {
    panel.append(element(doc, "p", `${view.floor} · Room ${view.room}/${view.rooms} · ${view.encounter}`));
    for (const form of view.forms) {
      panel.append(element(doc, "p", `Brood Mother: ${form.name} · ${form.armor} armour` +
        (form.immune.length ? ` · Immune to ${form.immune.join(", ")}` : "")));
    }
    panel.append(element(doc, "p", `Level ${view.level} · ${view.xp} XP · ${view.points} skill points · ${view.maxHp} max HP`));
    if (!overlay) {
      const map = section(doc, "Floor map", expanded.has("Floor map"));
      map.append(floorMap(doc, view));
      const sheet = section(doc, "Character stats", expanded.has("Character stats"));
      const stats = view.sheet;
      sheet.append(element(doc, "p", `Damage ${stats.power}% · Armour ${stats.armor} · Critical ${stats.critical}%`),
        element(doc, "p", `Move every ${stats.move} ticks · Attack every ${stats.attack} ticks · Reach ${stats.reach} tiles`));
      panel.append(map, sheet, button(view.paused ? "Resume" : "Pause", view.paused ? "resume" : "pause", ""),
        button("End expedition and review", "stop", ""));
    } else if (view.stopped) {
      panel.append(element(doc, "p", "Expedition ended. Completed rooms are available below."));
    }
    if (view.rewards.length > 0) {
      const rewards = section(doc, "Choose one reward", true);
      if (!view.rewardNear) rewards.append(element(doc, "p", `Approach the marked tile (${view.rewardX}, ${view.rewardY}).`));
      for (const reward of view.rewards) rewards.append(button(reward.name, "reward", reward.id, !view.safe || !view.rewardNear || view.paused));
      panel.append(rewards);
    }
    const items = section(doc, "Equipment", expanded.has("Equipment"));
    if (view.preview) {
      const proposed = view.preview;
      items.append(element(doc, "p", `Preview · ${proposed.maxHp} HP · ${proposed.power}% damage · ${proposed.armor} armour ·
        ${proposed.critical}% critical · ${proposed.move} move ticks · ${proposed.attack} attack ticks · ${proposed.reach} tiles reach`));
    }
    for (const item of view.inventory) {
      const control = button(`${item.name} · ${item.slot}${item.worn ? " · Equipped" : ""}`,
        item.worn ? "unequip" : "equip", item.id, !view.safe || view.paused);
      if (item.worn) control.textContent += " · Remove";
      control.title = view.catalogue.find(object => object.id === item.id)?.effects.join(", ") ?? "";
      control.dataset.broodFocus = `equip-${item.id}`;
      items.append(control, button(`Preview ${item.worn ? "removing" : "equipping"} ${item.name}`,
        "preview", `${item.worn ? "unequip" : "equip"}:${item.id}`, !view.safe || view.paused));
      if (!item.worn && view.safe && !view.paused) {
        for (const worn of view.inventory.filter(candidate => candidate.worn && candidate.slot === item.slot)) {
          items.append(button(`Replace ${worn.name} with ${item.name}`, "replace", `${worn.id}:${item.id}`),
            button(`Preview replacing ${worn.name} with ${item.name}`, "preview", `replace:${worn.id}:${item.id}`));
        }
      }
    }
    const skills = section(doc, "Skills", expanded.has("Skills"));
    for (const skill of view.skills) {
      const control = button(`${skill.name} · ${skill.level}/3`, "skill", skill.id,
        !view.safe || view.paused || view.points === 0 || skill.level >= 3);
      control.dataset.broodFocus = `skill-${skill.id}`;
      skills.append(control);
    }
    const log = section(doc, "Combat journal", expanded.has("Combat journal"));
    log.append(journal(doc, view.events));
    if (!overlay) panel.append(items, skills, log);
  }
  const lab = section(doc, "Combat lab", expanded.has("Combat lab") || !!view.comparison);
  const open = element(doc, "input");
  open.type = "file";
  open.accept = ".dcdc-fight,.fight,.exploration,application/json,text/plain";
  open.hidden = true;
  const notice = element(doc, "p", view.opening ? "Checking recording…" : view.notice);
  notice.setAttribute("role", "status");
  const chooseFile = element(doc, "button", "Open recording");
  chooseFile.type = "button";
  chooseFile.disabled = view.opening;
  chooseFile.addEventListener("click", () => open.click());
  open.addEventListener("change", () => {
    const file = open.files?.[0];
    if (!file) return;
    if (file.size > 2 * 1024 * 1024) notice.textContent = "The recording exceeds 2 MiB.";
    else void upload(doc, file, emit).catch(() => { notice.textContent = "The recording could not be read."; });
  });
  const legacy = element(doc, "button", "Original BW viewer");
  legacy.type = "button";
  legacy.addEventListener("click", () => openLegacyBrood(doc));
  lab.append(open, chooseFile, legacy);
  if (view.canSave && !view.recording) lab.append(button("Prepare recording", "save", ""));
  if (view.recording) {
    const download = element(doc, "button", "Download recording");
    download.type = "button";
    download.addEventListener("click", () => {
      const url = URL.createObjectURL(new Blob([view.recording], { type: "application/json" }));
      const link = doc.createElement("a");
      link.href = url;
      link.download = "brood-warren.dcdc-fight";
      link.click();
      setTimeout(() => URL.revokeObjectURL(url), 1000);
    });
    lab.append(download);
  }
  lab.append(notice);
  const studyLabel = view.studying ? "Studying builds…" : "Study builds · 8 seeds each";
  lab.append(button(studyLabel, "study", "encounters" in view ? view.arena : "", view.studying),
    button("Study all encounters", "matrix", "", view.studying));
  if (view.builds.length > 0) {
    const build = element(doc, "select");
    build.setAttribute("aria-label", "Build to study by part");
    for (const choice of view.builds) {
      const option = element(doc, "option", choice.name);
      option.value = choice.name;
      build.append(option);
    }
    if (view.study?.preset) build.value = view.study.preset;
    const run = element(doc, "button", "Study each part");
    run.type = "button";
    run.disabled = view.studying;
    run.addEventListener("click", () => emit({ kind: "broodAction", action: "ablation", id: build.value }));
    lab.append(build, run);
  }
  const advanced = section(doc, "Advanced studies", expanded.has("Advanced studies"));
  const grouping = element(doc, "select");
  grouping.setAttribute("aria-label", "Study mode");
  for (const [id, label] of [["rooms", "Rooms with floor-level gear"], ["portals", "Portals"],
       ["characters", "Builds by character"], ["expedition", "Complete expeditions"], ["parts", "Item value across encounters"]]) {
    const opt = element(doc, "option", label);
    opt.value = id;
    grouping.append(opt);
  }
  const seeds = element(doc, "input");
  seeds.type = "number"; seeds.min = "1"; seeds.max = "64"; seeds.value = "8";
  seeds.setAttribute("aria-label", "Seeds per study");
  const preset = element(doc, "select");
  preset.setAttribute("aria-label", "Build for the advanced study");
  for (const choice of view.builds) {
    const opt = element(doc, "option", choice.name);
    opt.value = choice.name;
    preset.append(opt);
  }
  const advance = element(doc, "button", "Run study");
  advance.type = "button";
  advance.disabled = view.studying;
  advance.addEventListener("click", () => emit({ kind: "broodAction", action: "studyMode",
    id: `${grouping.value}:${seeds.value}:${grouping.value === "parts" ? preset.value : ""}` }));
  advanced.append(grouping, seeds, preset, advance);
  lab.append(advanced);
  if (view.study) lab.append(drawStudy(doc, view.study));
  if (view.history.length > 0) {
    const select = element(doc, "select");
    select.setAttribute("aria-label", "Recorded encounter");
    for (const [index, room] of view.history.entries()) {
      const option = element(doc, "option", `Floor ${room.floor}, room ${room.room} · ${room.name}`);
      option.value = String(index);
      select.append(option);
    }
    select.value = String(view.selected);
    const target = element(doc, "select");
    target.setAttribute("aria-label", "Other recording");
    for (const option of Array.from(select.options)) target.append(option.cloneNode(true));
    if (view.history.length > 1) {
      target.value = view.selected === 0 ? "1" : "0";
      const cross = element(doc, "button", "Compare recordings");
      cross.type = "button";
      cross.addEventListener("click", () => emit({ kind: "broodAction", action: "compareHistory", id: target.value }));
      lab.append(target, cross);
    }
    select.addEventListener("change", () => emit({ kind: "broodAction", action: "history", id: select.value }));
    lab.append(select);
  }
  if (view.canCompare) {
    const custom = element(doc, "button", "Configure replay variant");
    custom.type = "button";
    custom.addEventListener("click", () => buildEditor(doc, view, "variant", emit));
    lab.append(custom);
    lab.append(button("Replay unchanged", "compare", ""), button("Pin current recording", "pin", ""));
    if (view.pinned) lab.append(button("Compare with pinned recording", "comparePinned", ""));
    const picker = doc.createElement("select");
    picker.setAttribute("aria-label", "Compare an item, skill or build");
    picker.dataset.broodFocus = "what-if";
    const none = element(doc, "option", "Choose a comparison");
    none.value = "";
    picker.append(none);
    for (const choice of [...view.alternatives, ...view.builds]) {
      const option = element(doc, "option", choice.id.startsWith("build:") ? `Build: ${choice.name}` : `Without ${choice.name}`);
      option.value = choice.id;
      picker.append(option);
  }
  picker.value = view.comparison?.omitted ?? "";
  picker.addEventListener("change", () => emit({ kind: "broodAction", action: "compare", id: picker.value }));
  lab.append(picker);
  const piece = element(doc, "select");
  piece.setAttribute("aria-label", "Recorded build part");
  for (const choice of view.alternatives) {
    const option = element(doc, "option", choice.name);
    option.value = choice.id;
    piece.append(option);
  }
  if (piece.length) {
    lab.append(piece);
    for (const [mode, title] of [["replacements", "Test same-slot replacements"], ["turns", "Find turning points"]]) {
      const control = element(doc, "button", title);
      control.type = "button";
      control.disabled = view.studying;
      control.addEventListener("click", () => emit({ kind: "broodAction", action: "replayStudy", id: mode + ":" + piece.value }));
      lab.append(control);
    }
  }
  lab.append(button("Test luck over 32 rolls", "replayStudy", "luck", view.studying));
  if (view.comparison) drawComparison(doc, lab, view.comparison, [...view.alternatives, ...view.builds], emit);
  }
  panel.append(lab);
  panels.set(root, { panel, key });
  if (focusKey) {
    [...panel.querySelectorAll<HTMLElement>("[data-brood-focus]")]
      .find((node) => node.dataset.broodFocus === focusKey)?.focus({ preventScroll: true });
  }
}
